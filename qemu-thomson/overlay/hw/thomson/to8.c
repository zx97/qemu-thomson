/*
 * Thomson TO8 / TO8D machine.
 *
 * The TO8 keeps the 6809, the 6821 pair and the 6846, and replaces the
 * TO7/70 discrete video with the EFGGO6 gate array (multiple modes, EF9369
 * 4096-colour palette) and adds 512 KB of banked RAM.  The memory map and
 * bank switching follow MAME's thomson driver (BSD-3).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev.h"
#include "hw/core/loader.h"
#include "hw/core/irq.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "exec/memattrs.h"
#include "ui/console.h"
#include "ui/input.h"
#include "cpu.h"
#include "exec/icount.h"
#include "system/block-backend.h"
#include "system/block-backend-global-state.h"
#include "hw/block/block.h"
#include "to770.h"

#define TYPE_TO8_MACHINE MACHINE_TYPE_NAME("to8d")

static int to8_kbd_ktest(To770State *s);
static void to8_kbd_ack(To770State *s, int data);

static inline uint8_t *to8_ram_ptr(To770State *s, unsigned off)
{
    return &s->ram[off & (s->ram_size - 1)];
}

/* Log a write to the video RAM (the first 64 KB of the flat RAM) with the
 * scanline it lands on.  The renderer undoes these writes line by line so
 * each line is drawn from the RAM state the real beam would have seen. */
static void to8_vram_log(To770State *s, unsigned phys, uint8_t old,
                         uint8_t value)
{
    int64_t cycle, frame;
    uint32_t us;
    int32_t gpl;
    int line, x;

    if (!s->is_to8 || !s->cpu || phys >= 0x10000) {
        return;
    }
    cycle = cpu_env(s->cpu)->cycles;
    frame = cycle / 19968;
    if (frame != s->rw_frame) {
        s->rw_count = 0;
        s->rw_frame = frame;
    }
    if (s->rw_count >= TO8_RWLOG_MAX) {
        return;
    }
    us = cycle % 19968;
    gpl = us - (64 * 47 + 7);
    if (gpl < 0) {
        line = -1;
        x = 0;
    } else if (gpl < 200 * 64) {
        line = gpl >> 6;
        x = gpl & 63;
        if (x >= 40) {
            line++;
            x = 0;
        }
    } else {
        line = 200;
        x = 0;
    }
    s->rw_line[s->rw_count] = line;
    s->rw_x[s->rw_count] = (uint8_t)x;
    s->rw_addr[s->rw_count] = phys;
    s->rw_old[s->rw_count] = old;
    s->rw_new[s->rw_count] = value;
    s->rw_count++;
}

static inline void to8_ram_write(To770State *s, unsigned phys, uint8_t value)
{
    THOMSON_ENV_FLAG(dbg_dp48, "TO770_DP48_DEBUG");
    uint8_t *p = to8_ram_ptr(s, phys);
    uint8_t old = *p;

    if (dbg_dp48 && (phys == 0x4048 || phys == 0x6048)) {
        CPU6809State *env = cpu_env(s->cpu);

        fprintf(stderr, "w48 phys=%04x val=%02x pc=%04x\n", phys, value,
                env ? (unsigned)env->pc : 0);
    }
    *p = value;
    to8_vram_log(s, phys, old, value);
}

/* $0000-$3FFF: cartridge, internal BASIC ROM or a RAM/VRAM bank. */
static uint64_t to8_cart_read(void *opaque, hwaddr addr, unsigned size)
{
    THOMSON_ENV_FLAG(dbg_to8, "TO770_TO8_DEBUG");
    To770State *s = opaque;
    unsigned off = addr & 0x3fff;

    if (s->reg_cart & 0x20) {
        /* When the RAM bank covers the cartridge window the two 8 KB
         * halves are swapped, unlike the $A000 data window (DCMOTO
         * TO8rombank/Mgetto8d). */
        return *to8_ram_ptr(s, s->cart_vpage * 0x4000 + (off ^ 0x2000));
    }
    if (s->to8_soft_select) {
        uint8_t v = s->soft_rom[(s->to8_soft_bank * 0x4000 + off) & 0xffff];

        if (dbg_to8 && off >= 0x3ff0) {
            fprintf(stderr, "cartr %04x soft=%d bank=%d -> %02x\n",
                    off, s->to8_soft_select, s->to8_soft_bank, v);
        }
        return v;
    }
    if (!s->cart_nbanks) {
        return 0xff;
    }
    return s->cart_rom[((s->cart_bank % s->cart_nbanks) * 0x4000) + off];
}

static void to8_cart_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    THOMSON_ENV_FLAG(dbg_to8, "TO770_TO8_DEBUG");
    To770State *s = opaque;

    if (s->reg_cart & 0x20) {
        /* Bit 6 enables writes to the RAM bank (DCMOTO Mputto8d requires
         * both bits 5 and 6); the two 8 KB halves are swapped as on read. */
        if (s->reg_cart & 0x40) {
            unsigned off = addr & 0x3fff;

            to8_ram_write(s, s->cart_vpage * 0x4000 + (off ^ 0x2000),
                          value);
        }
        return;
    }
    if (addr < 0x2000) {
        if (dbg_to8) {
            fprintf(stderr, "cartw %04x v=%02x soft=%d bank=%d cart=%02x\n",
                    (unsigned)addr, (unsigned)value & 0xff, s->to8_soft_select,
                    s->to8_soft_bank, s->reg_cart);
        }
        if (s->to8_soft_select) {
            s->to8_soft_bank = addr & 3;
        } else {
            s->cart_bank = addr & 3;
        }
        to8_banks_update(s);
    }
}

static const MemoryRegionOps to8_cart_ops = {
    .read = to8_cart_read,
    .write = to8_cart_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $4000-$5FFF: 8 KB window on one of the two video pages. */
static uint64_t to8_vram_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[(s->to8_video_page ? 0x2000 : 0x0000) + (addr & 0x1fff)];
}

static void to8_vram_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    To770State *s = opaque;
    static int n;
    static int dbg = -1;

    if (dbg < 0) {
        dbg = getenv("TO770_VRAMT") ? 1 : 0;
    }
    if (dbg && n < 40) {
        fprintf(stderr, "vramw %04x=%02x page=%d pdr=%02x ddr=%02x\n",
                (unsigned)addr, (unsigned)value & 0xff,
                s->to8_video_page, s->mc.pdr, s->mc.ddr);
        n++;
    }
    to8_ram_write(s, (s->to8_video_page ? 0x2000 : 0x0000) + (addr & 0x1fff),
                  value);
}

static const MemoryRegionOps to8_vram_ops = {
    .read = to8_vram_read,
    .write = to8_vram_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $6000-$7FFF and $8000-$9FFF are the two 8 KB halves of the 16 KB user
 * RAM (video page 1).  DCMOTO maps $6000 to physical 0x4000 and $8000 to
 * physical 0x6000. */
static uint64_t to8_sys_lo_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[0x4000 + (addr & 0x1fff)];
}

static void to8_sys_lo_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    to8_ram_write(s, 0x4000 + (addr & 0x1fff), value);
}

static const MemoryRegionOps to8_sys_lo_ops = {
    .read = to8_sys_lo_read,
    .write = to8_sys_lo_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t to8_sys_hi_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[0x6000 + (addr & 0x1fff)];
}

static void to8_sys_hi_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    to8_ram_write(s, 0x6000 + (addr & 0x1fff), value);
}

static const MemoryRegionOps to8_sys_hi_ops = {
    .read = to8_sys_hi_read,
    .write = to8_sys_hi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $A000-$BFFF and $C000-$DFFF: the 16 KB bank, split and swapped. */
static uint64_t to8_data_lo_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return *to8_ram_ptr(s, s->data_vpage * 0x4000 + 0x0000 + (addr & 0x1fff));
}

static void to8_data_lo_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    To770State *s = opaque;

    to8_ram_write(s, s->data_vpage * 0x4000 + 0x0000 + (addr & 0x1fff),
                  value);
}

static const MemoryRegionOps to8_data_lo_ops = {
    .read = to8_data_lo_read,
    .write = to8_data_lo_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t to8_data_hi_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return *to8_ram_ptr(s, s->data_vpage * 0x4000 + 0x2000 + (addr & 0x1fff));
}

static void to8_data_hi_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    To770State *s = opaque;

    to8_ram_write(s, s->data_vpage * 0x4000 + 0x2000 + (addr & 0x1fff),
                  value);
}

static const MemoryRegionOps to8_data_hi_ops = {
    .read = to8_data_hi_read,
    .write = to8_data_hi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $E000-$FFFF: 8 KB BIOS window (two halves selected by 6846 port bit 4).
 * When the SDDRIVE extension is selected, its EEPROM overlays $E000-$E6FF on
 * reads and the SPI register appears at $E7BF (GAL address decode). */
static uint64_t to8_bios_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;
    uint8_t v;

    if (sddrive_eeprom_read(s, addr, &v)) {
        return v;
    }
    if (addr == 0x7BF) {
        return sddrive_reg_read(s);
    }
    return s->bios[(s->to8_bios_bank ? 0x2000 : 0x0000) + (addr & 0x1fff)];
}

static void to8_bios_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    To770State *s = opaque;

    if (addr == 0x7BF) {
        sddrive_reg_write(s, value);
    }
}

static const MemoryRegionOps to8_bios_ops = {
    .read = to8_bios_read,
    .write = to8_bios_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* Recompute the DATA and CART windows.  Compat mode uses DDRB bits 3-7 as
 * the bank latch (MAME to8_update_ram_bank). */
void to8_banks_update(void *opaque)
{
    To770State *s = opaque;
    uint8_t portb;

    if (s->is_mo6) {
        mo6_banks_update(s);
        return;
    }
    if (!s->is_to8) {
        return;
    }
    if (s->reg_sys1 & 0x10) {
        s->data_vpage = s->reg_ram & 0x1f;
    } else {
        portb = ~s->pia[0].ddrb;
        switch (portb & 0xf8) {
        case 0xf0: s->data_vpage = 2; break;
        case 0xe8: s->data_vpage = 3; break;
        case 0x18: s->data_vpage = 4; break;
        case 0x58: s->data_vpage = 5; break;
        case 0x98: s->data_vpage = 6; break;
        case 0xd8: s->data_vpage = 7; break;
        default: break;
        }
    }
    s->cart_vpage = s->reg_cart & 0x1f;
}

uint64_t to8_vreg_read(To770State *s, hwaddr off)
{
    switch (off) {
    case 0: {
        /* The data port auto-increments after a read (MAME to8_vreg_r).
         * The BIOS reads the palette back to compute the pastel variants;
         * without the increment the computed table is wrong and BASIC
         * ends up with a green background instead of cyan. */
        uint8_t c = s->pal_data[s->pal_idx];

        s->pal_idx = (s->pal_idx + 1) & 31;
        return c;
    }
    case 1:
        return s->pal_idx;
    default:
        return 0;
    }
}

void to8_vreg_write(To770State *s, hwaddr off, uint64_t value)
{
    THOMSON_ENV_FLAG(dbg_pal, "TO770_PAL_DEBUG");
    THOMSON_ENV_FLAG(dbg_to8, "TO770_TO8_DEBUG");
    uint8_t v = value;

    switch (off) {
    case 0: {
        unsigned idx;

        if (dbg_pal) {
            CPU6809State *env = cpu_env(s->cpu);

            fprintf(stderr, "pal %lldus pc=%04x x=%04x [%02d] = %02x\n",
                    (long long)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000),
                    (unsigned)env->pc, (unsigned)env->x, s->pal_idx, v);
        }
        s->pal_data[s->pal_idx] = v;
        idx = s->pal_idx / 2;
        s->palette[idx] = s->pal_data[2 * idx] |
                          (s->pal_data[2 * idx + 1] << 8);
        s->palette[idx] &= 0x1fff;
        to8_video_log(s, 0, idx, s->palette[idx]);
        s->pal_idx = (s->pal_idx + 1) & 31;
        break;
    }
    case 1:
        if (dbg_pal) {
            fprintf(stderr, "paladdr %lldus = %02x\n",
                    (long long)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000),
                    v & 31);
        }
        s->pal_idx = v & 31;
        break;
    case 2:
        s->video_mode = v;
        to8_video_log(s, 1, 0, v);
        if (dbg_to8) {
            CPU6809State *env = cpu_env(s->cpu);

            fprintf(stderr, "MODE %u %02x\n", (unsigned)env->cycles, v);
        }
        break;
    case 3:
        s->reg_sys2 = v & 0xf0;
        s->border_col = v & 15;
        s->to8_page = v >> 6;
        to8_video_log(s, 2, 0, s->to8_page);
        to8_video_log(s, 3, 0, s->border_col);
        if (dbg_to8) {
            CPU6809State *env = cpu_env(s->cpu);

            fprintf(stderr, "SYS2 %u %02x\n", (unsigned)env->cycles, v);
        }
        break;
    }
}

/* Position within the video frame in MAME's "gpl" units (1 us, 19968 us
 * per frame, 64 us per scanline).  The BIOS reads $E7E7 to synchronise:
 * bit 5 is a per-scanline pulse (inil) and bit 7 the vertical init. */
uint32_t to8_video_gpl(To770State *s)
{
    int64_t us;

    /* Use the CPU cycle counter (1 cycle = 1 us at 1 MHz) rather than the
     * icount clock: the demos time their raster palette writes with
     * instruction-cycle delay loops, so the line they land on must be
     * computed from the real executed cycles. */
    if (s->cpu) {
        us = (int64_t)cpu_env(s->cpu)->cycles % 19968;
    } else {
        us = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000) % 19968;
    }
    int64_t gpl = us - 64 * 47 - 7;

    if (gpl < 0) {
        gpl += 19968;
    }
    return gpl;
}

/* Visible scanline (0..199) at the current virtual time, or -1 outside. */
int to8_video_line(To770State *s)
{
    uint32_t gpl = to8_video_gpl(s);

    if (gpl >= 200 * 64) {
        return -1;
    }
    return gpl >> 6;
}

void to8_video_log(To770State *s, int kind, int idx, unsigned value)
{
    THOMSON_ENV_FLAG(dbg_vchg, "TO770_VCHG_DEBUG");
    int64_t cycle, frame;
    uint32_t us;
    int32_t gpl;
    int line, x;

    if (s->cpu) {
        cycle = cpu_env(s->cpu)->cycles;
        frame = cycle / 19968;
        us = cycle % 19968;
    } else {
        cycle = 0;
        frame = s->log_frame;
        us = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000) % 19968;
    }

    /* File every write under the guest frame it happened in.  When the CPU
     * reaches the next frame, publish the log we have: it holds exactly one
     * complete frame.  Starting the new log on the first write of the new
     * frame is what the raster needs; a timer driven in virtual nanoseconds
     * drifts by several scanlines because icount advances a fixed amount of
     * time per instruction, not per CPU cycle, so early-frame writes used to
     * be attached to the previous frame and lost (the top of FRACTALAND and
     * the MULTIMODES 80-column band then showed the wrong mode). */
    if (frame != s->log_frame) {
        if (s->published_frame == s->log_frame) {
            /* The frame was already rendered at the end of its visible
             * area; keep the bottom-vblank writes as the next base state,
             * then start the log for the new frame. */
            to770_video_apply_pending(s);
            s->vchg_count = 0;
            s->log_frame = frame;
        } else {
            to770_video_frame_flush(s);
            s->log_frame = frame;
        }
    }

    gpl = us - (64 * 47 + 7);
    if (gpl < 0) {
        line = -1;              /* vblank before the visible area */
        x = 0;
    } else if (gpl < 200 * 64) {
        line = gpl >> 6;
        x = gpl & 63;
        if (x >= 40) {
            /* Horizontal blank: the write reaches the first group of the
             * next line, exactly like a write in the border. */
            line++;
            x = 0;
        }
    } else {
        line = 200;             /* vblank after the visible area */
        x = 0;
    }
    if (kind == 1 || kind == 2) {
        /* The mode/page written by the copper applies from the next
         * scanline.  Without this the first line of each MULTIMODES band
         * showed a dotted row that neither the machine nor the reference
         * video has: the new mode displayed the band data one line early. */
        if (line >= 0 && line < 200) {
            line++;
        }
    }
    if (dbg_vchg && kind == 0) {
        CPU6809State *env = s->cpu ? cpu_env(s->cpu) : NULL;

        fprintf(stderr, "vchg cyc=%u line=%d x=%d idx=%d val=%04x\n",
                env ? (unsigned)env->cycles : 0, line, x, idx,
                (unsigned)value);
    }
    if (dbg_vchg && kind == 1) {
        CPU6809State *env = s->cpu ? cpu_env(s->cpu) : NULL;

        fprintf(stderr, "vchgmode cyc=%u line=%d x=%d val=%02x\n",
                env ? (unsigned)env->cycles : 0, line, x, (unsigned)value);
    }
    {
        int n = s->vchg_count;
        int pos = n;

        if (n >= TO8_VCHG_MAX) {
            return;
        }
        /* Keep the log sorted by scanline/group.  A mode or page write is
         * logged on the next line, so a following write at the current
         * position (e.g. the border from the same $E7DD write, or a pixel
         * palette write) can arrive behind it; the frame replay relies on
         * this order and would otherwise stop at the inversion and drop
         * all the later palette changes (Sonic 2 title bands).  Insert
         * stably so equal line/group entries keep their chronological
         * order. */
        while (pos > 0) {
            int pl = s->vchg_line[pos - 1];
            int px = s->vchg_x[pos - 1];

            if (pl < line || (pl == line && px <= x)) {
                break;
            }
            pos--;
        }
        if (pos < n) {
            size_t count = (size_t)(n - pos);

            memmove(&s->vchg_line[pos + 1], &s->vchg_line[pos],
                    count * sizeof(s->vchg_line[0]));
            memmove(&s->vchg_kind[pos + 1], &s->vchg_kind[pos],
                    count * sizeof(s->vchg_kind[0]));
            memmove(&s->vchg_idx[pos + 1], &s->vchg_idx[pos],
                    count * sizeof(s->vchg_idx[0]));
            memmove(&s->vchg_x[pos + 1], &s->vchg_x[pos],
                    count * sizeof(s->vchg_x[0]));
            memmove(&s->vchg_val[pos + 1], &s->vchg_val[pos],
                    count * sizeof(s->vchg_val[0]));
        }
        s->vchg_line[pos] = line;
        s->vchg_kind[pos] = kind;
        s->vchg_idx[pos] = idx;
        s->vchg_x[pos] = x;
        s->vchg_val[pos] = value;
        s->vchg_count = n + 1;
    }
}

uint64_t to8_ga_read(To770State *s, hwaddr off)
{

    switch (off) {
    case 0:
        return s->reg_sys2 & 0xf0;
    case 1:
        return s->reg_ram & 0x1f;
    case 2:
        return s->reg_cart;
    default: {
        uint32_t gpl = to8_video_gpl(s);
        unsigned inil = ((gpl & 63) <= 40) ? 1 : 0;
        unsigned init = (gpl < 64 * 200 - 24) ? 1 : 0;

        return (init << 7) | (inil << 5);
    }
    }
}

void to8_ga_write(To770State *s, hwaddr off, uint64_t value)
{
    THOMSON_ENV_FLAG(dbg_to8, "TO770_TO8_DEBUG");
    uint8_t v = value;

    if (dbg_to8) {
        fprintf(stderr, "GA[%d]=%02x (sys1=%02x ram=%02x cart=%02x)\n",
                (int)off, v, s->reg_sys1, s->reg_ram, s->reg_cart);
    }

    switch (off) {
    case 0:
        break;
    case 1:
        if (s->reg_sys1 & 0x10) {
            s->reg_ram = v;
            to8_banks_update(s);
        }
        break;
    case 2:
        s->reg_cart = v;
        to8_banks_update(s);
        break;
    case 3:
        s->reg_sys1 = v;
        to8_banks_update(s);
        sddrive_update_select(s);
        break;
    }
}

/* Called when the 6846 port changes: video page, BIOS half, BASIC select. */
void to8_port_write(To770State *s, uint8_t data)
{
    THOMSON_ENV_FLAG(dbg_to8, "TO770_TO8_DEBUG");
    if (dbg_to8) {
        fprintf(stderr, "port %02x @%u: bios=%d soft=%d\n",
                data, (unsigned)cpu_env(s->cpu)->cycles,
                (data & 0x10) ? 1 : 0, (data & 0x04) ? 1 : 0);
    }
    /* bit 0: which of the two 8 KB video planes the $4000 window shows.
     * The BIOS and BASIC write the shape plane with bit 0 set and the
     * colour plane (palette at the end) with bit 0 clear, matching the
     * renderer's plane roles. */
    s->to8_video_page = (data & 0x01) ? 1 : 0;
    s->to8_bios_bank = (data & 0x10) ? 1 : 0;
    s->to8_soft_select = (data & 0x04) ? 1 : 0;
    if (!s->to9_kbd) {
        to8_kbd_ack(s, (data & 0x20) ? 1 : 0);
    }
    to8_banks_update(s);
}

/* 6846 port input pins: only the caps-lock line is wired on the TO8
 * (MAME to8_timer_port_in, bit 3 low when caps lock is on). */
uint8_t to8_timer_port_in(To770State *s)
{
    int caps = s->to9_kbd ? s->k9_caps : s->kbd_caps;
    uint8_t v = caps ? 0x00 : 0x08;

    /* Bit 7: cassette input (MAME to8_timer_port_in / to9p_timer_port_in). */
    if (s->cass && to770_cassette_bit(s)) {
        v |= 0x80;
    }
    return v;
}

/* PIA0 port A: keyboard KTEST on bit 0, the rest pulled high. */
uint8_t to8_pia0_porta_in(void *opaque)
{
    To770State *s = opaque;

    return (to8_kbd_ktest(s) ? 0x01 : 0x00) | 0xfe;
}

/* TO9+ PIA0 port A: the keyboard hangs on the ACIA, so there is no KTEST
 * line; the port reads all ones (MAME to9p_sys_porta_in). */
uint8_t to9p_pia0_porta_in(void *opaque)
{
    To770State *s = opaque;

    /* MAME to9p_sys_porta_in: KTEST from the serial keyboard on bit 0
     * (1 while a key is down), the rest pulled high. */
    return (to9_kbd_ktest(s) ? 0x01 : 0x00) | 0xfe;
}


/* ------------------------------------------------------------------ */
/* TO8 keyboard (EF6804 protocol on the 6846 CP1 line)                 */
/* ------------------------------------------------------------------ */

typedef struct To8KeyDef {
    QKeyCode code;
    uint8_t line;
    uint8_t bit;
} To8KeyDef;

static const To8KeyDef to8_key_defs[] = {
    { Q_KEY_CODE_0, 9, 1 }, { Q_KEY_CODE_1, 5, 1 }, { Q_KEY_CODE_2, 4, 1 },
    { Q_KEY_CODE_3, 3, 1 }, { Q_KEY_CODE_4, 2, 1 }, { Q_KEY_CODE_5, 1, 1 },
    { Q_KEY_CODE_6, 0, 1 }, { Q_KEY_CODE_7, 6, 1 }, { Q_KEY_CODE_8, 7, 1 },
    { Q_KEY_CODE_9, 8, 1 },
    /* AZERTY positions: the label A is at the QWERTY Q position, ... */
    { Q_KEY_CODE_Q, 5, 2 }, { Q_KEY_CODE_B, 1, 7 }, { Q_KEY_CODE_C, 3, 7 },
    { Q_KEY_CODE_D, 3, 3 }, { Q_KEY_CODE_E, 3, 2 }, { Q_KEY_CODE_F, 2, 3 },
    { Q_KEY_CODE_G, 1, 3 }, { Q_KEY_CODE_H, 0, 3 }, { Q_KEY_CODE_I, 7, 2 },
    { Q_KEY_CODE_J, 6, 3 }, { Q_KEY_CODE_K, 7, 3 }, { Q_KEY_CODE_L, 8, 3 },
    { Q_KEY_CODE_SEMICOLON, 9, 3 }, { Q_KEY_CODE_N, 0, 7 },
    { Q_KEY_CODE_O, 8, 2 }, { Q_KEY_CODE_P, 9, 2 }, { Q_KEY_CODE_A, 5, 3 },
    { Q_KEY_CODE_R, 2, 2 }, { Q_KEY_CODE_S, 4, 3 }, { Q_KEY_CODE_T, 1, 2 },
    { Q_KEY_CODE_U, 6, 2 }, { Q_KEY_CODE_V, 2, 7 }, { Q_KEY_CODE_Z, 5, 7 },
    { Q_KEY_CODE_X, 4, 7 }, { Q_KEY_CODE_Y, 0, 2 }, { Q_KEY_CODE_W, 4, 2 },
    { Q_KEY_CODE_M, 6, 7 },
    { Q_KEY_CODE_UP, 0, 4 }, { Q_KEY_CODE_RIGHT, 0, 5 },
    { Q_KEY_CODE_LEFT, 1, 5 }, { Q_KEY_CODE_DOWN, 7, 5 },
    { Q_KEY_CODE_SHIFT, 9, 0 }, { Q_KEY_CODE_SHIFT_R, 9, 0 },
    { Q_KEY_CODE_CTRL, 7, 0 }, { Q_KEY_CODE_CTRL_R, 7, 0 },
    { Q_KEY_CODE_CAPS_LOCK, 8, 0 }, { Q_KEY_CODE_RET, 8, 6 },
    { Q_KEY_CODE_SPC, 6, 4 }, { Q_KEY_CODE_TAB, 6, 0 },
    { Q_KEY_CODE_ESC, 0, 6 }, { Q_KEY_CODE_INSERT, 1, 6 },
    { Q_KEY_CODE_DELETE, 2, 6 }, { Q_KEY_CODE_END, 2, 4 },
    { Q_KEY_CODE_HOME, 0, 6 },
    { Q_KEY_CODE_F1, 4, 0 }, { Q_KEY_CODE_F2, 0, 0 }, { Q_KEY_CODE_F3, 1, 0 },
    { Q_KEY_CODE_F4, 2, 0 }, { Q_KEY_CODE_F5, 3, 0 }, { Q_KEY_CODE_F6, 4, 0 },
    { Q_KEY_CODE_F7, 0, 0 }, { Q_KEY_CODE_F8, 1, 0 }, { Q_KEY_CODE_F9, 2, 0 },
    { Q_KEY_CODE_F10, 3, 0 },
    { Q_KEY_CODE_KP_0, 3, 6 }, { Q_KEY_CODE_KP_1, 2, 5 },
    { Q_KEY_CODE_KP_2, 4, 5 }, { Q_KEY_CODE_KP_3, 9, 6 },
    { Q_KEY_CODE_KP_4, 3, 5 }, { Q_KEY_CODE_KP_5, 5, 5 },
    { Q_KEY_CODE_KP_6, 5, 6 }, { Q_KEY_CODE_KP_7, 3, 4 },
    { Q_KEY_CODE_KP_8, 4, 4 }, { Q_KEY_CODE_KP_9, 6, 5 },
    { Q_KEY_CODE_KP_DECIMAL, 4, 6 }, { Q_KEY_CODE_KP_ENTER, 6, 6 },
    { Q_KEY_CODE_EQUAL, 1, 4 }, { Q_KEY_CODE_MINUS, 9, 4 },
    { Q_KEY_CODE_COMMA, 6, 7 }, { Q_KEY_CODE_DOT, 7, 7 },
    { Q_KEY_CODE_SLASH, 8, 7 }, { Q_KEY_CODE_GRAVE_ACCENT, 5, 0 },
    { Q_KEY_CODE_BRACKET_LEFT, 5, 4 }, { Q_KEY_CODE_BRACKET_RIGHT, 7, 4 },
    { Q_KEY_CODE_BACKSLASH, 7, 6 }, { Q_KEY_CODE_APOSTROPHE, 8, 5 },
};

void to8_kbd_set(To770State *s, QKeyCode code, bool down)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(to8_key_defs); i++) {
        const To8KeyDef *k = &to8_key_defs[i];

        if (k->code != code) {
            continue;
        }
        if (down) {
            s->kbd_matrix[k->line] |= 1 << k->bit;
        } else {
            s->kbd_matrix[k->line] &= ~(1 << k->bit);
        }
    }
}

/* Active-high matrix: bit 1 = pressed.  Shift and control are bit 0 of
 * lines 9 and 7 and are excluded from the scan (MAME to8_keyboard). */
static int to8_kbd_ktest(To770State *s)
{
    int line, bit;

    for (line = 0; line < 10; line++) {
        uint8_t port = s->kbd_matrix[line];

        if (line == 7 || line == 9) {
            port &= ~1;
        }
        for (bit = 0; bit < 8; bit++) {
            if (port & (1 << bit)) {
                return 1;
            }
        }
    }
    return 0;
}

static int to8_kbd_get_key(To770State *s)
{
    int control = (s->kbd_matrix[7] & 1) ? 0x100 : 0;
    int shift = (s->kbd_matrix[9] & 1) ? 0x080 : 0;
    int key = -1, line, bit;

    for (line = 0; line < 10; line++) {
        uint8_t port = s->kbd_matrix[line];

        if (line == 7 || line == 9) {
            port &= ~1;
        }
        for (bit = 0; bit < 8; bit++) {
            if (port & (1 << bit)) {
                key = line * 8 + bit;
            }
        }
    }
    if (key == -1) {
        s->kbd_last_key = 0xff;
        s->kbd_key_count = 0;
        return -1;
    }
    if (key == 64) {                    /* caps lock */
        if (s->kbd_last_key == key) {
            return -1;
        }
        s->kbd_last_key = key;
        s->kbd_caps = !s->kbd_caps;
        if (s->kbd_caps) {
            key |= 0x080;
        }
        return key;
    }
    if (key == s->kbd_last_key) {
        s->kbd_key_count++;
        if (s->kbd_key_count < 800 ||
            (s->kbd_key_count - 800) % 70) {
            return -1;
        }
        return key | shift | control;
    }
    s->kbd_last_key = key;
    s->kbd_key_count = 0;
    return key | shift | control;
}

static void to8_kbd_set_cp1(To770State *s, int level)
{
    to770_mc6846_set_cp1(s, level);
}

/*
 * The TO8 BIOS (and BASIC) decode a bit by counting iterations of a
 * three-instruction loop after a five-instruction prologue: a pulse that
 * lets the loop run four times is a 1, one that only reaches two is a 0.
 * QEMU's icount charges the same time to every instruction, so the real
 * MAME pulse widths (38/56 us) do not produce the same iteration counts.
 * Convert the loop iteration counts to the current instruction time
 * instead, which keeps the decoder working at any -icount shift.
 */
static int64_t to8_kbd_bit_ns(To770State *s, int bit)
{
    if (s->kbd_insn_ns <= 0) {
        s->kbd_insn_ns = icount_to_ns(icount_get() + 1) -
                         icount_to_ns(icount_get());
        if (s->kbd_insn_ns <= 0) {
            s->kbd_insn_ns = 4060;
        }
    }
    /* 5 prologue instructions, then a 3-instruction loop: aim at 1.5
     * iterations for a 0 and 4.5 for a 1, so that the polling phase
     * (up to two instructions) can never tip a 0 over the threshold. */
    return (bit ? 37 : 19) * s->kbd_insn_ns / 2;
}

static void to8_kbd_timer(void *opaque)
{
    To770State *s = opaque;
    int64_t d;
    static int dbg = -1;

    if (dbg < 0) {
        dbg = getenv("TO770_KBD_DEBUG") ? 1 : 0;
    }
    if (dbg) {
        fprintf(stderr, "kbd %lldus step=%d ack=%d data=%03x m5=%02x\n",
                (long long)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 1000),
                s->kbd_step, s->kbd_ack, s->kbd_data, s->kbd_matrix[5]);
    }

    if (!s->kbd_step) {
        int k = to8_kbd_get_key(s);

        if (!s->kbd_ack) {
            to8_kbd_set_cp1(s, 0);
        }
        to8_kbd_set_cp1(s, 1);
        if (k == -1) {
            d = 1000000;                /* 1 ms poll */
        } else {
            s->kbd_data = k;
            s->kbd_step = 1;
            d = 100000;                 /* 100 us */
        }
    } else if (s->kbd_step == 255) {
        s->kbd_last_key = 0xff;
        s->kbd_key_count = 0;
        s->kbd_step = 0;
        to8_kbd_set_cp1(s, 1);
        d = 1000000;
    } else if (s->kbd_step == 1) {
        to8_kbd_set_cp1(s, 0);
        s->kbd_step = 255;
        d = 100000000;                  /* 100 ms timeout */
    } else if (s->kbd_step == 117) {
        to8_kbd_set_cp1(s, 0);
        s->kbd_step = 255;
        d = 100000000;
    } else if (s->kbd_step & 1) {
        to8_kbd_set_cp1(s, 0);
        d = 100000;
        s->kbd_step++;
    } else {
        int bpos = 8 - ((s->kbd_step - 100) / 2);
        int bit = (s->kbd_data >> bpos) & 1;

        to8_kbd_set_cp1(s, 1);
        d = to8_kbd_bit_ns(s, bit);
        s->kbd_step++;
    }
    timer_mod(s->kbd_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + d);
}

/* CPU ack line (6846 port bit 5) changed. */
static void to8_kbd_ack(To770State *s, int data)
{
    int64_t len_ns;

    if (data == s->kbd_ack) {
        return;
    }
    s->kbd_ack = data;
    if (data) {
        len_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->kbd_signal_ns;
        if (s->kbd_data == 0x0fff) {
            if (len_ns >= 600000 && len_ns <= 800000) {
                s->kbd_last_key = 0xff;
                s->kbd_key_count = 0;
                s->kbd_caps = 1;
                s->kbd_data = 0;
                s->kbd_step = 0;
                timer_mod(s->kbd_timer,
                          qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000000);
            } else {
                s->kbd_step = 0;
                timer_mod(s->kbd_timer,
                          qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000000);
                if (len_ns >= 1200000 && len_ns <= 1400000) {
                    s->kbd_caps = 1;
                } else if (len_ns >= 1800000 && len_ns <= 2000000) {
                    s->kbd_caps = 0;
                }
            }
        } else {
            s->kbd_step = 0;
            timer_mod(s->kbd_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000000);
        }
    } else {
        if (s->kbd_step == 255) {
            s->kbd_step = 99;
            timer_mod(s->kbd_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 400000);
        } else {
            s->kbd_data = 0x0fff;
            s->kbd_step = 91;
            timer_mod(s->kbd_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 400000);
            s->kbd_signal_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        }
    }
}

/* Keyboard interface state: the 6804 transfer automaton, not the timer.
 * Called at power-on (after the timer is created) and on every warm
 * reset, where the timer already exists. */
static void to8_kbd_state_reset(To770State *s)
{
    memset(s->kbd_matrix, 0, sizeof(s->kbd_matrix));
    s->kbd_ack = 1;
    s->kbd_caps = 1;
    s->kbd_step = 0;
    s->kbd_data = 0;
    s->kbd_last_key = 0xff;
    s->kbd_key_count = 0;
    s->kbd_insn_ns = 0;
    if (s->kbd_timer) {
        timer_mod(s->kbd_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000000);
    }
}

static void to8_kbd_reset(To770State *s)
{
    if (!s->kbd_timer) {
        s->kbd_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, to8_kbd_timer, s);
    }
    to8_kbd_state_reset(s);
}

static void to8_load_roms(To770State *s, MachineState *machine)
{
    const char *basic = getenv("TO770_BASIC");

    s->bios = g_malloc0(0x4000);
    if (machine->firmware) {
        gchar *data = NULL;
        gsize size = 0;

        if (!g_file_get_contents(machine->firmware, &data, &size, NULL)) {
            error_report("to8d: cannot open BIOS '%s'", machine->firmware);
            exit(1);
        }
        if (size > 0x4000) {
            size = 0x4000;
        }
        memcpy(s->bios, data, size);
        g_free(data);
    }
    s->soft_rom = g_malloc0(0x10000);
    s->soft_rom_size = 0x10000;
    if (basic && basic[0]) {
        gchar *data = NULL;
        gsize size = 0;

        if (!g_file_get_contents(basic, &data, &size, NULL)) {
            error_report("to8d: cannot open BASIC '%s'", basic);
            exit(1);
        }
        memcpy(s->soft_rom, data, MIN(size, (gsize)0x10000));
        g_free(data);
    }
}

/* Warm reset (QEMU "system_reset", the monitor `system_reset`, the SDL
 * reset shortcut): the CPU restarts from the reset vector, but every
 * peripheral must return to its power-on state too.  Without this the BIOS
 * resets into a machine whose PIA/6846/video registers still hold the
 * previous program's state and it hangs waiting for a handshake (observed
 * as "reset does nothing": the last picture stays frozen on screen).
 *
 * RAM, the ROMs and the inserted media keep their contents, like the real
 * machine: only the interface registers, the bank selection and the video
 * raster state are cleared. */
static void to8_machine_reset(void *opaque)
{
    To770State *s = opaque;

    s->cart_vpage = 0;
    s->data_vpage = 0;
    s->cart_bank = 0;
    s->to8_soft_bank = 0;
    s->to8_soft_select = 0;
    /* The ROM half selected at power-on holds the real reset vector
     * ($FEEA): it stores the cold-boot entry in $6055 and only then
     * switches to the other half ($FDC8).  Selecting the other half here
     * would skip that setup (and the soft-reset hook at $6088). */
    s->to8_bios_bank = 1;
    s->to8_video_page = 0;
    s->to8_page = 0;
    s->reg_sys1 = s->reg_sys2 = s->reg_ram = s->reg_cart = 0;
    s->video_mode = 0;
    s->border_col = 0;
    s->pal_idx = 0;
    s->ga[0] = s->ga[1] = s->ga[2] = s->ga[3] = 0;
    memset(s->palette, 0, sizeof(s->palette));
    memset(s->pal_data, 0, sizeof(s->pal_data));

    /* PIA: data/direction/control registers only; the input handlers stay. */
    s->pia[0].ora = s->pia[0].orb = 0;
    s->pia[0].ddra = s->pia[0].ddrb = 0;
    s->pia[0].cra = s->pia[0].crb = 0;
    s->pia[0].cb1_level = 0;
    s->pia[1].ora = s->pia[1].orb = 0;
    s->pia[1].ddra = s->pia[1].ddrb = 0;
    s->pia[1].cra = s->pia[1].crb = 0;
    s->pia[1].cb1_level = 0;
    s->bank = 0;
    s->joy_dirs = s->joy_buttons = 0;
    s->pia_irq_level = 0;
    s->last_50hz_frame = -1;

    thmfc1_reset(&s->fdc);
    to770_mc6846_reset(s);
    s->mc.pdr = 0x10;              /* bit 4: ROM half holding $FEEA */
    if (s->to9_kbd) {
        to9_kbd_reset(s);
    } else {
        to8_kbd_state_reset(s);
    }
    to770_buzzer_set(s, 0);
    to770_dac_set(s, 32);          /* DAC silence */
    to770_video_reset(s);
    to8_banks_update(s);

    /* The CPU sits earlier in QEMU's reset container than this handler, so
     * its reset already fetched the vector from $FFFE while the 6846 port
     * still selected the previous program's ROM half.  Fetch it again now
     * that the port is back to its power-on value (PDR bit 4 = 0). */
    if (s->cpu) {
        CPU6809State *env = cpu_env(s->cpu);
        uint8_t vec[2] = { 0, 0 };

        address_space_read(&address_space_memory, 0xfffe,
                           MEMTXATTRS_UNSPECIFIED, vec, sizeof(vec));
        env->pc = ((uint32_t)vec[0] << 8) | vec[1];
    }
}

/* TO8D and TO9+ share the whole board; the TO9+ only replaces the 6804
 * keyboard with the serial ACIA one (to9_kbd.c) and drops the KTEST line. */
static void to8_machine_init_common(MachineState *machine, int to9p)
{
    To770State *s = (To770State *)machine;
    MemoryRegion *sys = get_system_memory();

    s->is_to8 = 1;
    s->to9_kbd = to9p;
    s->ram_size = 512 * 1024;
    s->ram = g_malloc0(s->ram_size);
    s->data_vpage = 0;
    s->cart_vpage = 0;
    s->cart_bank = 0;
    s->cart_nbanks = 0;
    s->to8_soft_bank = 0;
    s->to8_bios_bank = 0;
    s->reg_sys1 = s->reg_sys2 = s->reg_ram = s->reg_cart = 0;
    s->video_mode = 0;
    s->border_col = 0;
    s->pal_idx = 0;
    memset(s->palette, 0, sizeof(s->palette));

    to8_load_roms(s, machine);
    to770_test_hooks_init(s);
    sddrive_init(s);

    if (machine->kernel_filename) {
        gchar *data = NULL;
        gsize size = 0;

        if (!g_file_get_contents(machine->kernel_filename, &data, &size,
                                 NULL)) {
            error_report("to8d: cannot open cartridge '%s'",
                         machine->kernel_filename);
            exit(1);
        }
        memset(s->cart_rom, 0xff, sizeof(s->cart_rom));
        memcpy(s->cart_rom, data, MIN(size, (gsize)sizeof(s->cart_rom)));
        s->cart_nbanks = (size + 0x3fff) / 0x4000;
        s->cart_is_rom = 1;
        g_free(data);
    } else {
        memset(s->cart_rom, 0xff, sizeof(s->cart_rom));
    }

    thmfc1_init(&s->fdc);
    {
        /* -drive if=none,id=fd0,format=raw,file=disk.fd */
        BlockBackend *blk = blk_by_name("fd0");
        DriveInfo *dinfo = drive_get(IF_FLOPPY, 0, 0);

        if (!blk && dinfo) {
            blk = blk_by_legacy_dinfo(dinfo);
        }
        if (blk) {
            thmfc1_attach(&s->fdc, blk);
        }
    }
    to770_mc6846_init(s);

    memory_region_init_io(&s->cart, NULL, &to8_cart_ops, s, "to8.cart", 0x4000);
    memory_region_add_subregion(sys, 0x0000, &s->cart);

    memory_region_init_io(&s->vram_mr, NULL, &to8_vram_ops, s, "to8.vram",
                          0x2000);
    memory_region_add_subregion(sys, 0x4000, &s->vram_mr);

    memory_region_init_io(&s->base_ram_mr, NULL, &to8_sys_lo_ops, s,
                          "to8.syslo", 0x2000);
    memory_region_add_subregion(sys, 0x6000, &s->base_ram_mr);

    memory_region_init_io(&s->bank_ram_mr, NULL, &to8_sys_hi_ops, s,
                          "to8.syshi", 0x2000);
    memory_region_add_subregion(sys, 0x8000, &s->bank_ram_mr);

    memory_region_init_io(&s->data_lo_mr, NULL, &to8_data_lo_ops, s,
                          "to8.datalo", 0x2000);
    memory_region_add_subregion(sys, 0xa000, &s->data_lo_mr);

    memory_region_init_io(&s->data_hi_mr, NULL, &to8_data_hi_ops, s,
                          "to8.datahi", 0x2000);
    memory_region_add_subregion(sys, 0xc000, &s->data_hi_mr);

    memory_region_init_io(&s->bios_mr, NULL, &to8_bios_ops, s, "to8.bios",
                          0x2000);
    memory_region_add_subregion(sys, 0xe000, &s->bios_mr);

    memory_region_init_io(&s->io_mr, NULL, &to770_io_ops, s, "to8.io", 0x40);
    memory_region_add_subregion(sys, 0xe7c0, &s->io_mr);

    s->pia[0].ddra = s->pia[0].ddrb = 0x00;
    s->pia[1].ddra = s->pia[1].ddrb = 0x00;
    s->pia[1].porta_in = to770_pia1_porta_in;
    s->pia[1].portb_in = to770_pia1_portb_in;
    s->pia[1].opaque = s;
    s->pia[0].porta_in = to9p ? to9p_pia0_porta_in : to8_pia0_porta_in;
    s->pia[0].opaque = s;
    s->bank = 0;

    if (to9p) {
        to9_kbd_init(s);
    } else {
        to8_kbd_reset(s);
    }
    to770_keys_init(s);
    to770_cassette_init(s);
    qemu_register_reset(to8_machine_reset, s);
    to770_register_powerdown();

    {
        CPUState *cs = cpu_create(machine->cpu_type);
        CPU6809State *env = cpu_env(cs);
        const char *v;

        s->cpu = cs;
        s->cpu_irq = qdev_get_gpio_in(DEVICE(cs), 0);
        if ((v = getenv("TO770_ENTRY"))) env->pc = strtoul(v, NULL, 0) & 0xffff;
        if ((v = getenv("TO770_DP"))) env->dp = strtoul(v, NULL, 0) & 0xff;
        if ((v = getenv("TO770_CC"))) env->cc = strtoul(v, NULL, 0) & 0xff;
        if ((v = getenv("TO770_S"))) env->s = strtoul(v, NULL, 0) & 0xffff;
    }

    s->video = to770_video_create(s);
    thomson_vmstate_register(s);
}

static void to8_machine_init(MachineState *machine)
{
    to8_machine_init_common(machine, 0);
}

static void to9p_machine_init(MachineState *machine)
{
    to8_machine_init_common(machine, 1);
}

static void to8_class_init(MachineClass *mc)
{
    mc->desc = "Thomson TO8D";
    mc->init = to8_machine_init;
    mc->default_cpu_type = TYPE_M6809_CPU;
    mc->default_ram_size = 0;
    mc->max_cpus = 1;
    mc->no_serial = 1;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
}

static void to9p_class_init(MachineClass *mc)
{
    mc->desc = "Thomson TO9+";
    mc->init = to9p_machine_init;
    mc->default_cpu_type = TYPE_M6809_CPU;
    mc->default_ram_size = 0;
    mc->max_cpus = 1;
    mc->no_serial = 1;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
}

DEFINE_MACHINE_EXTENDED("to8d", MACHINE, To770State, to8_class_init, false, NULL)
DEFINE_MACHINE_EXTENDED("to9p", MACHINE, To770State, to9p_class_init, false, NULL)
