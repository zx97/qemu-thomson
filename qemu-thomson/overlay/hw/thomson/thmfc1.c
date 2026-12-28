/*
 * Thomson THM-FC-1 floppy disk controller (TO8D).
 *
 * The real chip is a flux-level MFM data separator: the guest programs the
 * expected address-mark bytes, the bit-cell width and the sector header,
 * and the chip shifts the disk flux in bit by bit.  QEMU has no flux
 * representation, so this model keeps the same register interface and
 * delivers the sector data byte by byte instead.  Register semantics
 * follow MAME's thmfc1_device (BSD-3).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "system/block-backend.h"
#include "hw/core/irq.h"
#include "cpu.h"
#include "to770.h"
#include "media.h"

/* stat0 */
#define S0_BYTE   0x80
#define S0_END    0x10
#define S0_FREE   0x08
#define S0_CRCER  0x04
#define S0_DREQ   0x02
#define S0_SYNC   0x01

/* stat1 */
#define S1_INDX   0x40
#define S1_DKCH   0x20
#define S1_MTON   0x10
#define S1_TRK0   0x08
#define S1_WPRT   0x04
#define S1_RDY    0x02

/* cmd0 */
#define C0_FM     0x20
#define C0_ENSYN  0x10
#define C0_NOMCK  0x08
#define C0_WGC    0x04
#define C0_MODE   0x03

/* cmd2 */
#define C2_SISELB 0x40
#define C2_DIRECB 0x20
#define C2_STEP   0x10
#define C2_MTON   0x04
#define C2_DRS1   0x02
#define C2_DRS0   0x01

#define FDC_MAX_SECTOR 1024

static int fdc_debug(void)
{
    static int on = -1;

    if (on < 0) {
        on = getenv("TO770_FDC_DEBUG") ? 1 : 0;
    }
    return on;
}

/* Geometry from the image size: Thomson 3.5" and 5.25" .fd images use
 * 256-byte sectors, 16 per track.  327680 = 80 tracks x 1 side, 655360 =
 * 80 tracks x 2 sides. */
static void thmfc1_geometry(Thmfc1 *f)
{
    uint64_t size = f->blk ? blk_getlength(f->blk) : 0;

    f->sector_size = 256;
    f->spt = 16;
    f->tracks = 80;
    f->sides = (size + 80 * 16 * 256 - 1) / (80 * 16 * 256);
    if (f->sides < 1) {
        f->sides = 1;
    } else if (f->sides > 2) {
        f->sides = 2;
    }
    if (size && size < 80u * 16 * 256) {
        f->tracks = MAX(1, (int)(size / (16 * 256)));
    }
    f->image_size = size;
}

/* Load one sector; returns false when it is not on the disk. */
static bool thmfc1_load_sector(Thmfc1 *f, int track, int side, int sector,
                               int size)
{
    uint64_t off;

    if (!f->blk || !f->image_size) {
        return false;
    }
    if (track < 0 || track >= f->tracks || side < 0 || side >= f->sides ||
        sector < 1 || sector > f->spt || size <= 0 ||
        size > FDC_MAX_SECTOR) {
        return false;
    }
    off = ((uint64_t)(side * f->tracks + track) * f->spt +
           (sector - 1)) * f->sector_size;
    if (off + size > f->image_size) {
        return false;
    }
    if (blk_pread(f->blk, off, size, f->buf, 0) != 0) {
        return false;
    }
    thomson_media_activity(THOMSON_MEDIA_FLOPPY, size);
    return true;
}

static void thmfc1_finish(Thmfc1 *f, bool ok)
{
    f->state = 0;
    f->stat0 &= ~(S0_BYTE | S0_DREQ);
    f->stat0 |= S0_FREE;
    if (!ok) {
        f->stat0 |= S0_CRCER;
    } else {
        f->stat0 |= S0_END;
    }
    f->cmd0 &= ~C0_MODE;
}

static void thmfc1_start_read(Thmfc1 *f)
{
    int size = 128 << ((f->cmd1 >> 5) & 3);
    int side = (f->cmd2 & C2_SISELB) ? 0 : 1;
    bool ok;

    ok = thmfc1_load_sector(f, f->trck, side, f->sect, size);
    if (fdc_debug()) {
        fprintf(stderr, "fdc read trk=%d side=%d sect=%d size=%d %s\n",
                f->trck, side, f->sect, size, ok ? "ok" : "MISSING");
    }
    f->stat0 &= ~(S0_FREE | S0_END | S0_CRCER | S0_SYNC |
                  S0_BYTE | S0_DREQ);
    if (!ok) {
        thmfc1_finish(f, false);
        return;
    }
    /* The chip syncs on the A1 address mark: DREQ is raised with the A1
     * byte, then the data address mark (0xFB) and the sector bytes follow
     * one BYTE at a time.  This is exactly the stream the ROM's disk
     * driver reads back at $E3A7. */
    f->buflen = size;
    f->bufpos = -1;
    f->state = 1;
    f->data = 0xA1;
    f->stat0 |= S0_DREQ;
}

void thmfc1_reset(Thmfc1 *f)
{
    f->cmd0 = f->cmd1 = f->cmd2 = 0;
    f->data = f->clk = f->sect = f->trck = f->cell = 0;
    f->stat0 = S0_FREE;
    f->state = 0;
    f->cyl = 0;
    f->dir = 1;
    f->stp = 1;
    f->motor = 0;
    f->buflen = f->bufpos = 0;
}

void thmfc1_init(Thmfc1 *f)
{
    thmfc1_reset(f);
}

void thmfc1_attach(Thmfc1 *f, BlockBackend *blk)
{
    f->blk = blk;
    thmfc1_geometry(f);
    if (fdc_debug() && blk) {
        fprintf(stderr, "fdc: %" PRIu64 " bytes, %d tracks x %d sides x "
                "%d sectors of %d\n", f->image_size, f->tracks, f->sides,
                f->spt, f->sector_size);
    }
}

/* Swap the diskette while the machine is running: update the geometry and
 * drop any in-progress sector transfer from the previous image. */
void thmfc1_change_medium(Thmfc1 *f, BlockBackend *blk)
{
    f->blk = blk;
    thmfc1_geometry(f);
    f->buflen = f->bufpos = 0;
    f->state = 0;
    f->stat0 = S0_FREE;
    if (fdc_debug() && blk) {
        fprintf(stderr, "fdc: medium changed, %" PRIu64 " bytes, %d tracks x "
                "%d sides\n", f->image_size, f->tracks, f->sides);
    }
}

uint64_t thmfc1_read(To770State *s, hwaddr off)
{
    Thmfc1 *f = &s->fdc;
    uint8_t v;

    switch (off) {
    case 0:  /* stat0 */
        v = f->stat0;
        break;
    case 1:  /* stat1: drive status pins, active low as in MAME thmfc1 */
        v = 0;
        if (f->blk) {
            /* index pulse: one every 200 ms, high for 4% of the rotation */
            int64_t phase = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) % 200000000LL;

            if (phase < 8000000LL) {
                v |= S1_INDX;
            }
            v |= S1_DKCH;           /* no disk-change latched */
            v |= S1_RDY;            /* drive ready */
        }
        if (!f->motor) {
            v |= S1_MTON;           /* motor-off pin */
        }
        if (f->cyl == 0) {
            v |= S1_TRK0;
        }
        if (f->blk) {
            v |= S1_WPRT;           /* active-low write protect (writable) */
        }
        break;
    case 3:  /* rdata */
    {
        int pos = f->bufpos;

        v = f->data;
        if (f->state == 1) {
            f->stat0 &= ~(S0_BYTE | S0_DREQ);
            if (pos == -1) {
                /* A1 address mark read; the data mark comes next */
                f->bufpos = -2;
                f->data = 0xFB;
                f->stat0 |= S0_BYTE;
            } else if (pos == -2) {
                /* data mark read; the sector bytes follow */
                f->bufpos = 0;
                f->data = f->buf[0];
                f->stat0 |= S0_BYTE;
            } else {
                f->bufpos = pos + 1;
                if (f->bufpos < f->buflen) {
                    f->data = f->buf[f->bufpos];
                    f->stat0 |= S0_BYTE;
                } else {
                    thmfc1_finish(f, true);
                }
            }
        }
        break;
    }
    default:
        v = 0;
        break;
    }
    if (fdc_debug()) {
        CPU6809State *env = cpu_env(s->cpu);

        fprintf(stderr, "fdc rd pc=%04x %llx -> %02x\n",
                (unsigned)env->pc, (unsigned long long)off, v);
    }
    return v;
}

void thmfc1_write(To770State *s, hwaddr off, uint64_t value)
{
    Thmfc1 *f = &s->fdc;
    uint8_t v = value;

    if (fdc_debug()) {
        CPU6809State *env = cpu_env(s->cpu);

        fprintf(stderr, "fdc wr pc=%04x %llx = %02x\n",
                (unsigned)env->pc, (unsigned long long)off, v);
    }
    switch (off) {
    case 0:  /* cmd0 */
        f->cmd0 = v;
        switch (v & C0_MODE) {
        case 0:          /* reset / idle */
            f->state = 0;
            f->stat0 = S0_FREE;
            break;
        case 3:          /* read sector */
            if (f->stat0 & S0_FREE) {
                thmfc1_start_read(f);
            }
            break;
        default:         /* write sector / read header: not modelled */
            break;
        }
        break;
    case 1:  /* cmd1: sector size and side */
        f->cmd1 = v;
        break;
    case 2:  /* cmd2: drive, side, motor, step */
    {
        uint8_t prev = f->cmd2;

        f->cmd2 = v;
        if (v & C2_MTON) {
            f->motor = 1;
        } else if (prev & C2_MTON) {
            f->motor = 0;
        }
        /* The STEP input is active low: a write with the bit set pulses
         * it and moves the head, as the floppy device does in MAME. */
        if ((v & C2_STEP) && !(prev & C2_STEP)) {
            if (v & C2_DIRECB) {
                f->cyl++;
            } else if (f->cyl > 0) {
                f->cyl--;
            }
            if (f->cyl > 79) {
                f->cyl = 79;
            }
            if (fdc_debug()) {
                fprintf(stderr, "fdc step -> cyl %d (dir=%d)\n",
                        f->cyl, (v & C2_DIRECB) ? 1 : 0);
            }
        }
        break;
    }
    case 3:  /* wdata (address mark byte) */
        f->data = v;
        break;
    case 4:  /* wclk */
        f->clk = v;
        break;
    case 5:  /* wsect */
        f->sect = v;
        break;
    case 6:  /* wtrck */
        f->trck = v;
        break;
    default: /* wcell */
        f->cell = v;
        break;
    }
}
