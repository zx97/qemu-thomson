/*
 * Thomson MO5 machine.
 *
 * Memory map (Daniel Coulom's DCMO5, MgetMO5/MputMO5, and MAME's mo5_map):
 *
 *   $0000-$1FFF  8 KB window on the 16 KB video RAM, PIA0 PRA bit 0 selects
 *                which half (shape or colour plane)
 *   $2000-$9FFF  32 KB user RAM
 *   $A000-$A7BF  CD90-640 extension ROM (open bus when absent)
 *   $A7C0-$A7FF  I/O: PIA0, extension latch, PIA1, gate-array sync bits
 *   $B000-$EFFF  16 KB cartridge window, or the first 12 KB of the system
 *                ROM when no cartridge is plugged
 *   $F000-$FFFF  last 4 KB of the system ROM
 *
 * So the 16 KB BASIC/monitor ROM lives at $C000-$FFFF.  There is no MC6846:
 * the 50 Hz video tick on PIA0 CB1 is the only interrupt source, and it
 * drives the ROM's keyboard scan (without it the machine prints its banner
 * and ignores every key).
 *
 * Sound: PIA1 PRB (bit 0 of PIA0 PRB also gates it) drives a 6-bit DAC.  The
 * DAC is not wired to an audio voice on this machine yet.
 *
 * References: MAME's mo5_state (mo5_map, mo5(), mo5_palette) and DCMO5 v11
 * (MgetMO5/MputMO5, mo5key[] keyboard table).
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

#define TYPE_MO5_MACHINE MACHINE_TYPE_NAME("mo5")

#define MO5_KEY_COUNT 58

/* Fixed 16-colour palette, 12-bit RGB (R low nibble, G middle, B high),
 * from DCMO5's Initpalette(): black red green yellow blue magenta cyan
 * white, then grey pink green yellow blue magenta cyan orange. */
static const uint16_t mo5_palette[16] = {
    0x0000, 0x000f, 0x00f0, 0x00ff, 0x0f00, 0x0f0f, 0x0ff0, 0x0fff,
    0x0777, 0x033a, 0x0a33, 0x0aa3, 0x0a03, 0x0a3a, 0x0ee7, 0x000b,
};

/* ------------------------------------------------------------------ */
/* Video RAM: 16 KB in two 8 KB planes, addressed through a window      */
/* ------------------------------------------------------------------ */

static uint64_t mo5_vram_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->vram[(s->mo5_vram_page ? 0x2000 : 0) + (addr & 0x1fff)];
}

static void mo5_vram_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    To770State *s = opaque;

    s->vram[(s->mo5_vram_page ? 0x2000 : 0) + (addr & 0x1fff)] = value;
}

static const MemoryRegionOps mo5_vram_ops = {
    .read = mo5_vram_read,
    .write = mo5_vram_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $2000-$9FFF: 32 KB of user RAM. */
static uint64_t mo5_ram_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->bank_ram[addr & 0x7fff];
}

static void mo5_ram_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size)
{
    To770State *s = opaque;

    s->bank_ram[addr & 0x7fff] = value;
}

static const MemoryRegionOps mo5_ram_ops = {
    .read = mo5_ram_read,
    .write = mo5_ram_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $B000-$FFFF: cartridge window, or system ROM when no cartridge is
 * plugged.  A write to $BFFC-$BFFF selects the 16 KB cartridge bank
 * (DCMO5 Switchmemo5bank, MAME mo5_cartridge_w). */
static uint64_t mo5_rom_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    if (s->cart_nbanks) {
        if (addr >= 0xffc && addr <= 0xfff) {
            s->cart_bank = addr & 3;
            s->cart_bank %= s->cart_nbanks;
        }
        return s->cart_rom[s->cart_bank * 0x4000 + (addr & 0x3fff)];
    }
    if (addr < 0x1000) {
        return 0xff;            /* open bus, no cartridge */
    }
    return s->soft_rom[(addr - 0x1000) & 0x3fff];
}

static void mo5_rom_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size)
{
    To770State *s = opaque;

    if (s->cart_nbanks && addr >= 0xffc && addr <= 0xfff) {
        s->cart_bank = addr & 3;
        s->cart_bank %= s->cart_nbanks;
    }
}

static const MemoryRegionOps mo5_rom_ops = {
    .read = mo5_rom_read,
    .write = mo5_rom_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* $A000-$A7BF: CD90-640 extension ROM, mirrored every 2 KB. */
static uint64_t mo5_ext_rom_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    if (!s->mo5_ext_rom) {
        return 0xff;
    }
    return s->mo5_ext_rom[addr & 0x7ff];
}

static void mo5_ext_rom_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    /* ROM: writes go nowhere. */
}

static const MemoryRegionOps mo5_ext_rom_ops = {
    .read = mo5_ext_rom_read,
    .write = mo5_ext_rom_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* I/O window $A7C0-$A7FF                                              */
/* ------------------------------------------------------------------ */

/* PIA0 port A: the border colour / video page latch is an output, so a
 * read returns what was written, plus bit 7 strapped high and the light
 * pen button on bit 5 (DCMO5: "port[0] | 0x80 | (penbutton << 5)"). */
static uint8_t mo5_porta_read(To770State *s)
{
    /* MAME mo5_sys_porta_in: bits 0-4 and 6 are pulled high, bit 5 is the
     * light pen button (high when released) and bit 7 the cassette input
     * (high when the tape idles). */
    int cass = s->cass ? to770_cassette_bit(s) : 1;

    return (s->pia[0].ora & 0x5f) | 0x20 | (cass ? 0x80 : 0);
}

/* PIA0 port B: the CPU writes the key number on PB1-PB7 and reads PB7
 * back, low while that key is down (DCMO5:
 * "port[1] | touche[(port[1] & 0xfe) >> 1]"). */
static uint8_t mo5_portb_read(To770State *s)
{
    int key = (s->mo5_keynum & 0x7e) >> 1;

    if (key < MO5_KEY_COUNT && s->mo5_keys[key]) {
        return s->mo5_keynum & 0x7f;
    }
    return (s->mo5_keynum & 0x7f) | 0x80;
}

/* $A7E6/$A7E7: line and frame sync pulses.  MAME's mo5 gate-array read
 * exposes them on bits 5 and 7; DCMO5 returns Iniln()<<1 and Initn(). */
static uint8_t mo5_sync_read(To770State *s, int frame)
{
    uint32_t gpl = to8_video_gpl(s);
    int inil = ((gpl & 63) <= 40) ? 1 : 0;
    int init = (gpl < 64 * 200 - 24) ? 1 : 0;

    return frame ? init : (inil << 1);
}

static uint64_t mo5_io_read(void *opaque, hwaddr addr, unsigned size)
{
    THOMSON_ENV_FLAG(dbg_trace, "MO5_IO_TRACE");
    THOMSON_ENV_FLAG(dbg_io, "MO5_IO_DEBUG");
    To770State *s = opaque;

    if (dbg_trace) {
        fprintf(stderr, "io r %02x pc=%04x cyc=%lld\n", (unsigned)addr,
                cpu6809_cur_pc & 0xffff,
                s->cpu ? (long long)cpu_env(s->cpu)->cycles : -1);
    }

    switch (addr) {
    case 0x00:
        if (dbg_io) {
            fprintf(stderr, "PA read -> %02x\n", mo5_porta_read(s));
        }
        return mo5_porta_read(s);
    case 0x01: {
        uint8_t v = mo5_portb_read(s);

        if (dbg_io) {
            fprintf(stderr, "PB read -> %02x (num %02x)\n", v,
                    s->mo5_keynum);
        }
        return v;
    }
    case 0x02:
        return to770_pia_read(&s->pia[0], 1);   /* CRA */
    case 0x03:
        return to770_pia_read(&s->pia[0], 3);   /* CRB */
    case 0x0b:
        return s->mo5_ext;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x18:
        return s->mo5_ext_rom ? cd90640_read(s, addr - 0x10) : 0xff;
    case 0x0c: case 0x0d:
        return to770_pia_read(&s->pia[1], (addr - 0x0c) * 2);
    case 0x0e: case 0x0f:
        return to770_pia_read(&s->pia[1], (addr - 0x0e) * 2 + 1);
    case 0x26:
        return mo5_sync_read(s, 0);
    case 0x27:
        return mo5_sync_read(s, 1);
    default:
        return 0xff;
    }
}

static void mo5_io_write(void *opaque, hwaddr addr, uint64_t value,
                         unsigned size)
{
    THOMSON_ENV_FLAG(dbg_io, "MO5_IO_DEBUG");
    To770State *s = opaque;
    uint8_t v = value;

    switch (addr) {
    case 0x00:
        if (dbg_io) {
            fprintf(stderr, "PA write %02x\n", v);
        }
        /* PIA0 PRA: bit 0 = video page, bits 1-4 = border colour. */
        s->pia[0].ora = v & 0x5f;
        s->mo5_vram_page = v & 1;
        s->mo5_border = (v >> 1) & 15;
        s->border_col = s->mo5_border;
        return;
    case 0x01:
        if (dbg_io) {
            fprintf(stderr, "PB write %02x\n", v);
        }
        /* PIA0 PRB: key number on bits 1-7, sound on bit 0. */
        s->mo5_keynum = v & 0x7f;
        s->pia[0].orb = s->mo5_keynum;
        return;
    case 0x02:
        to770_pia_write(&s->pia[0], 1, v);      /* CRA */
        return;
    case 0x03:
        to770_pia_write(&s->pia[0], 3, v);      /* CRB */
        return;
    case 0x0b:
        s->mo5_ext = v;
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
    default:
        return;
    }
}

static const MemoryRegionOps mo5_io_ops = {
    .read = mo5_io_read,
    .write = mo5_io_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* Keyboard: 58 keys, numbered in DCMO5's mo5key[] order                */
/*                                                                      */
/* QEMU key codes are positional (US layout): on an AZERTY keyboard the */
/* key labelled A sits where a US keyboard has Q, the one labelled M    */
/* sits at the US semicolon, and the digits need Shift.  The table below */
/* follows DC MO5's Linux key map: every entry names the AZERTY legend   */
/* of the MO5 key, and the QEMU code is the PC key at that position.     */
/* ------------------------------------------------------------------ */

static const struct {
    QKeyCode code;
    uint8_t key;
} mo5_key_defs[] = {
    { Q_KEY_CODE_N, 0 },               /* N */
    { Q_KEY_CODE_ESC, 1 },             /* EFF */
    { Q_KEY_CODE_J, 2 },               /* J */
    { Q_KEY_CODE_H, 3 },               /* H */
    { Q_KEY_CODE_U, 4 },               /* U */
    { Q_KEY_CODE_Y, 5 },               /* Y */
    { Q_KEY_CODE_7, 6 },               /* 7 ' */
    { Q_KEY_CODE_6, 7 },               /* 6 & */
    { Q_KEY_CODE_M, 8 },               /* , < (AZERTY comma at US M) */
    { Q_KEY_CODE_INSERT, 9 },          /* INS */
    { Q_KEY_CODE_K, 10 },              /* K */
    { Q_KEY_CODE_G, 11 },              /* G */
    { Q_KEY_CODE_I, 12 },              /* I */
    { Q_KEY_CODE_T, 13 },              /* T */
    { Q_KEY_CODE_8, 14 },              /* 8 ( */
    { Q_KEY_CODE_5, 15 },              /* 5 % */
    { Q_KEY_CODE_DOT, 16 },            /* . > */
    { Q_KEY_CODE_HOME, 17 },           /* DEBUT */
    { Q_KEY_CODE_L, 18 },              /* L */
    { Q_KEY_CODE_F, 19 },              /* F */
    { Q_KEY_CODE_O, 20 },              /* O */
    { Q_KEY_CODE_R, 21 },              /* R */
    { Q_KEY_CODE_9, 22 },              /* 9 ) */
    { Q_KEY_CODE_4, 23 },              /* 4 $ */
    { Q_KEY_CODE_BRACKET_LEFT, 24 },   /* @ ^ (AZERTY circonflexe) */
    { Q_KEY_CODE_RIGHT, 25 },          /* droite */
    { Q_KEY_CODE_SEMICOLON, 26 },      /* M (AZERTY M at US semicolon) */
    { Q_KEY_CODE_D, 27 },              /* D */
    { Q_KEY_CODE_P, 28 },              /* P */
    { Q_KEY_CODE_E, 29 },              /* E */
    { Q_KEY_CODE_0, 30 },              /* 0 ` */
    { Q_KEY_CODE_3, 31 },              /* 3 # */
    { Q_KEY_CODE_SPC, 32 },            /* ESPACE */
    { Q_KEY_CODE_DOWN, 33 },           /* bas */
    { Q_KEY_CODE_B, 34 },              /* B */
    { Q_KEY_CODE_S, 35 },              /* S */
    { Q_KEY_CODE_SLASH, 36 },          /* / ? */
    { Q_KEY_CODE_W, 37 },              /* Z (AZERTY Z at US W) */
    { Q_KEY_CODE_MINUS, 38 },          /* - = */
    { Q_KEY_CODE_2, 39 },              /* 2 " */
    { Q_KEY_CODE_X, 40 },              /* X */
    { Q_KEY_CODE_LEFT, 41 },           /* gauche */
    { Q_KEY_CODE_V, 42 },              /* V */
    { Q_KEY_CODE_A, 43 },              /* Q (AZERTY Q at US A) */
    { Q_KEY_CODE_APOSTROPHE, 44 },     /* * : (AZERTY star key) */
    { Q_KEY_CODE_Q, 45 },              /* A (AZERTY A at US Q) */
    { Q_KEY_CODE_EQUAL, 46 },          /* + ; */
    { Q_KEY_CODE_1, 47 },              /* 1 ! */
    { Q_KEY_CODE_Z, 48 },              /* W (AZERTY W at US Z) */
    { Q_KEY_CODE_UP, 49 },             /* haut */
    { Q_KEY_CODE_C, 50 },              /* C */
    { Q_KEY_CODE_BACKSPACE, 51 },      /* RAZ */
    { Q_KEY_CODE_RET, 52 },            /* ENT */
    { Q_KEY_CODE_TAB, 53 },            /* CNT */
    { Q_KEY_CODE_GRAVE_ACCENT, 54 },   /* ACC */
    { Q_KEY_CODE_KP_ENTER, 52 },       /* ENT (keypad) */
    { Q_KEY_CODE_PAUSE, 55 },          /* STP */
    { Q_KEY_CODE_SHIFT, 56 },          /* SHIFT */
    { Q_KEY_CODE_SHIFT_R, 56 },        /* SHIFT (right side) */
    { Q_KEY_CODE_CTRL, 57 },           /* BASIC */
    { Q_KEY_CODE_CTRL_R, 57 },         /* BASIC (right Ctrl) */
};

void mo5_key_set(To770State *s, QKeyCode code, bool down)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(mo5_key_defs); i++) {
        if (mo5_key_defs[i].code == code) {
            s->mo5_keys[mo5_key_defs[i].key] = down ? 1 : 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Machine                                                             */
/* ------------------------------------------------------------------ */

static void mo5_load_files(To770State *s, MachineState *machine)
{
    const char *basic = getenv("TO770_BASIC");
    const char *ext = getenv("TO770_EXT");
    gchar *data = NULL;
    gsize size = 0;
    const char *path = NULL;

    s->soft_rom = g_malloc0(0x4000);
    s->soft_rom_size = 0x4000;
    if (basic && basic[0]) {
        path = basic;
    } else if (machine->firmware) {
        path = machine->firmware;
    }
    if (path) {
        if (!g_file_get_contents(path, &data, &size, NULL)) {
            error_report("mo5: cannot open ROM '%s'", path);
            exit(1);
        }
        memcpy(s->soft_rom, data, MIN(size, (gsize)0x4000));
        g_free(data);
    } else {
        error_report("mo5: no ROM (-bios FILE or TO770_BASIC=FILE)");
        exit(1);
    }

    if (ext && ext[0]) {
        if (!g_file_get_contents(ext, &data, &size, NULL)) {
            error_report("mo5: cannot open extension ROM '%s'", ext);
            exit(1);
        }
        s->mo5_ext_rom = g_malloc0(0x800);
        memcpy(s->mo5_ext_rom, data, MIN(size, (gsize)0x800));
        g_free(data);
    }
}

static void mo5_machine_init(MachineState *machine)
{
    To770State *s = (To770State *)machine;
    MemoryRegion *sys = get_system_memory();

    s->is_mo5 = 1;
    s->is_to8 = 0;
    s->to9_kbd = 0;
    memset(s->vram, 0, sizeof(s->vram));
    memset(s->bank_ram, 0, sizeof(s->bank_ram));
    memset(s->cart_rom, 0xff, sizeof(s->cart_rom));
    s->cart_nbanks = 0;
    s->cart_bank = 0;
    s->mo5_vram_page = 0;
    s->mo5_border = 0;
    s->mo5_ext = 0;
    s->mo5_keynum = 0;
    memset(s->mo5_keys, 0, sizeof(s->mo5_keys));
    memcpy(s->palette, mo5_palette, sizeof(s->palette));

    mo5_load_files(s, machine);

    memory_region_init_io(&s->vram_mr, NULL, &mo5_vram_ops, s, "mo5.vram",
                          0x2000);
    memory_region_add_subregion(sys, 0x0000, &s->vram_mr);
    memory_region_init_io(&s->base_ram_mr, NULL, &mo5_ram_ops, s, "mo5.ram",
                          0x8000);
    memory_region_add_subregion(sys, 0x2000, &s->base_ram_mr);
    memory_region_init_io(&s->io_mr, NULL, &mo5_ext_rom_ops, s, "mo5.ext",
                          0x7c0);
    memory_region_add_subregion(sys, 0xa000, &s->io_mr);
    memory_region_init_io(&s->timer_rom_mr, NULL, &mo5_io_ops, s, "mo5.io",
                          0x40);
    memory_region_add_subregion(sys, 0xa7c0, &s->timer_rom_mr);
    memory_region_init_io(&s->cart, NULL, &mo5_rom_ops, s, "mo5.rom",
                          0x5000);
    memory_region_add_subregion(sys, 0xb000, &s->cart);

    s->pia[0].ddra = s->pia[0].ddrb = 0x00;
    s->pia[1].ddra = s->pia[1].ddrb = 0x00;
    s->pia[0].opaque = s;
    s->pia[1].porta_in = to770_pia1_porta_in;
    s->pia[1].portb_in = to770_pia1_portb_in;
    s->pia[1].opaque = s;

    {
        CPUState *cs = cpu_create(machine->cpu_type);

        s->cpu = cs;
        s->cpu_irq = qdev_get_gpio_in(DEVICE(cs), 0);
    }

    to770_test_hooks_init(s);
    to770_keys_init(s);
    to770_cassette_init(s);
    sdmoto_init(s);
    cd90640_init(s);
    /* The MO5 monitor reads a tape byte with the routine at $F168, which
     * leaves the byte in $0045. */
    if (getenv("TO770_CASS_FAST")) {
        to770_cassette_set_fast(s, 0xf168, 0x0045);
    }
    to770_register_powerdown();
    s->video = to770_video_create(s);
    thomson_vmstate_register(s);
}

static void mo5_class_init(MachineClass *mc)
{
    mc->desc = "Thomson MO5";
    mc->init = mo5_machine_init;
    mc->default_cpu_type = TYPE_M6809_CPU;
    mc->default_ram_size = 0;
    mc->max_cpus = 1;
    mc->no_serial = 1;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
}

DEFINE_MACHINE_EXTENDED("mo5", MACHINE, To770State, mo5_class_init, false, NULL)
