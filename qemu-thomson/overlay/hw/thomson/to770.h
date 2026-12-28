/*
 * Thomson TO7/70 machine, shared definitions.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#ifndef HW_THOMSON_TO770_H
#define HW_THOMSON_TO770_H

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/audio.h"
#include "qemu/thread.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "system/memory.h"
#include "ui/input.h"

typedef struct BlockBackend BlockBackend;

/* Display raster: the TO8 always scans 640 dots per line (the 320-dot
 * modes show each dot twice), so the frame buffer is 640 wide. */
#define TO770_SCREEN_W 640
#define TO770_SCREEN_H 200

#define TO770_MAX_KEY_EVENTS 256

/* Cache an optional debug/trace environment flag.  getenv() scans the
 * environment and these checks sit in hot paths (MMIO handlers, VRAM/RAM
 * writes, keyboard polls); the environment is fixed before QEMU starts
 * (tests spawn one process per configuration).  Use at the top of a
 * function: THOMSON_ENV_FLAG(dbg_x, "TO770_X_DEBUG"); then if (dbg_x) ... */
#define THOMSON_ENV_FLAG(var, name) \
    static int var##_cache = -1; \
    if (var##_cache < 0) { \
        var##_cache = getenv(name) != NULL; \
    } \
    const int var = var##_cache

typedef struct Pia6821 {
    uint8_t ora, ddra, cra;
    uint8_t orb, ddrb, crb;
    uint8_t cb1_level;
    uint8_t ca2_level;
    void (*ca2_out)(void *opaque, int level);
    void (*porta_out)(void *opaque);
    uint8_t (*porta_in)(void *opaque);
    uint8_t (*portb_in)(void *opaque);
    void *opaque;
} Pia6821;

/* Cassette tape: a .k7 image played as a self-clocked waveform, one symbol
 * per bit period (0 = boundary edge, 1 = boundary and mid-bit edges,
 * silence = no edge).  See cassette.c. */
typedef struct To770Cassette {
    uint8_t *data;             /* the image, for the fast-load path */
    gsize size;
    GByteArray *bits;          /* symbol stream: frames, leader and gaps */
    uint8_t *level;            /* level before each symbol, prefix parity */
    int64_t bit_ns;            /* one bit period, guest cycles */
    int64_t pos_ns;            /* position: cycles, or bits when per_read */
    int64_t start_cycle;       /* guest cycle when the tape started rolling */
    int64_t last_ns;           /* guest cycle of the last read */
    int motor;                 /* 1 while the tape runs */
    int started;               /* the loader is polling for real */
    int dense;                 /* consecutive close polls */
    int motor_line;            /* machine drives PIA0 CA2 as the motor */
    int nrz;                   /* TO7/70: bits are logic levels, framed */
    int per_read;              /* one bit per ROM sample instead of timing */
    /* Fast load: the ROM's cassette byte routine is trapped and returns
     * the image bytes directly (DCMOTO reads .k7 the same way). */
    int fast;                  /* 1 = trap the loader instead of the wire */
    uint16_t trap_pc;          /* entry of the ROM's read-a-byte routine */
    uint16_t trap_var;         /* system variable that receives the byte */
    /* DCMOTO publishes .k7 images whose custom loader was patched to an
     * undocumented 0x11 0xF1 trap returning raw image bytes; keep the raw
     * cursor for those images. */
    gsize raw_pos;
    int dcmoto_patch;
    /* Last tape byte counted in the activity indicator (host-only). */
    int64_t act_byte;
} To770Cassette;

/* MC6846 timer/port state (MAME mc6846_device semantics). */
typedef struct Mc6846 {
    uint8_t csr;            /* composite status, bit 7 = interrupt */
    uint8_t pcr;            /* control, bit 7 = data reset */
    uint8_t ddr;            /* port direction */
    uint8_t pdr;            /* port data latch ($E7C3, video plane select) */
    uint8_t tcr;            /* timer control */
    uint8_t tmsb;           /* high byte of the written preset */
    uint16_t latch;         /* 16-bit preset written by the CPU */
    uint16_t preset;        /* value reloaded at expiry */
    uint32_t target_cycles; /* CPU cycle count at the next expiry */
    int started;
    uint8_t csr0_pending;   /* CSR read, flag cleared by a TMSB/TLSB read */
    uint8_t csr1_pending;   /* CSR read, CP1 flag cleared by a port read */
    uint8_t cp1;
    qemu_irq irq;
} Mc6846;

/* THM-FC-1 diskette controller (TO8D), byte-level sector model. */
typedef struct Thmfc1 {
    uint8_t cmd0, cmd1, cmd2, stat0;
    uint8_t data, clk, sect, trck, cell;
    int state;              /* 0 idle, 1 delivering a sector */
    int cyl;                /* physical head position, 0..79 */
    int dir;                /* 1 = toward track 0 */
    int stp;
    int motor;
    BlockBackend *blk;
    uint64_t image_size;
    int tracks, sides, spt, sector_size;
    uint8_t buf[1024];
    int buflen, bufpos;
} Thmfc1;

/* Thomson CD 90-640: WD1770 floppy controller mapped in the extension I/O
 * window ($A7D0-$A7D3 and control latch $A7D8).  Sector-level model. */
typedef struct Cd90640 {
    int present;
    BlockBackend *blk[2];
    uint64_t size[2];
    int tracks[2], sides[2];
    uint8_t ctrl;               /* control latch */
    uint8_t err;                /* persistent status error bits */
    uint8_t track, sector, data;
    int status_type1;
    int busy, drq;
    int state;                  /* CDST_* */
    uint8_t buf[256];
    int bufpos, wpos;
    uint64_t woff;
    int drive, side, dden;
    int last_dir;
} Cd90640;

/* SDDRIVE controller: AT28C64 EEPROM + GAL SPI SD interface.  The SD card
 * is a FAT16 image built in RAM from sddrive.sel and the .sd file. */
typedef struct Sddrive {
    int present;
    int selected;
    int log;
    uint8_t eeprom[0x800];
    uint8_t *card;
    uint32_t card_blocks;
    size_t card_size;

    /* SPI bit engine: one clock per access to $E7BF. */
    uint8_t in_byte;
    int in_bits;
    uint8_t out_byte;
    int out_bits;
#define SDD_OUTQ_SIZE 8192
    uint8_t outq[SDD_OUTQ_SIZE];
    unsigned out_head, out_count;

    /* Command parser / multi-block read state. */
    int state;
    uint64_t cmd_sr;            /* 47-bit shift register after start bit */
    int cmd_bits;
    int multi;
    uint32_t multi_block;
    int force;                  /* TO770_SDD_FORCE: extension always selected */
    int trace;
    int trace_count;

    /* Single-block write state (CMD24). */
    int wstate;                 /* 0 idle, 1 waiting token, 2 payload */
    int wcount;
    uint32_t wblock;
    uint8_t wbuf[512];
} Sddrive;

/* Scripted key events let the tests drive the matrix without a UI. */
typedef struct To770KeyEvent {
    int64_t at_ns;
    int64_t at_cycles;         /* guest cycle target (1 cycle = 1 us) */
    QKeyCode code;
    bool down;
    bool joy_only;             /* "joy:" action: game port, not the matrix */
    bool by_hash;              /* fire when the screen hash matches */
    uint64_t hash;
} To770KeyEvent;

typedef struct To770State {
    MachineState parent_obj;

    MemoryRegion cart;
    MemoryRegion vram_mr;
    MemoryRegion base_ram_mr;
    MemoryRegion bank_ram_mr;
    MemoryRegion io_mr;
    MemoryRegion timer_rom_mr;
    MemoryRegion monitor_mr;
    MemoryRegion data_lo_mr;
    MemoryRegion data_hi_mr;
    MemoryRegion bios_mr;
    MemoryRegion cart_hi_mr;
    MemoryRegion ext_rom_mr;

    uint8_t cart_rom[4 * 0x4000];
    unsigned cart_nbanks;
    unsigned cart_bank;
    int cart_is_rom;       /* -kernel: MEMO7 ROM; else harness flat RAM */
    uint8_t vram[0x4000];
    uint8_t banks[32][0x2000];
    int bank_mode;
    uint8_t base_ram[0x4000];
    uint8_t bank_ram[0x18000];
    uint8_t timer_rom[0x800];
    uint8_t monitor[0x1000];

    Pia6821 pia[2];
    Mc6846 mc;
    Thmfc1 fdc;
    Cd90640 fdc640;
    Sddrive sdd;
    /* SDMOTO interface: SPI on PIA1 port A (PA5 SCK, PA6 MOSI, PA7 MISO).
     * Its card shares the Sddrive virtual-card engine in sdd. */
    int sdmoto_present;
    int sdmoto_sck;
    int sdmoto_miso;
    /* IRQ merging: the PIA (50 Hz on CB1) and the MC6846 share the CPU
     * IRQ line, like MAME's "mainirq" input merger. */
    qemu_irq cpu_irq;
    int pia_irq_level;
    int mc_irq_level;
    int64_t last_50hz_frame;
    uint8_t ga[4];
    uint8_t bank;
    QEMUTimer *dump_timer;
    int64_t dump_target_cycles;
    CPUState *cpu;
    DeviceState *video;
    uint32_t run_entry;

    /* Keyboard matrix: keys[column] bit 0..7 = row pulled low. */
    uint8_t keys[8];

    /* Game port: bit set = pressed (reads return the complement).
     * directions: P1 up/down/left/right = bits 0-3, P2 = bits 4-7.
     * buttons: P1/P2 action A = bits 6/7, action B = bits 2/3. */
    uint8_t joy_dirs;
    uint8_t joy_buttons;

    /* 1-bit buzzer (MC6846 PCR-3): the guest toggles it, the voice
     * synthesises a square wave with the measured half period. */
    AudioBackend *audio_be;
    SWVoiceOut *buzzer;
    volatile int buzzer_level;
    volatile int64_t buzzer_toggle_ns;
    volatile int buzzer_half_samples;
    int buzzer_phase;
    int buzzer_out;

    /* 6-bit DAC on PIA1 port B (PB0-PB5), 0..63 with 32 = silence.
     * Used by the SDVideo player and most TO8 music software. */
    SWVoiceOut *dac;
    volatile int dac_level;
    int dac_filt;
    /* Oversampled DAC stream: to770_dac_set converts each guest write
     * interval (virtual time) into 44.1 kHz frames of the held level, so
     * the audio callback is not limited to one level per buffer chunk.
     * Host-only state, guarded by dac_lock. */
    int16_t *dac_ring;
    unsigned dac_ring_head;
    unsigned dac_ring_count;
    int64_t dac_last_ns;
    int64_t dac_frac_ns;
    int dac_started;
    int16_t dac_last_raw;
    QemuMutex dac_lock;

    To770KeyEvent key_events[TO770_MAX_KEY_EVENTS];
    int key_event_count;
    int key_event_next;
    int64_t key_script_shift_cycles; /* lateness shift (host timing) */

    /* Host clipboard paste stream (not guest state). */
    char *paste_buf;
    size_t paste_len;
    size_t paste_pos;
    int paste_phase;
    int paste_shift_down;
    QKeyCode paste_code;
    int64_t paste_until_cycles;
    uint64_t frame_hash;       /* FNV-1a of the last published frame */
    uint64_t hash_hold_frame;  /* frames before a hash-pressed key is released */
    QKeyCode hash_held;        /* key held by a hash event, if any */
    int hash_hold;
    int key_idle_ticks;
    QEMUTimer *key_timer;

    /* Debug automation (TO770_AUTO_ADVANCE): the demos stop on a message
     * screen until a key is pressed, so a scripted run cannot traverse them
     * blind.  Press the next key of a small cycle when the displayed frame
     * has not changed for a while. */
    int auto_static;
    int auto_hold;
    int auto_cooldown;
    int auto_phase;

    /* ---- TO8 / TO8D ---- */
    int is_to8;
    uint8_t *ram;               /* 512K flat, video included */
    unsigned ram_size;
    uint8_t *soft_rom;          /* BASIC, 64K */
    size_t soft_rom_size;
    uint8_t *bios;              /* TO8 BIOS, 16K */
    unsigned cart_vpage;        /* $0000 window bank */
    unsigned data_vpage;        /* $A000/$C000 bank */
    uint8_t reg_sys1, reg_sys2, reg_ram, reg_cart;
    uint8_t to8_bios_bank;
    uint8_t to8_soft_select;
    uint8_t to8_video_page;     /* $4000 window: 0 = page 0, 1 = page 1 */
    uint8_t to8_page;           /* displayed 16 KB page ($E7DD bits 6-7) */
    uint8_t to8_soft_bank;
    uint8_t video_mode;
    uint8_t border_col;
    uint16_t palette[16];       /* 12-bit RGB */

    /* Per-scanline video state: the TO8 demos change the palette, mode and
     * page in the middle of a frame (raster bars, overscan).  Writes are
     * logged with the line they land on and replayed when the frame is
     * rendered. */
#define TO8_VCHG_MAX 262144
    /* -1: before the visible area (start of the vertical blank);
     * 0..199: visible line; 200: after the visible area (end vblank).
     * Entries are tagged with the guest frame they belong to, so a late
     * publication still renders exactly one frame. */
    int16_t vchg_line[TO8_VCHG_MAX];
    int64_t log_frame;          /* guest frame the log currently holds */
    int64_t published_frame;    /* guest frame already rendered (end phase) */
    uint8_t vchg_kind[TO8_VCHG_MAX];   /* 0 palette, 1 mode, 2 page, 3 border */
    uint8_t vchg_idx[TO8_VCHG_MAX];
    uint8_t vchg_x[TO8_VCHG_MAX];      /* group within the line, 0..40 */
    uint16_t vchg_val[TO8_VCHG_MAX];
    int vchg_count;

    /* Video-RAM writes of the current frame, in execution order.  The frame
     * is rendered line by line from this log: undo the writes newer than
     * each line, draw the line, so the RAM seen by a line is the RAM the
     * real beam would have read at that instant (software scrollers copy
     * the band during the frame; one end-of-frame snapshot shows it half
     * built). */
#define TO8_RWLOG_MAX 262144
    int rw_count;
    int64_t rw_frame;
    int16_t rw_line[TO8_RWLOG_MAX];
    uint8_t rw_x[TO8_RWLOG_MAX];       /* 8-pixel group within the line */
    uint16_t rw_addr[TO8_RWLOG_MAX];   /* physical 0..0xFFFF */
    uint8_t rw_old[TO8_RWLOG_MAX];
    uint8_t rw_new[TO8_RWLOG_MAX];
    uint16_t frame_pal[16];
    uint8_t frame_mode;
    uint8_t frame_page;
    uint8_t frame_border;
    uint16_t line_pal[200][16];   /* palette at the end of each line */
    uint16_t line_gpal[200][40][16]; /* palette in effect for each group */
    uint8_t line_mode[200][40];   /* video mode per 8-pixel group */
    uint8_t line_page[200][40];   /* VRAM page per 8-pixel group */
    uint8_t line_border[200];     /* border palette index per line */
    uint8_t pal_idx;
    uint8_t pal_data[32];
    int vblank_phase;
    uint8_t kbd_matrix[10];
    int kbd_ack;
    int kbd_caps;
    int kbd_step;
    uint16_t kbd_data;
    int kbd_last_key;
    int kbd_key_count;
    int64_t kbd_signal_ns;
    int64_t kbd_insn_ns;
    QEMUTimer *kbd_timer;

    /* ---- MO5 ---- */
    int is_mo5;
    To770Cassette *cass;         /* loaded .k7 tape, if any */
    uint8_t mo5_vram_page;      /* PIA0 PRA bit 0: which 8 KB plane is mapped */
    uint8_t mo5_border;         /* PIA0 PRA bits 1-4: border colour */
    uint8_t mo5_ext;            /* $A7CB extension latch */
    uint8_t mo5_keynum;         /* last key number written to PIA0 PB */
    uint8_t mo5_keys[58];       /* 58-key matrix: 1 = down */
    uint8_t *mo5_ext_rom;       /* optional CD90-640 ROM, 1984 bytes */

    /* ---- MO6 ---- */
    int is_mo6;
    int is_pro128;              /* Olivetti Prodest PC 128 (MO6 board) */
    int video_is_mo;            /* mode 0 renders as MO5, not TO7/70 */
    uint8_t mo6_data_vpage;     /* 8 KB data window page, 0..7 */
    uint8_t mo6_bios_bank;      /* $F000 window half, 0..1 */
    uint8_t mo5_reg_cart;       /* $A7CB extension latch (MO5 compatible) */
    uint8_t mo6_keys[9];        /* 9 lines x 8 columns */
    uint8_t *mo6_cart_lo;       /* $B000-$BFFF source, NULL = unmapped */
    uint8_t *mo6_cart_hi;       /* $C000-$EFFF source, NULL = unmapped */
    int mo6_cart_ro;

    /* ---- TO9+ keyboard: 6850 ACIA at $E7DE-$E7DF (to9_kbd.c) ---- */
    int to9_kbd;                /* machine is a TO9+ (ACIA keyboard) */
    uint8_t k9_status;          /* ACIA status register */
    uint8_t k9_ctrl;            /* ACIA control register */
    uint8_t k9_in;              /* last byte sent by the keyboard */
    int k9_parity;              /* expected parity: 0 even, 1 odd, 2 ignore */
    int k9_intr;                /* interrupt enables (control bits 5-7) */
    int k9_overrun;
    int k9_caps;
    int k9_pad;
    int k9_periph;
    int k9_byte_count;
    int k9_last_key;
    int k9_key_count;
    int k9_irq_level;
    QEMUTimer *k9_timer;

    /* Host input state for the UI hotkeys (not guest state). */
    bool state_shift;
    bool state_ctrl;
    bool state_alt;
    bool state_pending;
    int state_action;

    /* Anchor for the custom machine VMState field. */
    uint8_t vmstate_anchor;
} To770State;

/* mc6846.c */
void to770_update_irq(To770State *s);
void to770_pia_cb1(To770State *s, int level);
void to770_mc6846_init(To770State *s);
void to770_mc6846_reset(To770State *s);
uint64_t to770_mc6846_read(To770State *s, hwaddr addr);
void to770_mc6846_write(To770State *s, hwaddr addr, uint64_t value);
void to770_buzzer_set(To770State *s, int level);
void to770_dac_set(To770State *s, int level);
void to770_dac_reset(To770State *s);

/* cd90_640.c */
void cd90640_init(To770State *s);
void cd90640_attach_blk(To770State *s, int drive, BlockBackend *blk);
void cd90640_reset(Cd90640 *d);
uint64_t cd90640_read(void *opaque, hwaddr off);
void cd90640_write(void *opaque, hwaddr off, uint8_t v);

/* sddrive.c */
void sddrive_init(To770State *s);
bool sddrive_change_sd(To770State *s, const char *path, char **errmsg);
void sddrive_update_select(To770State *s);
uint8_t sddrive_reg_read(To770State *s);
void sddrive_reg_write(To770State *s, uint8_t value);
int sddrive_eeprom_read(To770State *s, hwaddr off, uint8_t *value);
void to770_pia1_porta_out(void *opaque);
void sdmoto_init(To770State *s);
bool sdmoto_change_sd(To770State *s, const char *path, char **errmsg);

/* to770_video.c */
DeviceState *to770_video_create(To770State *s);
void to770_video_save_frame(To770State *s, const char *path);
void to770_video_save_surface(To770State *s, const char *path);
void to770_video_reset(To770State *s);
void to770_video_frame_flush(To770State *s);
void to770_video_apply_pending(To770State *s);
void to770_video_vmstate_save(To770State *s, QEMUFile *f);
void to770_video_vmstate_load(To770State *s, QEMUFile *f);

/* to9_kbd.c: TO9+ serial keyboard (ACIA 6850) */
void to9_kbd_init(To770State *s);

/* cassette.c */
void to770_cassette_init(To770State *s);
void to770_cassette_load(To770State *s, const char *path, unsigned baud,
                         int motor_line);
bool to770_cassette_change(To770State *s, const char *path, char **errmsg);
int to770_cassette_bit(To770State *s);
void to770_cassette_motor(To770State *s, int level);
void to770_cassette_set_fast(To770State *s, uint16_t trap_pc, uint16_t var);
void to9_kbd_reset(To770State *s);
int to9_kbd_ktest(To770State *s);
uint8_t to9_kbd_acia_read(To770State *s, unsigned off);
void to9_kbd_acia_write(To770State *s, unsigned off, uint8_t v);

/* to8.c */
void to8_port_write(To770State *s, uint8_t data);
void to8_banks_update(void *opaque);
uint64_t to8_vreg_read(To770State *s, hwaddr off);
void to8_vreg_write(To770State *s, hwaddr off, uint64_t value);
uint64_t to8_ga_read(To770State *s, hwaddr off);
void to8_ga_write(To770State *s, hwaddr off, uint64_t value);
void to8_kbd_set(To770State *s, QKeyCode code, bool down);
int to8_video_line(To770State *s);
uint32_t to8_video_gpl(To770State *s);
void to8_video_log(To770State *s, int kind, int idx, unsigned value);
uint8_t to8_timer_port_in(To770State *s);
void thmfc1_init(Thmfc1 *f);
void thmfc1_reset(Thmfc1 *f);
void thmfc1_attach(Thmfc1 *f, BlockBackend *blk);
void thmfc1_change_medium(Thmfc1 *f, BlockBackend *blk);
uint64_t thmfc1_read(To770State *s, hwaddr off);
void thmfc1_write(To770State *s, hwaddr off, uint64_t value);
void to770_mc6846_set_cp1(To770State *s, int level);

/* shared device entry points */
extern const MemoryRegionOps to770_io_ops;
uint8_t to770_pia_read(Pia6821 *p, int reg);
void to770_pia_write(Pia6821 *p, int reg, uint8_t value);
uint8_t to770_pia1_porta_in(void *opaque);
uint8_t to770_pia1_portb_in(void *opaque);
uint8_t to8_pia0_porta_in(void *opaque);
uint8_t to9p_pia0_porta_in(void *opaque);

/* mo5.c */
void mo5_key_set(To770State *s, QKeyCode code, bool down);

/* mo6.c */
void mo6_banks_update(To770State *s);
void mo6_key_set(To770State *s, QKeyCode code, bool down);

/* input (to770.c) */
void to770_input_set(To770State *s, QKeyCode code, bool down);
void to770_keys_init(To770State *s);
void to770_paste_start(To770State *s, const char *text);
void to770_clipboard_paste(To770State *s);
void to770_clipboard_copy(To770State *s);
const uint8_t *to770_video_frame_ptr(To770State *s);
void to770_register_powerdown(void);
void to770_test_hooks_init(To770State *s);

/* vmstate.c */
void thomson_vmstate_register(To770State *s);

#endif
