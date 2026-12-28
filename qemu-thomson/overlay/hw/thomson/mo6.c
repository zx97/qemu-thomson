/*
 * Thomson MO6 (and its Olivetti Prodest PC 128 sibling).
 *
 * The MO6 is the MO5's successor built on TO8 technology: the same system
 * and video gate array, 128 KB of RAM, a 64 KB internal ROM (BASIC 1 and
 * BASIC 128 / extended BIOS) and the MO5 cartridge port.  It is MO5
 * compatible but not TO compatible.
 *
 * Memory map (MAME mo6_state::mo6_map, thomson_m.cpp):
 *
 *   $0000-$1FFF  8 KB window on the video planes (PIA0 PRA bit 0 selects
 *                which half: 0 -> RAM+$2000, 1 -> RAM+$0000)
 *   $2000-$3FFF  system RAM, fixed at RAM+$6000
 *   $4000-$5FFF  system RAM, fixed at RAM+$4000
 *   $6000-$7FFF  data window, RAM page p at p*$4000+$2000
 *   $8000-$9FFF  data window, RAM page p at p*$4000
 *   $A7C0-$A7FF  I/O: PIA0, extension latch, PIA1, palette, gate array
 *   $B000-$BFFF  cartridge / internal ROM / RAM window, last 4 KB of the
 *                16 KB page
 *   $C000-$EFFF  same window, first 12 KB
 *   $F000-$FFFF  internal ROM: BASIC1[$3000 + b*$4000], b = PIA0 PRA bit 5
 *
 * The gate array is the TO8 one, moved to $A7E4-$A7E7, and the EF9369
 * palette sits at $A7DA-$A7DD.  Video is the TO8 engine, except that mode
 * 0 renders the MO5 colour format (two nibbles) instead of the TO7/70
 * pastel encoding (MAME: TO8_VIDEO with set_is_mo(true)).
 *
 * References: MAME's mo6_state (thomson_m.cpp, BSD-3-Clause) for the bank
 * table and the keyboard scan, DCMO5 for the MO5 compatibility details.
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
#include "ui/console.h"
#include "ui/input.h"
#include "cpu.h"
#include "exec/icount.h"
#include "to770.h"

#define TYPE_MO6_MACHINE MACHINE_TYPE_NAME("mo6")

static uint8_t mo6_porta_out(To770State *s);

/* ------------------------------------------------------------------ */
/* Bank table                                                          */
/*                                                                      */
/* RAM is 128 KB: eight 16 KB pages.  The data windows see page p as    */
/* [$8000]=p*16K..+8K and [$6000]=p*16K+8K..+16K.  The cartridge window */
/* sees a 16 KB page split as [$C000]=+0..12K and [$B000]=+12K..16K.    */
/* ------------------------------------------------------------------ */

void mo6_banks_update(To770State *s)
{
    unsigned data_bank = 0;
    int b = (mo6_porta_out(s) >> 5) & 1;
    uint8_t *lo = NULL, *hi = NULL;
    int ro = 1;

    if (s->reg_sys1 & 0x10) {
        data_bank = s->reg_ram & 7;
    }
    s->mo6_data_vpage = data_bank;

    if (((s->reg_sys1 & 0x40) && (s->reg_cart & 0x20)) ||
        (!(s->reg_sys1 & 0x40) && (s->mo5_reg_cart & 4))) {
        /* RAM space */
        if (s->reg_sys1 & 0x40) {
            unsigned p = s->reg_cart & 7;

            lo = s->ram + 0x3000 + p * 0x4000;
            hi = s->ram + p * 0x4000;
            ro = (s->reg_cart & 0x40) == 0;
        } else if (s->cart_nbanks == 4) {
            /* "JANE"-style cartridge bank switching */
            unsigned p = s->mo5_reg_cart & 3;

            lo = s->cart_rom + p * 0x4000;
            hi = lo + 0x1000;
            ro = 1;
        } else {
            /* RAM from the MO5 network extension */
            unsigned p = (s->mo5_reg_cart & 3) | 4;

            lo = s->ram + 0x3000 + p * 0x4000;
            hi = s->ram + p * 0x4000;
            ro = (s->mo5_reg_cart & 8) == 0;
        }
    } else if (s->reg_sys2 & 0x20) {
        /* Internal ROM: PIA0 PRA bit 5 and gate-array sys2 bit 4 pick the
         * 16 KB page.  MAME splits a ROM page as 4 KB at $B000 and 12 KB at
         * $C000 (mo6_update_cart_bank), unlike the RAM pages above. */
        unsigned bank = b + ((s->reg_sys2 & 0x10) ? 6 : 4);

        switch (bank) {
        case 4:
            lo = NULL;                  /* no cartridge in this slot */
            hi = s->soft_rom;
            break;
        case 5:
            lo = s->soft_rom + 0x3000;
            hi = s->soft_rom + 0x4000;
            break;
        case 6:
            lo = s->soft_rom + 0x8000;
            hi = s->soft_rom + 0x9000;
            break;
        default:
            lo = s->soft_rom + 0xc000;
            hi = s->soft_rom + 0xd000;
            break;
        }
        ro = 1;
    } else if (s->cart_nbanks) {
        unsigned p = s->cart_bank % s->cart_nbanks;

        lo = s->cart_rom + p * 0x4000;
        hi = lo + 0x1000;
        ro = 1;
    }

    s->mo6_cart_lo = lo;
    s->mo6_cart_hi = hi;
    s->mo6_cart_ro = ro;
    s->mo6_bios_bank = b;
}

/* ------------------------------------------------------------------ */
/* Memory windows                                                      */
/* ------------------------------------------------------------------ */

static uint8_t mo6_bios_read(To770State *s, hwaddr off)
{
    return s->soft_rom[0x3000 + s->mo6_bios_bank * 0x4000 + (off & 0x1fff)];
}

static uint64_t mo6_read(To770State *s, uint8_t *base, hwaddr off)
{
    return base ? base[off] : 0xff;
}

/* $A000-$A7BF: external controller EPROM window (SDDISK, CD90-640...).
 * The controller firmware is position independent and derives its DP from
 * its own PC page, so it addresses the MO6 PIA1 at $A7CC-$A7CF exactly
 * like the MO5. */
static uint64_t mo6_ext_rom_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    if (!s->mo5_ext_rom) {
        return 0xff;
    }
    return s->mo5_ext_rom[addr & 0x7ff];
}

static void mo6_ext_rom_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
}

static const MemoryRegionOps mo6_ext_rom_ops = {
    .read = mo6_ext_rom_read,
    .write = mo6_ext_rom_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t mo6_vram_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[(mo6_porta_out(s) & 1 ? 0 : 0x2000) + (addr & 0x1fff)];
}

static void mo6_vram_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    To770State *s = opaque;

    s->ram[(mo6_porta_out(s) & 1 ? 0 : 0x2000) + (addr & 0x1fff)] = value;
}

static const MemoryRegionOps mo6_vram_ops = {
    .read = mo6_vram_read,
    .write = mo6_vram_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t mo6_syslo_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[0x6000 + (addr & 0x1fff)];
}

static void mo6_syslo_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    To770State *s = opaque;

    s->ram[0x6000 + (addr & 0x1fff)] = value;
}

static const MemoryRegionOps mo6_syslo_ops = {
    .read = mo6_syslo_read,
    .write = mo6_syslo_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t mo6_syshi_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[0x4000 + (addr & 0x1fff)];
}

static void mo6_syshi_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    To770State *s = opaque;

    s->ram[0x4000 + (addr & 0x1fff)] = value;
}

static const MemoryRegionOps mo6_syshi_ops = {
    .read = mo6_syshi_read,
    .write = mo6_syshi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t mo6_datalo_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[s->mo6_data_vpage * 0x4000 + 0x2000 + (addr & 0x1fff)];
}

static void mo6_datalo_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    s->ram[s->mo6_data_vpage * 0x4000 + 0x2000 + (addr & 0x1fff)] = value;
}

static const MemoryRegionOps mo6_datalo_ops = {
    .read = mo6_datalo_read,
    .write = mo6_datalo_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t mo6_datahi_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->ram[s->mo6_data_vpage * 0x4000 + (addr & 0x1fff)];
}

static void mo6_datahi_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    s->ram[s->mo6_data_vpage * 0x4000 + (addr & 0x1fff)] = value;
}

static const MemoryRegionOps mo6_datahi_ops = {
    .read = mo6_datahi_read,
    .write = mo6_datahi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static void mo6_cart_switch(To770State *s, hwaddr addr);

static uint64_t mo6_cartlo_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;
    uint64_t v = mo6_read(s, s->mo6_cart_lo, addr & 0xfff);

    mo6_cart_switch(s, addr);
    return v;
}

static void mo6_cartlo_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    if (s->mo6_cart_lo && !s->mo6_cart_ro) {
        s->mo6_cart_lo[addr & 0xfff] = value;
    }
}

static const MemoryRegionOps mo6_cartlo_ops = {
    .read = mo6_cartlo_read,
    .write = mo6_cartlo_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $C000-$EFFF is a 12 KB window, so QEMU already passes an offset in
 * 0..$2FFF.  An earlier version masked it with $2FFF, which is not a valid
 * mask (it clears bit 12): every access at $D000-$EFFF then read the page
 * at $C000-$CFFF.  The boot survived because it lives below $D000, but
 * BASIC 128's entry points sit at $DBxx and ran data instead of code. */
static uint64_t mo6_carthi_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return mo6_read(s, s->mo6_cart_hi, addr);
}

static void mo6_carthi_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    if (s->mo6_cart_hi && !s->mo6_cart_ro) {
        s->mo6_cart_hi[addr] = value;
    }
}

static const MemoryRegionOps mo6_carthi_ops = {
    .read = mo6_carthi_read,
    .write = mo6_carthi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* A write in $BFFC-$BFFF selects the cartridge bank when a cartridge is
 * plugged (MAME mo6_cartridge_w), or is ignored. */
static void mo6_cart_switch(To770State *s, hwaddr addr)
{
    if (!s->cart_nbanks) {
        return;
    }
    if ((addr & 0x3ffc) == 0x3ffc) {
        s->cart_bank = addr & 3;
        s->cart_bank %= s->cart_nbanks;
        mo6_banks_update(s);
    }
}

static uint64_t mo6_bios_read_mr(void *opaque, hwaddr addr, unsigned size)
{
    return mo6_bios_read(opaque, addr);
}

static void mo6_bios_write_mr(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    /* internal ROM: writes go nowhere */
}

static const MemoryRegionOps mo6_bios_ops = {
    .read = mo6_bios_read_mr,
    .write = mo6_bios_write_mr,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* I/O window $A7C0-$A7FF                                              */
/* ------------------------------------------------------------------ */

/* PIA0 port A: lightpen button on bit 1, keyboard line 8 select on bit 3,
 * cassette input on bit 7; the other pins float high. */
static uint8_t mo6_porta_in(void *opaque)
{
    To770State *s = opaque;

    /* Bit 7: cassette input (MAME mo6_sys_porta_in). */
    return 0x75 | 0x08 | (s->cass && to770_cassette_bit(s) ? 0x80 : 0);
}

/* Port A output latch, as the gate array and the bank selectors see it.
 * The MO6 ROM writes the bank/point bits through the data register
 * without ever programming DDRA, so MAME reads pia->a_output() here, i.e.
 * the latch alone (mo6_sys_porta_out).  Mixing it with the input pins
 * made bit 5 always read high and froze the ROM bank: the boot then ran
 * the other bank's code after the routine at $F000 switched halves. */
static uint8_t mo6_porta_out(To770State *s)
{
    return s->pia[0].ora;
}

/* PIA0 port B: the ROM writes the keyboard column in bits 4-6 and the
 * line in bits 1-3, then reads bit 7: 0 while that key is down.  When
 * PRA bit 3 is low the ninth line is selected instead (MAME
 * mo6_sys_portb_in). */
static uint8_t mo6_portb_in(void *opaque)
{
    To770State *s = opaque;
    uint8_t portb = s->pia[0].orb;
    int col = (portb >> 4) & 7;
    int lin = (portb >> 1) & 7;

    /* Eight lines only, taken from PRB bits 1-3.  MAME's TO8 rule ("PRA
     * bit 3 low selects the ninth line") must not be applied here: the
     * MO6 ROM keeps that bit low for its whole scan, so every key was
     * looked up in line 8 and the menu never saw a press.  The ROM never
     * selects a ninth line. */
    return (s->mo6_keys[lin] & (1 << col)) ? 0x00 : 0x80;
}

static uint64_t mo6_io_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    switch (addr) {
    case 0x00:
        /* PRA mixes the output latch (bits 0, 2, 4, 5, 6: video page, sound
         * mute, keyboard LED, ROM bank, cassette motor - the ROM never
         * programs DDRA and does read-modify-write on PRA to change the
         * video page while keeping the ROM bank) with the input pins: bit 1
         * lightpen button (high when released), bit 3 keyboard line, bit 7
         * cassette input.  Returning the pins alone made bit 5 always read
         * high and froze the ROM bank (boot died at $FC4B); returning the
         * latch alone hid the cassette bit from the loader ("Searching"
         * for ever). */
        return (mo6_porta_out(s) & 0x75) | 0x0a
             | (s->cass && to770_cassette_bit(s) ? 0x80 : 0);
    case 0x01:
        return mo6_portb_in(s);
    case 0x02:
        return to770_pia_read(&s->pia[0], 1);   /* CRA */
    case 0x03:
        return to770_pia_read(&s->pia[0], 3);   /* CRB */
    case 0x0b:
        return s->mo5_reg_cart;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x18:
        return s->mo5_ext_rom ? cd90640_read(s, addr - 0x10) : 0xff;
    case 0x0c: case 0x0d:
        return to770_pia_read(&s->pia[1], (addr - 0x0c) * 2);
    case 0x0e: case 0x0f:
        return to770_pia_read(&s->pia[1], (addr - 0x0e) * 2 + 1);
    case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        return to8_vreg_read(s, addr - 0x1a);
    case 0x24: case 0x25: case 0x26: case 0x27:
        return to8_ga_read(s, addr - 0x24);
    default:
        return 0xff;
    }
}

static void mo6_io_write(void *opaque, hwaddr addr, uint64_t value,
                         unsigned size)
{
    To770State *s = opaque;
    uint8_t v = value;

    switch (addr) {
    case 0x00:
        /* PIA0 PRA: bit 0 video window plane, bit 2 sound mute, bit 4
         * keyboard LED, bit 5 ROM bank, bit 6 cassette motor. */
        s->pia[0].ora = v;
        mo6_banks_update(s);
        return;
    case 0x01:
        /* PIA0 PRB: keyboard column/line latch, bit 0 buzzer. */
        s->pia[0].orb = v;
        return;
    case 0x02:
        to770_pia_write(&s->pia[0], 1, v);      /* CRA */
        return;
    case 0x03:
        to770_pia_write(&s->pia[0], 3, v);      /* CRB */
        return;
    case 0x0b:
        s->mo5_reg_cart = v;
        mo6_banks_update(s);
        return;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x18:
        if (s->mo5_ext_rom) {
            cd90640_write(s, addr - 0x10, v);
        }
        return;
    case 0x0c: case 0x0d:
        to770_pia_write(&s->pia[1], (addr - 0x0c) * 2, v);
        return;
    case 0x0e: case 0x0f:
        to770_pia_write(&s->pia[1], (addr - 0x0e) * 2 + 1, v);
        return;
    case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        /* Palette data/address at $A7DA/$A7DB, video mode at $A7DC,
         * system register 2 at $A7DD. */
        to8_vreg_write(s, addr - 0x1a, v);
        if (addr == 0x1d) {
            mo6_banks_update(s);
        }
        return;
    case 0x24: case 0x25: case 0x26: case 0x27:
        to8_ga_write(s, addr - 0x24, v);
        return;
    default:
        return;
    }
}

static const MemoryRegionOps mo6_io_ops = {
    .read = mo6_io_read,
    .write = mo6_io_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* Keyboard: 9 lines x 8 columns, scanned by the ROM itself             */
/* ------------------------------------------------------------------ */

#define MO6_KEY(code, line, bit) { code, line, bit }

typedef struct Mo6KeyDef {
    QKeyCode code;
    uint8_t line, bit;
} Mo6KeyDef;

static const Mo6KeyDef mo6_key_defs[] = {
    /* line 0 */
    MO6_KEY(Q_KEY_CODE_N, 0, 0),
    MO6_KEY(Q_KEY_CODE_M, 0, 1),           /* , ? (AZERTY comma at US M) */
    MO6_KEY(Q_KEY_CODE_COMMA, 0, 2),       /* ; . (AZERTY ; at US ,) */
    MO6_KEY(Q_KEY_CODE_GRAVE_ACCENT, 0, 3),/* # @ */
    MO6_KEY(Q_KEY_CODE_SPC, 0, 4),
    MO6_KEY(Q_KEY_CODE_X, 0, 5),
    MO6_KEY(Q_KEY_CODE_W, 0, 6),           /* W (AZERTY W at US Z) */
    MO6_KEY(Q_KEY_CODE_SHIFT, 0, 7),
    MO6_KEY(Q_KEY_CODE_SHIFT_R, 0, 7),
    /* line 1 */
    MO6_KEY(Q_KEY_CODE_BACKSPACE, 1, 0),
    MO6_KEY(Q_KEY_CODE_INSERT, 1, 1),
    MO6_KEY(Q_KEY_CODE_LESS, 1, 2),        /* > < */
    MO6_KEY(Q_KEY_CODE_RIGHT, 1, 3),
    MO6_KEY(Q_KEY_CODE_DOWN, 1, 4),
    MO6_KEY(Q_KEY_CODE_LEFT, 1, 5),
    MO6_KEY(Q_KEY_CODE_UP, 1, 6),
    MO6_KEY(Q_KEY_CODE_CTRL, 1, 7),        /* BASIC */
    /* line 2 */
    MO6_KEY(Q_KEY_CODE_J, 2, 0),
    MO6_KEY(Q_KEY_CODE_K, 2, 1),
    MO6_KEY(Q_KEY_CODE_L, 2, 2),
    MO6_KEY(Q_KEY_CODE_SEMICOLON, 2, 3),   /* M (AZERTY M at US ;) */
    MO6_KEY(Q_KEY_CODE_B, 2, 4),
    MO6_KEY(Q_KEY_CODE_V, 2, 5),
    MO6_KEY(Q_KEY_CODE_C, 2, 6),
    MO6_KEY(Q_KEY_CODE_CAPS_LOCK, 2, 7),
    /* line 3 */
    MO6_KEY(Q_KEY_CODE_H, 3, 0),
    MO6_KEY(Q_KEY_CODE_G, 3, 1),
    MO6_KEY(Q_KEY_CODE_F, 3, 2),
    MO6_KEY(Q_KEY_CODE_D, 3, 3),
    MO6_KEY(Q_KEY_CODE_S, 3, 4),
    MO6_KEY(Q_KEY_CODE_A, 3, 5),           /* Q (AZERTY Q at US A) */
    MO6_KEY(Q_KEY_CODE_HOME, 3, 6),
    MO6_KEY(Q_KEY_CODE_F1, 3, 7),
    /* line 4 */
    MO6_KEY(Q_KEY_CODE_U, 4, 0),
    MO6_KEY(Q_KEY_CODE_I, 4, 1),
    MO6_KEY(Q_KEY_CODE_O, 4, 2),
    MO6_KEY(Q_KEY_CODE_P, 4, 3),
    MO6_KEY(Q_KEY_CODE_DOT, 4, 4),         /* : / (AZERTY : at US .) */
    MO6_KEY(Q_KEY_CODE_BRACKET_RIGHT, 4, 5),/* $ & */
    MO6_KEY(Q_KEY_CODE_RET, 4, 6),
    MO6_KEY(Q_KEY_CODE_F2, 4, 7),
    /* line 5 */
    MO6_KEY(Q_KEY_CODE_Y, 5, 0),
    MO6_KEY(Q_KEY_CODE_T, 5, 1),
    MO6_KEY(Q_KEY_CODE_R, 5, 2),
    MO6_KEY(Q_KEY_CODE_E, 5, 3),
    MO6_KEY(Q_KEY_CODE_Z, 5, 4),           /* Z (AZERTY Z at US W) */
    MO6_KEY(Q_KEY_CODE_Q, 5, 5),           /* A (AZERTY A at US Q) */
    MO6_KEY(Q_KEY_CODE_CTRL_R, 5, 6),
    MO6_KEY(Q_KEY_CODE_F3, 5, 7),
    /* line 6 */
    MO6_KEY(Q_KEY_CODE_7, 6, 0),
    MO6_KEY(Q_KEY_CODE_8, 6, 1),
    MO6_KEY(Q_KEY_CODE_9, 6, 2),
    MO6_KEY(Q_KEY_CODE_0, 6, 3),
    MO6_KEY(Q_KEY_CODE_MINUS, 6, 4),
    MO6_KEY(Q_KEY_CODE_EQUAL, 6, 5),
    MO6_KEY(Q_KEY_CODE_END, 6, 6),         /* Accent */
    MO6_KEY(Q_KEY_CODE_F4, 6, 7),
    /* line 7 */
    MO6_KEY(Q_KEY_CODE_6, 7, 0),
    MO6_KEY(Q_KEY_CODE_5, 7, 1),
    MO6_KEY(Q_KEY_CODE_4, 7, 2),
    MO6_KEY(Q_KEY_CODE_3, 7, 3),
    MO6_KEY(Q_KEY_CODE_2, 7, 4),
    MO6_KEY(Q_KEY_CODE_1, 7, 5),
    MO6_KEY(Q_KEY_CODE_TAB, 7, 6),         /* Stop */
    MO6_KEY(Q_KEY_CODE_F5, 7, 7),
    /* line 8 (selected when PIA0 PRA bit 3 is low) */
    MO6_KEY(Q_KEY_CODE_BRACKET_LEFT, 8, 0),  /* [ { */
    MO6_KEY(Q_KEY_CODE_BACKSLASH, 8, 1),     /* ] } */
    MO6_KEY(Q_KEY_CODE_MINUS, 8, 2),         /* ) ° */
    MO6_KEY(Q_KEY_CODE_SLASH, 8, 3),         /* ^ ¨ */
    MO6_KEY(Q_KEY_CODE_APOSTROPHE, 8, 4),    /* ù % */
};

/* Olivetti Prodest PC 128, the QWERTY MO6 sibling.  Same matrix cells as
 * the MO6, different legends: MAME pro128_keyboard (thomson.cpp) moves the
 * W/Z, A/Q, M and punctuation positions. */
static const Mo6KeyDef pro128_key_defs[] = {
    /* line 0 */
    MO6_KEY(Q_KEY_CODE_N, 0, 0),
    MO6_KEY(Q_KEY_CODE_M, 0, 1),
    MO6_KEY(Q_KEY_CODE_COMMA, 0, 2),
    MO6_KEY(Q_KEY_CODE_BRACKET_LEFT, 0, 3), /* [ { */
    MO6_KEY(Q_KEY_CODE_SPC, 0, 4),
    MO6_KEY(Q_KEY_CODE_X, 0, 5),
    MO6_KEY(Q_KEY_CODE_Z, 0, 6),
    MO6_KEY(Q_KEY_CODE_SHIFT, 0, 7),
    MO6_KEY(Q_KEY_CODE_SHIFT_R, 0, 7),
    /* line 1 */
    MO6_KEY(Q_KEY_CODE_BACKSPACE, 1, 0),
    MO6_KEY(Q_KEY_CODE_INSERT, 1, 1),
    MO6_KEY(Q_KEY_CODE_MINUS, 1, 2),        /* - _ */
    MO6_KEY(Q_KEY_CODE_RIGHT, 1, 3),
    MO6_KEY(Q_KEY_CODE_DOWN, 1, 4),
    MO6_KEY(Q_KEY_CODE_LEFT, 1, 5),
    MO6_KEY(Q_KEY_CODE_UP, 1, 6),
    MO6_KEY(Q_KEY_CODE_CTRL, 1, 7),         /* BASIC */
    /* line 2 */
    MO6_KEY(Q_KEY_CODE_J, 2, 0),
    MO6_KEY(Q_KEY_CODE_K, 2, 1),
    MO6_KEY(Q_KEY_CODE_L, 2, 2),
    MO6_KEY(Q_KEY_CODE_GRAVE_ACCENT, 2, 3), /* N-tilde key on the PC 128 */
    MO6_KEY(Q_KEY_CODE_B, 2, 4),
    MO6_KEY(Q_KEY_CODE_V, 2, 5),
    MO6_KEY(Q_KEY_CODE_C, 2, 6),
    MO6_KEY(Q_KEY_CODE_CAPS_LOCK, 2, 7),
    /* line 3 */
    MO6_KEY(Q_KEY_CODE_H, 3, 0),
    MO6_KEY(Q_KEY_CODE_G, 3, 1),
    MO6_KEY(Q_KEY_CODE_F, 3, 2),
    MO6_KEY(Q_KEY_CODE_D, 3, 3),
    MO6_KEY(Q_KEY_CODE_S, 3, 4),
    MO6_KEY(Q_KEY_CODE_A, 3, 5),
    MO6_KEY(Q_KEY_CODE_HOME, 3, 6),
    MO6_KEY(Q_KEY_CODE_F1, 3, 7),
    /* line 4 */
    MO6_KEY(Q_KEY_CODE_U, 4, 0),
    MO6_KEY(Q_KEY_CODE_I, 4, 1),
    MO6_KEY(Q_KEY_CODE_O, 4, 2),
    MO6_KEY(Q_KEY_CODE_P, 4, 3),
    MO6_KEY(Q_KEY_CODE_DOT, 4, 4),          /* . : */
    MO6_KEY(Q_KEY_CODE_EQUAL, 4, 5),        /* + * */
    MO6_KEY(Q_KEY_CODE_RET, 4, 6),
    MO6_KEY(Q_KEY_CODE_F2, 4, 7),
    /* line 5 */
    MO6_KEY(Q_KEY_CODE_Y, 5, 0),
    MO6_KEY(Q_KEY_CODE_T, 5, 1),
    MO6_KEY(Q_KEY_CODE_R, 5, 2),
    MO6_KEY(Q_KEY_CODE_E, 5, 3),
    MO6_KEY(Q_KEY_CODE_W, 5, 4),
    MO6_KEY(Q_KEY_CODE_Q, 5, 5),
    MO6_KEY(Q_KEY_CODE_CTRL_R, 5, 6),
    MO6_KEY(Q_KEY_CODE_F3, 5, 7),
    /* line 6 */
    MO6_KEY(Q_KEY_CODE_7, 6, 0),
    MO6_KEY(Q_KEY_CODE_8, 6, 1),
    MO6_KEY(Q_KEY_CODE_9, 6, 2),
    MO6_KEY(Q_KEY_CODE_0, 6, 3),
    MO6_KEY(Q_KEY_CODE_APOSTROPHE, 6, 4),   /* ' */
    MO6_KEY(Q_KEY_CODE_BRACKET_RIGHT, 6, 5),/* ] } */
    MO6_KEY(Q_KEY_CODE_END, 6, 6),
    MO6_KEY(Q_KEY_CODE_F4, 6, 7),
    /* line 7 */
    MO6_KEY(Q_KEY_CODE_6, 7, 0),
    MO6_KEY(Q_KEY_CODE_5, 7, 1),
    MO6_KEY(Q_KEY_CODE_4, 7, 2),
    MO6_KEY(Q_KEY_CODE_3, 7, 3),
    MO6_KEY(Q_KEY_CODE_2, 7, 4),
    MO6_KEY(Q_KEY_CODE_1, 7, 5),
    MO6_KEY(Q_KEY_CODE_TAB, 7, 6),          /* Stop */
    MO6_KEY(Q_KEY_CODE_F5, 7, 7),
    /* line 8 */
    MO6_KEY(Q_KEY_CODE_LESS, 8, 0),         /* > < */
    MO6_KEY(Q_KEY_CODE_EQUAL, 8, 1),        /* # ^ */
    MO6_KEY(Q_KEY_CODE_BACKSLASH, 8, 2),    /* c-cedilla ? */
    MO6_KEY(Q_KEY_CODE_SLASH, 8, 3),        /* inverted-? @ */
    MO6_KEY(Q_KEY_CODE_BRACKET_LEFT, 8, 4), /* inverted-! diaeresis */
};

void mo6_key_set(To770State *s, QKeyCode code, bool down)
{
    const Mo6KeyDef *defs = s->is_pro128 ? pro128_key_defs : mo6_key_defs;
    size_t n = s->is_pro128 ? ARRAY_SIZE(pro128_key_defs)
                            : ARRAY_SIZE(mo6_key_defs);
    size_t i;

    for (i = 0; i < n; i++) {
        if (defs[i].code == code) {
            uint8_t mask = 1 << defs[i].bit;

            if (down) {
                s->mo6_keys[defs[i].line] |= mask;
            } else {
                s->mo6_keys[defs[i].line] &= ~mask;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Machine                                                             */
/* ------------------------------------------------------------------ */

static void mo6_load_rom(To770State *s, MachineState *machine)
{
    const char *basic = getenv("TO770_BASIC");
    const char *path = NULL;
    gchar *data = NULL;
    gsize size = 0;

    s->soft_rom = g_malloc0(0x10000);
    s->soft_rom_size = 0x10000;
    if (basic && basic[0]) {
        path = basic;
    } else if (machine->firmware) {
        path = machine->firmware;
    }
    if (!path) {
        error_report("mo6: no ROM (-bios FILE or TO770_BASIC=FILE)");
        exit(1);
    }
    if (!g_file_get_contents(path, &data, &size, NULL)) {
        error_report("mo6: cannot open ROM '%s'", path);
        exit(1);
    }
    memcpy(s->soft_rom, data, MIN(size, (gsize)0x10000));
    g_free(data);
}

/* Reset state: the 6821 drives port A high (MAME's pia6821 calls the
 * output handler with 0xff at reset), so PRA bit 5 is 1 and the boot ROM
 * is the second 8 KB bank.  The reset vector then reads $FFFE from
 * ROM[$7FFE] = $F19F instead of the $F197 service stub in bank 0. */
static void mo6_machine_reset(void *opaque)
{
    To770State *s = opaque;

    s->pia[0].ora = 0xff;
    s->pia[0].orb = 0x00;
    s->pia[0].ddra = 0x00;
    s->pia[0].cra = 0x00;
    s->pia[0].crb = 0x00;
    s->pia[0].cb1_level = 0;
    s->mo6_data_vpage = 0;
    s->mo5_reg_cart = 0;
    s->reg_sys1 = s->reg_sys2 = s->reg_ram = s->reg_cart = 0;
    mo6_banks_update(s);
}

static void mo6_common_init(MachineState *machine, bool is_pro128)
{
    To770State *s = (To770State *)machine;
    MemoryRegion *sys = get_system_memory();

    s->is_mo6 = 1;
    s->is_pro128 = is_pro128;
    s->is_to8 = 1;              /* TO8 video engine + gate array */
    s->video_is_mo = 1;         /* mode 0 renders as MO5 */
    s->is_mo5 = 0;
    s->to9_kbd = 0;
    s->ram_size = 128 * 1024;
    s->ram = g_malloc0(s->ram_size);
    s->reg_sys1 = s->reg_sys2 = s->reg_ram = s->reg_cart = 0;
    s->video_mode = 0;
    s->border_col = 0;
    s->pal_idx = 0;
    s->mo6_data_vpage = 0;
    s->mo6_bios_bank = 0;
    s->mo5_reg_cart = 0;
    s->mo6_cart_lo = s->mo6_cart_hi = NULL;
    s->mo6_cart_ro = 1;
    s->cart_bank = 0;
    s->cart_nbanks = 0;
    memset(s->cart_rom, 0xff, sizeof(s->cart_rom));
    memset(s->mo6_keys, 0, sizeof(s->mo6_keys));
    s->pia[0].ora = 0xff;
    s->pia[0].orb = 0x00;
    memset(s->palette, 0, sizeof(s->palette));
    memset(s->pal_data, 0, sizeof(s->pal_data));

    mo6_load_rom(s, machine);
    to770_test_hooks_init(s);

    if (machine->kernel_filename) {
        gchar *data = NULL;
        gsize size = 0;

        if (!g_file_get_contents(machine->kernel_filename, &data, &size,
                                 NULL)) {
            error_report("mo6: cannot open cartridge '%s'",
                         machine->kernel_filename);
            exit(1);
        }
        memcpy(s->cart_rom, data, MIN(size, (gsize)sizeof(s->cart_rom)));
        s->cart_nbanks = (size + 0x3fff) / 0x4000;
        g_free(data);
    }

    memory_region_init_io(&s->vram_mr, NULL, &mo6_vram_ops, s, "mo6.vram",
                          0x2000);
    memory_region_add_subregion(sys, 0x0000, &s->vram_mr);
    memory_region_init_io(&s->base_ram_mr, NULL, &mo6_syslo_ops, s,
                          "mo6.syslo", 0x2000);
    memory_region_add_subregion(sys, 0x2000, &s->base_ram_mr);
    memory_region_init_io(&s->bank_ram_mr, NULL, &mo6_syshi_ops, s,
                          "mo6.syshi", 0x2000);
    memory_region_add_subregion(sys, 0x4000, &s->bank_ram_mr);
    memory_region_init_io(&s->data_lo_mr, NULL, &mo6_datalo_ops, s,
                          "mo6.datalo", 0x2000);
    memory_region_add_subregion(sys, 0x6000, &s->data_lo_mr);
    memory_region_init_io(&s->data_hi_mr, NULL, &mo6_datahi_ops, s,
                          "mo6.datahi", 0x2000);
    memory_region_add_subregion(sys, 0x8000, &s->data_hi_mr);
    memory_region_init_io(&s->io_mr, NULL, &mo6_io_ops, s, "mo6.io", 0x40);
    memory_region_add_subregion(sys, 0xa7c0, &s->io_mr);
    {
        const char *ext = getenv("TO770_EXT");
        gchar *data = NULL;
        gsize size = 0;

        if (ext && ext[0]) {
            if (!g_file_get_contents(ext, &data, &size, NULL)) {
                error_report("mo6: cannot open extension ROM '%s'", ext);
                exit(1);
            }
            s->mo5_ext_rom = g_malloc0(0x800);
            memcpy(s->mo5_ext_rom, data, MIN(size, (gsize)0x800));
            g_free(data);
        }
    }
    memory_region_init_io(&s->ext_rom_mr, NULL, &mo6_ext_rom_ops, s,
                          "mo6.ext", 0x7c0);
    memory_region_add_subregion(sys, 0xa000, &s->ext_rom_mr);
    memory_region_init_io(&s->cart, NULL, &mo6_cartlo_ops, s, "mo6.cartlo",
                          0x1000);
    memory_region_add_subregion(sys, 0xb000, &s->cart);
    memory_region_init_io(&s->cart_hi_mr, NULL, &mo6_carthi_ops, s,
                          "mo6.carthi", 0x3000);
    memory_region_add_subregion(sys, 0xc000, &s->cart_hi_mr);
    memory_region_init_io(&s->bios_mr, NULL, &mo6_bios_ops, s, "mo6.bios",
                          0x2000);
    memory_region_add_subregion(sys, 0xf000, &s->bios_mr);

    s->pia[0].ddra = s->pia[0].ddrb = 0x00;
    s->pia[1].ddra = s->pia[1].ddrb = 0x00;
    s->pia[0].porta_in = mo6_porta_in;
    s->pia[0].portb_in = mo6_portb_in;
    s->pia[0].opaque = s;
    s->pia[1].porta_in = to770_pia1_porta_in;
    s->pia[1].portb_in = to770_pia1_portb_in;
    s->pia[1].opaque = s;

    to770_keys_init(s);
    to770_cassette_init(s);
    sdmoto_init(s);
    cd90640_init(s);
    to770_register_powerdown();
    qemu_register_reset(mo6_machine_reset, s);
    mo6_banks_update(s);

    {
        CPUState *cs = cpu_create(machine->cpu_type);
        CPU6809State *env = cpu_env(cs);
        const char *v;

        s->cpu = cs;
        s->cpu_irq = qdev_get_gpio_in(DEVICE(cs), 0);
        if ((v = getenv("TO770_ENTRY"))) {
            env->pc = strtoul(v, NULL, 0) & 0xffff;
        }
        if ((v = getenv("TO770_DP"))) {
            env->dp = strtoul(v, NULL, 0) & 0xff;
        }
    }

    s->video = to770_video_create(s);
    thomson_vmstate_register(s);
}

static void mo6_machine_init(MachineState *machine)
{
    mo6_common_init(machine, false);
}

static void pro128_machine_init(MachineState *machine)
{
    mo6_common_init(machine, true);
}

static void mo6_class_init(MachineClass *mc)
{
    mc->desc = "Thomson MO6";
    mc->init = mo6_machine_init;
    mc->default_cpu_type = TYPE_M6809_CPU;
    mc->default_ram_size = 0;
    mc->max_cpus = 1;
    mc->no_serial = 1;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
}

static void pro128_class_init(MachineClass *mc)
{
    mo6_class_init(mc);
    mc->desc = "Olivetti Prodest PC 128 (Italian MO6)";
    mc->init = pro128_machine_init;
}

static void pc128_class_init(MachineClass *mc)
{
    pro128_class_init(mc);
}

DEFINE_MACHINE_EXTENDED("mo6", MACHINE, To770State, mo6_class_init, false, NULL)
DEFINE_MACHINE_EXTENDED("pro128", MACHINE, To770State, pro128_class_init, false, NULL)
DEFINE_MACHINE_EXTENDED("pc128", MACHINE, To770State, pc128_class_init, false, NULL)
