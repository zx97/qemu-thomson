/*
 * Thomson CD 90-640 floppy disk controller (MO5 / MO6 extension ROM).
 *
 * The board is a WD1770 FDC mapped in the extension I/O window:
 *   $A7D0-$A7D3  command/status, track, sector, data
 *   $A7D8        control latch (bit 0 side, bit 1 drive 0, bit 2 drive 1,
 *                bit 7 density)
 * The same offsets are used by the external-controller window on the MO
 * family.  The real firmware (cd90-640.rom, CRC 5114c0a5) runs unchanged;
 * this model is a sector-level WD1770 (no flux/MFM layer), enough for the
 * ROM's restore/seek/step, read sector, write sector, read address and
 * force-interrupt commands.
 *
 * Disk image geometry follows MAME's thomson_525 format (.fd):
 *   offset = ((side * tracks + track) * 16 + (sector - 1)) * 256
 * with 16 sectors of 256 bytes per track, 40 tracks per side (one side for
 * a 160 KB image, two sides for a 320 KB image; an 80-track 640 KB image is
 * also accepted).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "cpu.h"
#include "system/block-backend.h"
#include "block/block-io.h"
#include "to770.h"
#include "media.h"

#define SECTOR_SIZE 256
#define SECTORS_PER_TRACK 16

/* status bits (WD1770) */
#define ST_BUSY   0x01
#define ST_INDEX  0x02          /* type I */
#define ST_DRQ    0x02          /* type II/III */
#define ST_TRK00  0x04          /* type I */
#define ST_LOST   0x04          /* type II/III */
#define ST_CRC    0x08
#define ST_SEEK   0x10          /* type I */
#define ST_RNF    0x10          /* type II/III */
#define ST_SPIN   0x20          /* type I */
#define ST_WP     0x40
#define ST_MOTOR  0x80

/* command classes */
#define CMD_RESTORE 0x00
#define CMD_SEEK    0x10
#define CMD_STEP    0x20
#define CMD_STEPIN  0x40
#define CMD_STEPOUT 0x60
#define CMD_READ    0x80
#define CMD_WRITE   0xA0
#define CMD_READID  0xC0
#define CMD_FORCE   0xD0
#define CMD_READTRK 0xE0
#define CMD_WRTRK   0xF0

/* internal state */
enum {
    CDST_IDLE = 0,
    CDST_READ_DATA,
    CDST_WRITE_DATA,
};

static int cd_debug(void)
{
    static int on = -1;

    if (on < 0) {
        on = getenv("TO770_FDC_DEBUG") ? 1 : 0;
    }
    return on;
}

/* Index pulse: 300 RPM, 200 ms = 200000 cycles at 1 MHz.  Returning a
 * short high window makes the ROM's rotation-speed check (A26F) succeed
 * and its timeout path never triggers. */
static int cd_index_pulse(To770State *s)
{
    int64_t cyc;

    if (!s->cpu) {
        return 0;
    }
    cyc = cpu_env(s->cpu)->cycles;
    if (cyc < 0) {
        return 0;
    }
    return (cyc % 200000) < 2000;
}

static void cd_select(Cd90640 *d)
{
    d->drive = -1;
    if (d->ctrl & 0x02) {
        d->drive = 0;
    } else if (d->ctrl & 0x04) {
        d->drive = 1;
    }
    d->side = d->ctrl & 0x01;
    d->dden = (d->ctrl & 0x80) != 0;
}

static uint64_t cd_sector_offset(Cd90640 *d, int track, int side, int sector)
{
    if (d->drive < 0 || d->drive > 1) {
        return UINT64_MAX;
    }
    if (side < 0 || side >= d->sides[d->drive]) {
        return UINT64_MAX;
    }
    if (track < 0 || track >= d->tracks[d->drive] ||
        sector < 1 || sector > SECTORS_PER_TRACK) {
        return UINT64_MAX;
    }
    return (uint64_t)(((side * d->tracks[d->drive] + track) *
                       SECTORS_PER_TRACK) + (sector - 1)) * SECTOR_SIZE;
}

static void cd_finish_error(Cd90640 *d, uint8_t error)
{
    d->status_type1 = 0;
    d->busy = 0;
    d->drq = 0;
    d->state = CDST_IDLE;
    d->err |= error;
}

static void cd_cmd_read(Cd90640 *d)
{
    BlockBackend *blk;
    uint64_t off;

    d->err = 0;
    d->status_type1 = 0;
    d->busy = 0;
    d->drq = 0;
    d->state = CDST_IDLE;

    off = cd_sector_offset(d, d->track, d->side, d->sector);
    if (off == UINT64_MAX || d->drive < 0 ||
        !(blk = d->blk[d->drive]) ||
        off + SECTOR_SIZE > d->size[d->drive]) {
        cd_finish_error(d, ST_RNF);
        return;
    }
    if (blk_pread(blk, off, SECTOR_SIZE, d->buf, 0) != 0) {
        cd_finish_error(d, ST_RNF);
        return;
    }
    thomson_media_activity(THOMSON_MEDIA_FLOPPY, SECTOR_SIZE);
    d->bufpos = 0;
    d->state = CDST_READ_DATA;
    d->busy = 1;
    d->drq = 1;
    if (cd_debug()) {
        fprintf(stderr, "fdc640 read drv=%d side=%d trk=%d sec=%d off=%llu\n",
                d->drive, d->side, d->track, d->sector,
                (unsigned long long)off);
    }
}

static void cd_cmd_write(Cd90640 *d)
{
    BlockBackend *blk;
    uint64_t off;

    d->err = 0;
    d->status_type1 = 0;
    d->busy = 0;
    d->drq = 0;
    d->state = CDST_IDLE;

    off = cd_sector_offset(d, d->track, d->side, d->sector);
    if (off == UINT64_MAX || d->drive < 0 ||
        !(blk = d->blk[d->drive]) ||
        off + SECTOR_SIZE > d->size[d->drive]) {
        cd_finish_error(d, ST_RNF);
        return;
    }
    if (bdrv_is_read_only(blk_bs(blk))) {
        d->err |= ST_WP;
        return;
    }
    d->wpos = 0;
    d->woff = off;
    d->state = CDST_WRITE_DATA;
    d->busy = 1;
    d->drq = 1;
    if (cd_debug()) {
        fprintf(stderr, "fdc640 write drv=%d side=%d trk=%d sec=%d off=%llu\n",
                d->drive, d->side, d->track, d->sector,
                (unsigned long long)off);
    }
}

static void cd_cmd(Cd90640 *d, uint8_t val)
{
    uint8_t cls = val & 0xF0;

    if (cd_debug()) {
        fprintf(stderr, "fdc640 cmd %02x (trk=%u sec=%u drv=%d side=%d)\n",
                val, d->track, d->sector, d->drive, d->side);
    }

    /* A new command aborts any transfer in progress. */
    d->busy = 0;
    d->drq = 0;
    d->state = CDST_IDLE;

    switch (cls) {
    case CMD_RESTORE:
        d->track = 0;
        d->err = 0;
        d->status_type1 = 1;
        d->last_dir = 1;
        break;
    case CMD_SEEK:
        d->last_dir = d->data > d->track ? 0 : 1;
        d->track = d->data;
        d->err = 0;
        d->status_type1 = 1;
        break;
    case CMD_STEP:
    case CMD_STEPIN:
    case CMD_STEPOUT:
        if (cls == CMD_STEPIN) {
            d->last_dir = 0;
        } else if (cls == CMD_STEPOUT) {
            d->last_dir = 1;
        }
        if (val & 0x10) {
            if (d->last_dir) {
                if (d->track > 0) {
                    d->track--;
                }
            } else if (d->track < 255) {
                d->track++;
            }
        }
        d->err = 0;
        d->status_type1 = 1;
        break;
    case CMD_READ:
        cd_cmd_read(d);
        break;
    case CMD_WRITE:
        cd_cmd_write(d);
        break;
    case CMD_READID:
        /* The WD1770 Read Address command updates the sector register
         * with the track address from the ID field (MAME: sector = ID
         * byte 0) and exposes the six ID bytes through DRQ.  The CD 90-640
         * ROM only polls BUSY and reads the sector register back, so the
         * model completes the command without DRQ bytes. */
        d->err = 0;
        if (cd_sector_offset(d, d->track, d->side, 1) == UINT64_MAX) {
            cd_finish_error(d, ST_RNF);
        } else {
            d->sector = d->track;
            d->status_type1 = 0;
            d->busy = 0;
            d->drq = 0;
        }
        break;
    case CMD_FORCE:
        /* Force Interrupt: abort, drop DRQ/BUSY, return Type I status. */
        d->busy = 0;
        d->drq = 0;
        d->state = CDST_IDLE;
        d->status_type1 = 1;
        break;
    case CMD_READTRK:
    case CMD_WRTRK:
    default:
        cd_finish_error(d, ST_RNF);
        break;
    }
}

static uint8_t cd_status_read(Cd90640 *d, To770State *s)
{
    uint8_t st = d->err;

    /* Motor is running (WD1770 status bit 7).  The CD 90-640 ROM uses it
     * together with its cached index-bit flag <$58> to skip the rotation
     * speed check (A26F) on every sector after the first one. */
    st |= ST_MOTOR;

    if (d->status_type1) {
        st &= ~(ST_INDEX | ST_TRK00);
        if (cd_index_pulse(s)) {
            st |= ST_INDEX;
        }
        if (d->track == 0) {
            st |= ST_TRK00;
        }
    } else {
        st &= ~(ST_DRQ);
        if (d->drq) {
            st |= ST_DRQ;
        }
    }
    if (d->busy) {
        st |= ST_BUSY;
    }
    return st;
}

static uint8_t cd_data_read(Cd90640 *d)
{
    uint8_t v;

    if (d->state != CDST_READ_DATA || !d->drq) {
        return d->data;
    }
    v = d->buf[d->bufpos++];
    if (d->bufpos >= SECTOR_SIZE) {
        d->drq = 0;
        d->busy = 0;
        d->state = CDST_IDLE;
    }
    return v;
}

static void cd_data_write(Cd90640 *d, uint8_t v)
{
    d->data = v;
    if (d->state != CDST_WRITE_DATA || !d->drq) {
        return;
    }
    if (d->wpos < SECTOR_SIZE) {
        d->buf[d->wpos++] = v;
    }
    if (d->wpos >= SECTOR_SIZE) {
        BlockBackend *blk = d->blk[d->drive];

        if (blk && blk_pwrite(blk, d->woff, SECTOR_SIZE, d->buf, 0) == 0) {
            thomson_media_activity(THOMSON_MEDIA_FLOPPY, SECTOR_SIZE);
        }
        d->drq = 0;
        d->busy = 0;
        d->state = CDST_IDLE;
    }
}

uint64_t cd90640_read(void *opaque, hwaddr off)
{
    To770State *s = opaque;
    Cd90640 *d = &s->fdc640;

    switch (off) {
    case 0:
        return cd_status_read(d, s);
    case 1:
        return d->track;
    case 2:
        return d->sector;
    case 3:
        return cd_data_read(d);
    case 8:
        return d->ctrl;
    default:
        return 0xff;
    }
}

void cd90640_write(void *opaque, hwaddr off, uint8_t v)
{
    To770State *s = opaque;
    Cd90640 *d = &s->fdc640;

    switch (off) {
    case 0:
        cd_cmd(d, v);
        break;
    case 1:
        d->track = v;
        break;
    case 2:
        d->sector = v;
        break;
    case 3:
        cd_data_write(d, v);
        break;
    case 8:
        d->ctrl = v;
        cd_select(d);
        break;
    default:
        break;
    }
}

void cd90640_reset(Cd90640 *d)
{
    d->status_type1 = 1;
    d->busy = 0;
    d->drq = 0;
    d->state = CDST_IDLE;
    d->err = 0;
    d->track = 0;
    d->sector = 1;
    d->data = 0;
    d->ctrl = 0;
    d->drive = -1;
    d->side = 0;
    d->dden = 0;
    d->last_dir = 1;
}

static void cd90640_attach_one(Cd90640 *d, int n, BlockBackend *blk)
{
    uint64_t size;
    uint64_t total_tracks;

    if (!blk) {
        return;
    }
    size = blk_getlength(blk);
    d->blk[n] = blk;
    d->size[n] = size;
    total_tracks = size / (SECTORS_PER_TRACK * SECTOR_SIZE);
    if (total_tracks == 40) {
        d->tracks[n] = 40;
        d->sides[n] = 1;
    } else if (total_tracks == 80) {
        d->tracks[n] = 40;
        d->sides[n] = 2;
    } else if (total_tracks == 160) {
        d->tracks[n] = 80;
        d->sides[n] = 2;
    } else if (size == 81920) {
        d->tracks[n] = 40;
        d->sides[n] = 1;
    } else {
        d->tracks[n] = 40;
        d->sides[n] = total_tracks > 40 ? 2 : 1;
    }
    if (cd_debug()) {
        fprintf(stderr, "fdc640: drive %d: %llu bytes, %d tracks x %d sides\n",
                n, (unsigned long long)size, d->tracks[n], d->sides[n]);
    }
}

void cd90640_attach_blk(To770State *s, int drive, BlockBackend *blk)
{
    Cd90640 *d = &s->fdc640;

    if (drive < 0 || drive > 1 || !blk) {
        return;
    }
    cd90640_attach_one(d, drive, blk);
    d->present = (d->blk[0] || d->blk[1]);
    /* A new disk cannot complete a transfer started on the previous one. */
    d->busy = 0;
    d->drq = 0;
    d->state = CDST_IDLE;
}

void cd90640_init(To770State *s)
{
    Cd90640 *d = &s->fdc640;
    BlockBackend *blk;

    memset(d, 0, sizeof(*d));
    cd90640_reset(d);
    blk = blk_by_name("fd0");
    if (blk) {
        cd90640_attach_one(d, 0, blk);
    }
    blk = blk_by_name("fd1");
    if (blk) {
        cd90640_attach_one(d, 1, blk);
    }
    d->present = (d->blk[0] || d->blk[1]);
    if (cd_debug()) {
        fprintf(stderr, "fdc640: present=%d\n", d->present);
    }
}
