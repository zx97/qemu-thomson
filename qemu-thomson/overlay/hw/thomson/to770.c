/*
 * Thomson TO7/70 machine (M1 skeleton)
 *
 * Memory map:
 *   0x0000-0x3FFF  cartridge window (16K, bank 0 for now)
 *   0x4000-0x5FFF  video RAM window (shape or colour plane)
 *   0x6000-0x9FFF  base RAM 16K
 *   0xA000-0xDFFF  banked RAM window 16K
 *   0xE7C0-0xE7FF  MC6846 / PIA 6821 x2 / gate array
 *   0xE800-0xEFFF  MC6846 internal ROM 2K
 *   0xF000-0xFFFF  monitor ROM 4K
 *
 * This is the first M1 step: address decoding, RAM/ROM, video plane select,
 * minimal PIA and 6846 register models.  Keyboard, timer interrupts, video
 * rendering and bank switching are added next.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/audio.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev.h"
#include "qemu/module.h"
#include "hw/core/loader.h"
#include "hw/core/irq.h"
#include "system/address-spaces.h"
#include "system/runstate.h"
#include "migration/snapshot.h"
#include "qemu/main-loop.h"
#include "qemu/aio.h"
#include "system/memory.h"
#include "exec/memattrs.h"
#include "ui/console.h"
#include "ui/input.h"
#include "cpu.h"
#include "to770.h"

#define TYPE_TO770_MACHINE MACHINE_TYPE_NAME("to770")



static To770State *to770_dump_state;
static char to770_dump_path[256];
static char to770_frame_dir[256];
static unsigned to770_frame_index;



static void to770_snapshot(To770State *s, uint8_t *out)
{
    if (s->is_to8) {
        memcpy(out, s->ram, 0x2000);
        memcpy(out + 0x2000, s->ram + 0x2000, 0x2000);
    } else if (s->bank_mode) {
        memcpy(out, s->banks[0], 0x2000);
        memcpy(out + 0x2000, s->banks[1], 0x2000);
    } else {
        memcpy(out, s->vram, sizeof(s->vram));
    }
}

static unsigned to770_dump_seq;

/* Path of one F12 output.  A dedicated TO770_*_DUMP variable wins;
 * otherwise TO770_DUMP_DIR makes every press write its own numbered set,
 * so captures of different demo parts never overwrite each other. */
static const char *to770_dump_target(char *buf, size_t size, unsigned seq,
                                     const char *env, const char *suffix)
{
    const char *e = getenv(env);
    const char *dir;

    if (e && e[0]) {
        return e;
    }
    dir = getenv("TO770_DUMP_DIR");
    if (dir && dir[0]) {
        snprintf(buf, size, "%s/dump_%03u_%s", dir, seq, suffix);
        return buf;
    }
    return NULL;
}

static void to770_dump_now(To770State *s)
{
    uint8_t buf[0x4000];
    FILE *f;
    unsigned seq = to770_dump_seq++;
    char p_frame[320], p_surf[320], p_pal[320], p_grid[320];
    char p_linepal[320], p_ram[320], p_pram[320];
    char p_gpal[320], p_vchg[320];

    to770_snapshot(s, buf);
    if (getenv("TO770_PC_RING")) {
        cpu6809_pc_ring_dump();
    }
    f = fopen(to770_dump_path, "wb");
    if (f) {
        fwrite(buf, 1, sizeof(buf), f);
        fclose(f);
    }
    {
        const char *rd = getenv("TO770_RAM_DUMP");

        if (rd && rd[0]) {
            f = fopen(rd, "wb");
            if (f) {
                fwrite(s->bank_ram, 1, 0x8000, f);
                fclose(f);
            }
        }
    }
    /* Video/keyboard state next to the RAM dump, always written: a black
     * screen is usually a palette or page problem, and the RAM dump alone
     * cannot tell which. */
    f = fopen("/dev/shm/to770-state.txt", "w");
    if (f) {
        int i;
        CPU6809State *env = s->cpu ? cpu_env(s->cpu) : NULL;

        fprintf(f, "pc=%04x cycles=%lld halted=%d\n",
                env ? (unsigned)(env->pc & 0xffff) : 0,
                env ? (long long)env->cycles : 0LL,
                s->cpu ? (int)CPU(s->cpu)->halted : -1);
        fprintf(f, "virt_ns=%lld\n",
                (long long)qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        fprintf(f, "video_mode=%02x to8_page=%u border=%u video_page=%u\n",
                s->video_mode, s->to8_page, s->border_col, s->to8_video_page);
        fprintf(f, "reg_sys1=%02x reg_sys2=%02x reg_ram=%02x reg_cart=%02x\n",
                s->reg_sys1, s->reg_sys2, s->reg_ram, s->reg_cart);
        fprintf(f, "data_vpage=%u cart_vpage=%u bank=%u\n",
                s->data_vpage, s->cart_vpage, s->bank);
        fprintf(f, "palette:");
        for (i = 0; i < 16; i++) {
            fprintf(f, " %04x", s->palette[i]);
        }
        fprintf(f, "\n");
        fprintf(f, "pia0 ora=%02x ddra=%02x cra=%02x orb=%02x ddrb=%02x crb=%02x\n",
                s->pia[0].ora, s->pia[0].ddra, s->pia[0].cra,
                s->pia[0].orb, s->pia[0].ddrb, s->pia[0].crb);
        fprintf(f, "pia1 ora=%02x ddra=%02x cra=%02x orb=%02x ddrb=%02x crb=%02x\n",
                s->pia[1].ora, s->pia[1].ddra, s->pia[1].cra,
                s->pia[1].orb, s->pia[1].ddrb, s->pia[1].crb);
        fprintf(f, "mc pdr=%02x ddr=%02x csr=%02x pcr=%02x\n",
                s->mc.pdr, s->mc.ddr, s->mc.csr, s->mc.pcr);
        fprintf(f, "joystick dirs=%02x buttons=%02x keys=%02x%02x%02x%02x\n",
                s->joy_dirs, s->joy_buttons,
                s->keys[0], s->keys[1], s->keys[2], s->keys[3]);
        if (s->is_to8) {
            unsigned char seen_mode[256] = { 0 };
            unsigned char seen_page[4] = { 0 };
            int y, x;

            for (y = 0; y < 200; y++) {
                for (x = 0; x < 40; x++) {
                    seen_mode[s->line_mode[y][x]] = 1;
                    if (s->line_page[y][x] < 4) {
                        seen_page[s->line_page[y][x]] = 1;
                    }
                }
            }
            fprintf(f, "line modes:");
            for (i = 0; i < 256; i++) {
                if (seen_mode[i]) {
                    fprintf(f, " %02x", i);
                }
            }
            fprintf(f, "\nline pages:");
            for (i = 0; i < 4; i++) {
                if (seen_page[i]) {
                    fprintf(f, " %d", i);
                }
            }
            fprintf(f, "\nvchg count=%d first=%d last=%d\n", s->vchg_count,
                    s->vchg_count ? s->vchg_line[0] : -1,
                    s->vchg_count ? s->vchg_line[s->vchg_count - 1] : -1);
            for (i = 0; i < s->vchg_count && i < 24; i++) {
                fprintf(f, "  vchg kind=%u line=%d x=%u idx=%u val=%04x\n",
                        s->vchg_kind[i], s->vchg_line[i], s->vchg_x[i],
                        s->vchg_idx[i], s->vchg_val[i]);
            }
        }
        fclose(f);
    }
    to770_video_save_frame(s, to770_dump_target(p_frame, sizeof(p_frame), seq,
                                                "TO770_RENDER_DUMP",
                                                "frame.bin"));
    to770_video_save_surface(s, to770_dump_target(p_surf, sizeof(p_surf), seq,
                                                  "TO770_SURFACE_DUMP",
                                                  "surface.ppm"));
    {
        const char *pal = to770_dump_target(p_pal, sizeof(p_pal), seq,
                                            "TO770_PALETTE_DUMP",
                                            "palette.bin");

        if (pal && s->is_to8) {
            FILE *pf = fopen(pal, "wb");

            if (pf) {
                fwrite(s->palette, 2, 16, pf);
                fclose(pf);
            }
        }
    }
    {
        const char *gp = to770_dump_target(p_grid, sizeof(p_grid), seq,
                                           "TO770_GRID_DUMP", "grid.bin");

        if (gp && s->is_to8) {
            FILE *pf = fopen(gp, "wb");

            if (pf) {
                fwrite(s->line_mode, 1, sizeof(s->line_mode), pf);
                fwrite(s->line_page, 1, sizeof(s->line_page), pf);
                fwrite(s->line_border, 1, sizeof(s->line_border), pf);
                fclose(pf);
            }
        }
    }
    {
        const char *lp = to770_dump_target(p_linepal, sizeof(p_linepal), seq,
                                           "TO770_LINEPAL_DUMP",
                                           "linepal.bin");

        if (lp && s->is_to8) {
            FILE *pf = fopen(lp, "wb");

            if (pf) {
                fwrite(s->line_pal, 2, 200 * 16, pf);
                fclose(pf);
            }
        }
    }
    {
        const char *gp = to770_dump_target(p_gpal, sizeof(p_gpal), seq,
                                           "TO770_GPAL_DUMP", "gpal.bin");

        if (gp && s->is_to8) {
            FILE *pf = fopen(gp, "wb");

            if (pf) {
                fwrite(s->line_gpal, 2, 200 * 40 * 16, pf);
                fclose(pf);
            }
        }
    }
    {
        /* Register-write log of the frame being assembled: line, kind
         * (0 palette, 1 mode, 2 page, 3 border), index, group, value.
         * This is the raw timing evidence for raster effects. */
        const char *vp = to770_dump_target(p_vchg, sizeof(p_vchg), seq,
                                           "TO770_VCHG_DUMP", "vchg.txt");

        if (vp && s->is_to8) {
            FILE *pf = fopen(vp, "w");
            int i;

            if (pf) {
                fprintf(pf, "# frame %lld count %d\n",
                        (long long)s->log_frame, s->vchg_count);
                for (i = 0; i < s->vchg_count; i++) {
                    fprintf(pf, "%d %u %u %u %u\n",
                            (int)s->vchg_line[i], s->vchg_kind[i],
                            s->vchg_idx[i], s->vchg_x[i],
                            (unsigned)s->vchg_val[i]);
                }
                fclose(pf);
            }
        }
    }
    {
        const char *save = to770_dump_target(p_ram, sizeof(p_ram), seq,
                                             "TO770_SAVE_RAM", "ram.bin");

        if (save) {
            uint8_t *ram = g_malloc0(0x10000);

            address_space_read(&address_space_memory, 0, MEMTXATTRS_UNSPECIFIED,
                               ram, 0x10000);
            f = fopen(save, "wb");
            if (f) {
                fwrite(ram, 1, 0x10000, f);
                fclose(f);
            }
            g_free(ram);
        }
    }
    {
        /* Physical RAM dump: the 64 KB address-space dump above mixes the
         * current bank mappings, it cannot be used to inspect a video page
         * that is not mapped at the time of the dump. */
        const char *save = to770_dump_target(p_pram, sizeof(p_pram), seq,
                                             "TO770_SAVE_PRAM", "pram.bin");

        if (save && s->is_to8) {
            f = fopen(save, "wb");
            if (f) {
                fwrite(s->ram, 1, s->ram_size, f);
                fclose(f);
            }
        }
    }
}

static void to770_dump_frame(void)
{
    To770State *s = to770_dump_state;
    char path[320];
    unsigned idx = to770_frame_index++;
    FILE *f;

    if (!to770_frame_dir[0]) {
        return;
    }
    snprintf(path, sizeof(path), "%s/frame_%04u.bin", to770_frame_dir, idx);
    f = fopen(path, "wb");
    if (f) {
        uint8_t buf[0x4000];
        to770_snapshot(s, buf);
        fwrite(buf, 1, sizeof(buf), f);
        fclose(f);
    }
    if (getenv("TO770_RENDER_DIR")) {
        snprintf(path, sizeof(path), "%s/render_%04u.bin",
                 to770_frame_dir, idx);
        to770_video_save_frame(s, path);
    }
}

static void to770_dump_on_exit(void)
{
    to770_dump_now(to770_dump_state);
    exit(0);
}

static void to770_dump_timer(void *opaque)
{
    To770State *s = opaque;
    int64_t cyc = s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : 0;

    /* TO770_DUMP_MS is a guest time: 1 ms = 1000 cycles.  Using virtual
     * nanoseconds made the dump land on a different guest instruction
     * from one run to the next because the virtual clock is warped
     * against host time. */
    if (cyc < s->dump_target_cycles) {
        timer_mod(s->dump_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000 * 1000LL);
        return;
    }
    to770_dump_now(s);
    exit(0);
}

/* ------------------------------------------------------------------ */
/* PIA 6821 (minimal)                                                 */
/* ------------------------------------------------------------------ */

/* 6821 board decoding: bit 0 selects port A/B, bit 1 selects data/control.
 * On the TO7 that maps $E7C8=PRA, $E7C9=PRB, $E7CA=CRA, $E7CB=CRB. */
static unsigned pia_reg(hwaddr addr)
{
    return ((unsigned)(addr & 1) << 1) | ((unsigned)(addr >> 1) & 1);
}

/* Merge the PIA and MC6846 interrupt requests onto the CPU IRQ line, like
 * MAME's "mainirq" input merger.  On the TO8 the 50 Hz video tick enters
 * through PIA0 CB1 and the BIOS waits for it (system variable $48). */
void to770_update_irq(To770State *s)
{
    THOMSON_ENV_FLAG(dbg_irq, "TO770_IRQ_DEBUG");
    int pia = 0;
    int i;

    for (i = 0; i < 2; i++) {
        Pia6821 *p = &s->pia[i];

        if ((p->cra & 0x80 && p->cra & 0x01) ||
            (p->cra & 0x40 && p->cra & 0x02) ||
            (p->crb & 0x80 && p->crb & 0x01) ||
            (p->crb & 0x40 && p->crb & 0x02)) {
            pia = 1;
        }
    }
    s->pia_irq_level = pia;
    if (dbg_irq) {
        static int last = -1;

        if (pia != last) {
            fprintf(stderr, "irq=%d pia0 cra=%02x crb=%02x "
                    "pia1 cra=%02x crb=%02x pc=%04x\n",
                    pia, s->pia[0].cra, s->pia[0].crb,
                    s->pia[1].cra, s->pia[1].crb,
                    cpu6809_cur_pc & 0xffff);
            last = pia;
        }
    }
    if (s->cpu_irq) {
        /* This runs both from the main loop (QEMU timers, BQL held) and
         * from the vCPU thread (a register write or the MC6846 cycle
         * hook); cpu_interrupt() requires the BQL on the vCPU side too. */
        bool bql = bql_locked();
        int level = pia || s->mc_irq_level || s->k9_irq_level;

        if (!bql) {
            bql_lock();
        }
        qemu_set_irq(s->cpu_irq, level);
        if (!bql) {
            bql_unlock();
        }
    }
}

/* CB1 input of PIA0: the video gate array pulses it at 50 Hz. */
void to770_pia_cb1(To770State *s, int level)
{
    THOMSON_ENV_FLAG(dbg_pia, "TO770_PIA_DEBUG");
    Pia6821 *p = &s->pia[0];

    level = level ? 1 : 0;
    if (level == p->cb1_level) {
        return;
    }
    p->cb1_level = level;
    if ((level && (p->crb & 0x10)) || (!level && !(p->crb & 0x10))) {
        p->crb |= 0x80;         /* IRQB1 */
    }
    if (dbg_pia) {
        fprintf(stderr, "cb1=%d crb=%02x\n", level, p->crb);
    }
    to770_update_irq(s);
}

static uint8_t pia_read(Pia6821 *p, int reg)
{
    THOMSON_ENV_FLAG(dbg_joy, "TO770_JOY_DEBUG");
    switch (reg & 3) {
    case 0:
        if (p->cra & 0x04) {
            uint8_t in = p->porta_in ? p->porta_in(p->opaque) : 0xff;
            uint8_t v = (p->ora & p->ddra) | (in & ~p->ddra);

            if (dbg_joy &&
                p == &((To770State *)p->opaque)->pia[1]) {
                CPU6809State *env = cpu_env(((To770State *)p->opaque)->cpu);

                fprintf(stderr, "pra pc=%04x ddra=%02x ora=%02x in=%02x -> %02x\n",
                        (unsigned)env->pc, p->ddra, p->ora, in, v);
            }
            return v;
        }
        if (dbg_joy &&
            p == &((To770State *)p->opaque)->pia[1]) {
            CPU6809State *env = cpu_env(((To770State *)p->opaque)->cpu);

            fprintf(stderr, "ddra pc=%04x ddra=%02x cra=%02x\n",
                    (unsigned)env->pc, p->ddra, p->cra);
        }
        return p->ddra;
    case 1:
    {
        uint8_t v = p->cra;

        p->cra &= ~0xc0;        /* reading CRA clears IRQA1/IRQA2 */
        to770_update_irq(p->opaque);
        return v;
    }
    case 2:
        if (p->crb & 0x04) {
            uint8_t in = p->portb_in ? p->portb_in(p->opaque) : 0xff;
            uint8_t v = (p->orb & p->ddrb) | (in & ~p->ddrb);

            if (dbg_joy && p == &((To770State *)p->opaque)->pia[1]) {
                CPU6809State *env = cpu_env(((To770State *)p->opaque)->cpu);

                fprintf(stderr, "prb pc=%04x ddrb=%02x orb=%02x in=%02x -> %02x\n",
                        (unsigned)env->pc, p->ddrb, p->orb, in, v);
            }
            return v;
        }
        return p->ddrb;
    default:
    {
        uint8_t v = p->crb;

        p->crb &= ~0xc0;        /* reading CRB clears IRQB1/IRQB2 */
        to770_update_irq(p->opaque);
        return v;
    }
    }
}

static void pia_write(Pia6821 *p, int reg, uint8_t value)
{
    THOMSON_ENV_FLAG(dbg_pia, "TO770_PIA_DEBUG");
    switch (reg & 3) {
    case 0:
        if (p->cra & 0x04) {
            p->ora = value;
        } else {
            p->ddra = value;
        }
        if (p->porta_out) {
            p->porta_out(p->opaque);
        }
        break;
    case 1: {
        /* A real 6821 ignores the two interrupt flags on a control
         * register write: they are set by the CA1/CA2 inputs and cleared
         * by reading the register.  Storing them from the data bus made a
         * ROM that writes $FF to CRA keep IRQA1 set forever, and the MO6
         * spent all its time in the IRQ handler (the keyboard was never
         * scanned). */
        uint8_t ca2 = 1;

        p->cra = (p->cra & 0xc0) | (value & 0x3f);
        /* CA2 output (bit 5 = 1): bit 4 = 1 selects set/clear mode, where
         * bit 3 drives the level (a ROM writes $3E for high and $36 for
         * low to stop/start the cassette motor).  The cassette motor hangs
         * on CA2 on the MO5. */
        if (p->cra & 0x20) {
            if (p->cra & 0x10) {
                ca2 = (p->cra & 0x08) ? 1 : 0;
            } else {
                ca2 = (p->cra & 0x08) ? 0 : 1;
            }
        }
        if (dbg_pia) {
            To770State *m = p->opaque;

            fprintf(stderr, "pia%d cra=%02x ca2=%d cyc=%lld\n",
                    m && p == &m->pia[1] ? 1 : 0, p->cra, ca2,
                    (long long)(m && m->cpu ? (long long)cpu_env(m->cpu)->cycles : -1));
        }
        if (ca2 != p->ca2_level) {
            p->ca2_level = ca2;
            if (p->ca2_out) {
                p->ca2_out(p->opaque, ca2);
            }
        }
        to770_update_irq(p->opaque);
        break;
    }
    case 2:
        if (p->crb & 0x04) {
            p->orb = value;
            /* TO8: PIA1 port B drives the 6-bit DAC on PB0-PB5. */
            if (p->opaque && p == &((To770State *)p->opaque)->pia[1] &&
                ((To770State *)p->opaque)->is_to8) {
                To770State *m = p->opaque;
                uint8_t driven = p->ddrb & 0x3f;

                to770_dac_set(m, driven == 0x3f ? (p->orb & 0x3f) : 32);
            }
        } else {
            p->ddrb = value;
        }
        if (p->opaque) {
            to8_banks_update(p->opaque);
        }
        break;
    case 3:
        p->crb = (p->crb & 0xc0) | (value & 0x3f);
        if (dbg_pia) {
            To770State *m = p->opaque;

            fprintf(stderr, "pia%d crb=%02x\n",
                    m && p == &m->pia[1] ? 1 : 0, value);
        }
        if (p->opaque) {
            to8_banks_update(p->opaque);
            to770_update_irq(p->opaque);
        }
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 1-bit buzzer on the 6846 CP2 pin                                    */
/* ------------------------------------------------------------------ */

#define TO770_AUDIO_RATE 44100
#define TO770_AUDIO_AMP  0x2000
/* 50 ms of constant level: the note stopped, output silence. */
#define TO770_BUZZER_QUIET (TO770_AUDIO_RATE / 20)







/* ------------------------------------------------------------------ */
/* game port (two 8-way sticks, two buttons each)                      */
/* ------------------------------------------------------------------ */

/* Directions read back on $E7CC, active low, one bit per direction. */
uint8_t to770_pia1_porta_in(void *opaque)
{
    To770State *s = opaque;
    uint8_t d = s->joy_dirs;
    uint8_t v;

    /* Up+down and left+right cannot be encoded; release both. */
    if ((d & 0x03) == 0x03) {
        d &= ~0x03;
    }
    if ((d & 0x0c) == 0x0c) {
        d &= ~0x0c;
    }
    if ((d & 0x30) == 0x30) {
        d &= ~0x30;
    }
    if ((d & 0xc0) == 0xc0) {
        d &= ~0xc0;
    }
    v = ~d;
    if (s->sdmoto_present) {
        /* SDMOTO replaces the second joystick's PA7 with the card MISO. */
        v = (v & 0x7f) | (s->sdmoto_miso ? 0x80 : 0);
    }
    return v;
}

/* Action buttons read back on $E7CD (DAC bits are outputs). */
uint8_t to770_pia1_portb_in(void *opaque)
{
    To770State *s = opaque;

    return ~s->joy_buttons;
}

static void to770_joy_set(To770State *s, QKeyCode code, bool down)
{
    uint8_t *reg;
    uint8_t mask;

    switch (code) {
    case Q_KEY_CODE_UP:
        reg = &s->joy_dirs;
        mask = 0x01;
        break;
    case Q_KEY_CODE_DOWN:
        reg = &s->joy_dirs;
        mask = 0x02;
        break;
    case Q_KEY_CODE_LEFT:
        reg = &s->joy_dirs;
        mask = 0x04;
        break;
    case Q_KEY_CODE_RIGHT:
        reg = &s->joy_dirs;
        mask = 0x08;
        break;
    case Q_KEY_CODE_KP_8:
        reg = &s->joy_dirs;
        mask = 0x10;
        break;
    case Q_KEY_CODE_KP_2:
        reg = &s->joy_dirs;
        mask = 0x20;
        break;
    case Q_KEY_CODE_KP_4:
        reg = &s->joy_dirs;
        mask = 0x40;
        break;
    case Q_KEY_CODE_KP_6:
        reg = &s->joy_dirs;
        mask = 0x80;
        break;
    case Q_KEY_CODE_CTRL:
    case Q_KEY_CODE_META_L:
    case Q_KEY_CODE_META_R:
        reg = &s->joy_buttons;
        mask = 0x40;                   /* P1 action A */
        break;
    case Q_KEY_CODE_CTRL_R:
        reg = &s->joy_buttons;
        mask = 0x80;                   /* P2 action A */
        break;
    case Q_KEY_CODE_ALT:
        reg = &s->joy_buttons;
        mask = 0x04;                   /* P1 action B */
        break;
    case Q_KEY_CODE_ALT_R:
        reg = &s->joy_buttons;
        mask = 0x08;                   /* P2 action B */
        break;
    default:
        return;
    }
    if (down) {
        *reg |= mask;
    } else {
        *reg &= ~mask;
    }
}

/* Accept friendly joystick names in TO770_JOY and TO770_KEYS. */
static bool to770_joy_name(const char *name, QKeyCode *code)
{
    static const struct {
        const char *name;
        QKeyCode code;
    } aliases[] = {
        { "FIRE", Q_KEY_CODE_CTRL },     { "FIRE2", Q_KEY_CODE_CTRL_R },
        { "FIREB", Q_KEY_CODE_ALT },     { "FIREB2", Q_KEY_CODE_ALT_R },
        { "CTRL", Q_KEY_CODE_CTRL },     { "CTRL_R", Q_KEY_CODE_CTRL_R },
        { "ALT", Q_KEY_CODE_ALT },       { "ALT_R", Q_KEY_CODE_ALT_R },
        { "META", Q_KEY_CODE_META_L },   { "META_L", Q_KEY_CODE_META_L },
        { "META_R", Q_KEY_CODE_META_R },
        { "P2UP", Q_KEY_CODE_KP_8 },     { "P2DOWN", Q_KEY_CODE_KP_2 },
        { "P2LEFT", Q_KEY_CODE_KP_4 },   { "P2RIGHT", Q_KEY_CODE_KP_6 },
        /* F12 is not a matrix key: it asks for a video state dump.  Allowing
         * it here lets an automated TO770_KEY_SCRIPT take several snapshots
         * of the same run, which TO770_DUMP_MS (one shot) cannot do.
         * F11 is the quick save-state key (Shift+F11 restores). */
        { "F12", Q_KEY_CODE_F12 },
        { "F11", Q_KEY_CODE_F11 },
    };
    size_t i;

    for (i = 0; i < ARRAY_SIZE(aliases); i++) {
        if (!strcasecmp(name, aliases[i].name)) {
            *code = aliases[i].code;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* keyboard matrix (TO7/70)                                            */
/*                                                                     */
/* Port B drives the columns through DDRB/ORB (active low), port A     */
/* reads the rows.  This 8x8 table is transcribed from MAME's           */
/* `to7_keyboard` input ports (src/mame/thomson/thomson.cpp, BSD-3).    */
/* QEMU key codes are positional, like MAME's KEYCODE_*, so the French  */
/* AZERTY labels land on the same physical keys.                        */
/* ------------------------------------------------------------------ */

typedef struct To770KeyDef {
    const char *name;
    QKeyCode code;
    int column;
    int row;
} To770KeyDef;

static const To770KeyDef to770_key_defs[] = {
    { "0", Q_KEY_CODE_0, 3, 6 },
    { "1", Q_KEY_CODE_1, 5, 7 },
    { "2", Q_KEY_CODE_2, 4, 7 },
    { "3", Q_KEY_CODE_3, 3, 7 },
    { "4", Q_KEY_CODE_4, 2, 7 },
    { "5", Q_KEY_CODE_5, 1, 7 },
    { "6", Q_KEY_CODE_6, 0, 7 },
    { "7", Q_KEY_CODE_7, 0, 6 },
    { "8", Q_KEY_CODE_8, 1, 6 },
    { "9", Q_KEY_CODE_9, 2, 6 },
    { "Q", Q_KEY_CODE_A, 5, 3 },
    { "B", Q_KEY_CODE_B, 4, 2 },
    { "C", Q_KEY_CODE_C, 6, 2 },
    { "D", Q_KEY_CODE_D, 3, 3 },
    { "E", Q_KEY_CODE_E, 3, 5 },
    { "F", Q_KEY_CODE_F, 2, 3 },
    { "G", Q_KEY_CODE_G, 1, 3 },
    { "H", Q_KEY_CODE_H, 0, 3 },
    { "I", Q_KEY_CODE_I, 1, 4 },
    { "J", Q_KEY_CODE_J, 0, 2 },
    { "K", Q_KEY_CODE_K, 1, 2 },
    { "L", Q_KEY_CODE_L, 2, 2 },
    { "M", Q_KEY_CODE_SEMICOLON, 4, 2 },
    { "COMMA", Q_KEY_CODE_M, 1, 0 },
    { "N", Q_KEY_CODE_N, 0, 0 },
    { "O", Q_KEY_CODE_O, 2, 4 },
    { "P", Q_KEY_CODE_P, 3, 4 },
    { "A", Q_KEY_CODE_Q, 5, 5 },
    { "R", Q_KEY_CODE_R, 2, 5 },
    { "S", Q_KEY_CODE_S, 4, 3 },
    { "T", Q_KEY_CODE_T, 1, 5 },
    { "U", Q_KEY_CODE_U, 0, 4 },
    { "V", Q_KEY_CODE_V, 5, 2 },
    { "Z", Q_KEY_CODE_W, 4, 5 },
    { "X", Q_KEY_CODE_X, 5, 0 },
    { "Y", Q_KEY_CODE_Y, 0, 5 },
    { "W", Q_KEY_CODE_Z, 6, 0 },
    { "SPACE", Q_KEY_CODE_SPC, 4, 0 },
    { "ENTER", Q_KEY_CODE_RET, 6, 4 },
    { "CLEAR", Q_KEY_CODE_ESC, 6, 3 },
    { "LEFT", Q_KEY_CODE_LEFT, 5, 1 },
    { "RIGHT", Q_KEY_CODE_RIGHT, 3, 1 },
    { "UP", Q_KEY_CODE_UP, 4, 1 },
    { "DOWN", Q_KEY_CODE_DOWN, 6, 1 },
    { "PLUS", Q_KEY_CODE_EQUAL, 5, 6 },
    { "MINUS", Q_KEY_CODE_MINUS, 4, 6 },
    { "ASTERISK", Q_KEY_CODE_APOSTROPHE, 5, 4 },
    { "SLASH", Q_KEY_CODE_SLASH, 4, 4 },
    { "DOT", Q_KEY_CODE_DOT, 2, 0 },
    { "AT", Q_KEY_CODE_GRAVE_ACCENT, 3, 0 },
    { "SHIFT", Q_KEY_CODE_SHIFT, 7, 0 },
    { "SHIFT_R", Q_KEY_CODE_SHIFT_R, 7, 0 },
};

static const To770KeyDef *to770_key_lookup(const char *name)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(to770_key_defs); i++) {
        if (strcasecmp(name, to770_key_defs[i].name) == 0) {
            return &to770_key_defs[i];
        }
    }
    return NULL;
}

static void to770_key_set(To770State *s, QKeyCode code, bool down)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(to770_key_defs); i++) {
        const To770KeyDef *k = &to770_key_defs[i];

        if (k->code != code) {
            continue;
        }
        if (down) {
            s->keys[k->column] |= 1 << k->row;
        } else {
            s->keys[k->column] &= ~(1 << k->row);
        }
    }
}

uint8_t to770_pia_read(Pia6821 *p, int reg)
{
    return pia_read(p, reg);
}

void to770_pia_write(Pia6821 *p, int reg, uint8_t value)
{
    pia_write(p, reg, value);
}

static void to770_state_action(int action);

static void to770_state_bh(void *opaque)
{
    To770State *s = opaque;
    int action = s->state_action;

    s->state_pending = false;
    s->state_action = 0;
    to770_state_action(action);
}

/* Quick save-state UI: F11 saves or (with Shift) restores the internal
 * snapshot named by TO770_STATE_NAME (default "quick") on the state drive.
 * This is the same save_snapshot/load_snapshot pair the monitor's savevm /
 * loadvm commands use; without a qcow2 state drive QEMU reports the error. */
static void to770_state_action(int action)
{
    const char *name = getenv("TO770_STATE_NAME");
    Error *err = NULL;

    if (!name || !name[0]) {
        name = "quick";
    }
    if (action == 2) {
        RunState saved_state = runstate_get();

        vm_stop(RUN_STATE_RESTORE_VM);
        if (load_snapshot(name, NULL, false, NULL, &err)) {
            load_snapshot_resume(saved_state);
            fprintf(stderr, "loadvm: restored snapshot '%s'\n", name);
        } else if (err) {
            error_report_err(err);
        }
    } else {
        if (save_snapshot(name, true, NULL, false, NULL, &err)) {
            fprintf(stderr, "savevm: saved snapshot '%s'\n", name);
        } else if (err) {
            error_report_err(err);
        }
    }
}

void to770_input_set(To770State *s, QKeyCode code, bool down)
{
    THOMSON_ENV_FLAG(dbg_input, "TO770_INPUT_LOG");
    if (code == Q_KEY_CODE_SHIFT || code == Q_KEY_CODE_SHIFT_R) {
        s->state_shift = down;
    }
    if (code == Q_KEY_CODE_CTRL || code == Q_KEY_CODE_CTRL_R) {
        s->state_ctrl = down;
    }
    if (code == Q_KEY_CODE_ALT) {   /* left Alt: AltGr is ALT_R */
        s->state_alt = down;
    }
    if (down && s->state_ctrl && s->state_alt) {
        /* UI hotkeys, usable even when the pointer is over the guest. */
        if (code == Q_KEY_CODE_R) {
            fprintf(stderr, "reset: Ctrl+Alt+R\n");
            qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_UI);
            return;
        }
        if (code == Q_KEY_CODE_V) {
            to770_clipboard_paste(s);
            return;
        }
        if (code == Q_KEY_CODE_C) {
            to770_clipboard_copy(s);
            return;
        }
    }
    if (code == Q_KEY_CODE_F11) {
        if (down && !s->state_pending) {
            s->state_pending = true;
            s->state_action = s->state_shift ? 2 : 1;
            aio_bh_schedule_oneshot(qemu_get_aio_context(),
                                    to770_state_bh, s);
        }
        return;
    }
    if (dbg_input) {
        long long us = s->cpu ? (long long)cpu_env(s->cpu)->cycles : 0;

        fprintf(stderr, "key qcode=%s down=%d us=%lld hash=%016llx\n",
                qapi_enum_lookup(&QKeyCode_lookup, code), down, us,
                (unsigned long long)s->frame_hash);
    }
    /* Debug helper: F12 snapshots the current video state (RAM, line
     * palettes, grid and rendered frame) without stopping the machine, so
     * a live session can capture a specific demo part. */
    if (s->is_to8 && code == Q_KEY_CODE_F12 && down) {
        to770_dump_now(s);
    }
    if (s->is_mo5) {
        mo5_key_set(s, code, down);
        to770_joy_set(s, code, down);
        return;
    }
    if (s->is_mo6) {
        mo6_key_set(s, code, down);
        to770_joy_set(s, code, down);
        return;
    }
    if (s->is_to8) {
        to8_kbd_set(s, code, down);
        /* The game port is the same as on the TO7/70 (PIA1 ports A/B). */
        to770_joy_set(s, code, down);
        return;
    }
    to770_key_set(s, code, down);
    to770_joy_set(s, code, down);
}

/* Port A of the system PIA returns the eight rows of one keyboard column.
 * The TO7/70 decodes the low three bits of port B into a column strobe, with
 * the column order inverted: column = 7 - (port B & 7).  A pressed key pulls
 * its row low.  (MAME: thomson_state::to770_sys_porta_in.) */
static uint8_t to770_pia0_porta_in(void *opaque)
{
    To770State *s = opaque;
    int keyline = (s->pia[0].orb & s->pia[0].ddrb) & 7;
    /* The cassette input is on the 6846 PRC bit 7 on the TO7/70, not on
     * this port: all eight bits are keyboard rows (MAME to770_sys_porta_in). */
    return ~s->keys[keyline];
}


static void to770_key_timer(void *opaque);
static void to770_paste_tick(To770State *s, int64_t cyc);

static void to770_key_timer_arm(To770State *s, int64_t delay_ns)
{
    if (!s->key_timer) {
        s->key_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, to770_key_timer, s);
    }
    timer_mod(s->key_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + delay_ns);
}

/* One scripted event: joy-only inputs bypass the key matrix. */
static void to770_key_fire(To770State *s, To770KeyEvent *ev)
{
    if (ev->joy_only) {
        to770_joy_set(s, ev->code, ev->down);
    } else {
        to770_input_set(s, ev->code, ev->down);
    }
}

static void to770_key_timer(void *opaque)
{
    THOMSON_ENV_FLAG(dbg_key, "TO770_KEY_DEBUG");
    To770State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t cyc = s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : 0;
    static int64_t last_cyc;
    int64_t delta = cyc - last_cyc;

    last_cyc = cyc;
    static int idle_wake = -1;

    if (idle_wake < 0) {
        idle_wake = getenv("TO770_KEY_IDLE_WAKE") ? 1 : 0;
    }
    /* The guest counts as stalled only when the CPU is halted (SYNC/CWAI)
     * or not one cycle elapsed.  A demo polling the keyboard in a busy
     * loop still advances cycles; feeding it keys early would scramble the
     * whole script. */
    if (CPU(s->cpu)->halted || delta == 0) {
        s->key_idle_ticks++;
    } else {
        s->key_idle_ticks = 0;
    }
    if (!idle_wake) {
        s->key_idle_ticks = 0;
    }

    /* Key script times are guest cycles (1 cycle = 1 us), not virtual
     * nanoseconds: the latter is warped against host time and made the
     * same script land in different demo parts from one run to the next.
     * When the guest idles on SYNC (BIOS waiting for a key) the cycle
     * counter stops; fall back to the virtual clock and to a plain
     * idle wake-up, otherwise a scripted key could never reach it.
     *
     * Deliver at most one event per timer callback.  When the main loop is
     * delayed (GTK redraw, audio, "guest is now late"), several overdue
     * events would otherwise fire back-to-back without the guest polling
     * the keyboard between press and release; a whole key press can vanish
     * that way.  Shift the remaining script by the lateness instead, so
     * press/hold/gap durations stay intact in guest time. */
    if (s->key_event_next < s->key_event_count) {
        To770KeyEvent *ev = &s->key_events[s->key_event_next];

        if (!ev->by_hash) {
            bool due_cyc = ev->at_cycles <= cyc;
            bool idle = CPU(s->cpu)->halted || s->key_idle_ticks > 50;
            bool due_ns = idle && ev->at_ns <= now;

            if (due_cyc || due_ns) {
                int64_t shift_cyc = 0, shift_ns = 0;
                int j;

                if (due_cyc) {
                    if (cyc > ev->at_cycles) {
                        shift_cyc = cyc - ev->at_cycles;
                        shift_ns = shift_cyc * 1000;
                    }
                } else if (now > ev->at_ns) {
                    shift_ns = now - ev->at_ns;
                    shift_cyc = shift_ns / 1000;
                }
                if (shift_cyc || shift_ns) {
                    for (j = s->key_event_next;
                         j < s->key_event_count; j++) {
                        if (s->key_events[j].by_hash) {
                            continue;
                        }
                        s->key_events[j].at_cycles += shift_cyc;
                        s->key_events[j].at_ns += shift_ns;
                    }
                    s->key_script_shift_cycles += shift_cyc;
                    if (dbg_key) {
                        fprintf(stderr,
                                "keyshift cyc=%lld ns=%lld total=%lld\n",
                                (long long)shift_cyc, (long long)shift_ns,
                                (long long)s->key_script_shift_cycles);
                    }
                }
                if (dbg_key) {
                    fprintf(stderr, "keyfire code=%d down=%d cyc=%lld\n",
                            (int)ev->code, ev->down, (long long)cyc);
                }
                to770_key_fire(s, ev);
                s->key_event_next++;
                if (!due_cyc) {
                    s->key_idle_ticks = 0;
                }
            }
        }
    }

    /* Clipboard paste stream: one key at a time, after any scripted keys
     * and once the Ctrl+Alt of the hotkey itself have been released (while
     * held they would turn the pasted letters into control codes). */
    if (s->paste_buf && s->key_event_next >= s->key_event_count &&
        !s->state_ctrl && !s->state_alt) {
        to770_paste_tick(s, cyc);
    }

    if (s->key_event_next < s->key_event_count || s->paste_buf) {
        timer_mod(s->key_timer, now + 100 * 1000LL);
    }
}

/* Map one ASCII character to the French Thomson matrix.  The key matrix
 * table (to770_key_defs) already names the AZERTY legends; digits need
 * Shift on AZERTY, lowercase needs Shift while Caps Lock is on (the reset
 * default of the ROMs). */
static bool to770_paste_char(char c, QKeyCode *code, bool *shift)
{
    char name[16];
    const To770KeyDef *k;

    *shift = false;
    if (c >= 'a' && c <= 'z') {
        name[0] = c - 'a' + 'A';
        name[1] = 0;
        *shift = true;
    } else if (c >= 'A' && c <= 'Z') {
        name[0] = c;
        name[1] = 0;
    } else if (c >= '0' && c <= '9') {
        name[0] = c;
        name[1] = 0;
        *shift = true;
    } else {
        switch (c) {
        case ' ':  strcpy(name, "SPACE"); break;
        case ',':  strcpy(name, "COMMA"); break;
        case '.':  strcpy(name, "DOT"); break;
        case '/':  strcpy(name, "SLASH"); break;
        case '+':  strcpy(name, "PLUS"); break;
        case '-':  strcpy(name, "MINUS"); break;
        case '*':  strcpy(name, "ASTERISK"); break;
        case '@':  strcpy(name, "AT"); break;
        case '\n':
            *code = Q_KEY_CODE_RET;
            return true;
        case '\t':
            *code = Q_KEY_CODE_TAB;
            return true;
        default:
            return false;
        }
    }
    k = to770_key_lookup(name);
    if (!k) {
        return false;
    }
    *code = k->code;
    return true;
}

static void to770_paste_clear(To770State *s)
{
    if (s->paste_shift_down) {
        to770_input_set(s, Q_KEY_CODE_SHIFT, false);
        s->paste_shift_down = 0;
    }
    g_free(s->paste_buf);
    s->paste_buf = NULL;
    s->paste_len = 0;
    s->paste_pos = 0;
    s->paste_phase = 0;
}

static void to770_paste_tick(To770State *s, int64_t cyc)
{
    char c;
    QKeyCode code;
    bool shift;

    if (!s->paste_buf) {
        return;
    }
    if (s->paste_pos >= s->paste_len) {
        to770_paste_clear(s);
        return;
    }
    if (cyc < s->paste_until_cycles) {
        return;
    }
    if (s->paste_phase == 0) {
        while (s->paste_pos < s->paste_len) {
            c = s->paste_buf[s->paste_pos];
            if (c == '\r') {       /* CRLF input from the host */
                s->paste_pos++;
                continue;
            }
            if (c == '\t') {
                c = ' ';
            }
            if (to770_paste_char(c, &code, &shift)) {
                break;
            }
            s->paste_pos++;
        }
        if (s->paste_pos >= s->paste_len) {
            to770_paste_clear(s);
            return;
        }
        if (shift) {
            to770_input_set(s, Q_KEY_CODE_SHIFT, true);
            s->paste_shift_down = 1;
        }
        to770_input_set(s, code, true);
        s->paste_code = code;
        s->paste_phase = 1;
        s->paste_until_cycles = cyc + 35000;    /* 35 ms key hold */
    } else {
        to770_input_set(s, s->paste_code, false);
        if (s->paste_shift_down) {
            to770_input_set(s, Q_KEY_CODE_SHIFT, false);
            s->paste_shift_down = 0;
        }
        s->paste_pos++;
        s->paste_phase = 0;
        s->paste_until_cycles = cyc + 15000;    /* 15 ms gap */
    }
}

void to770_paste_start(To770State *s, const char *text)
{
    if (!s || !text) {
        return;
    }
    if (s->paste_buf) {
        to770_paste_clear(s);
    }
    s->paste_buf = g_strdup(text);
    s->paste_len = strlen(s->paste_buf);
    s->paste_pos = 0;
    s->paste_phase = 0;
    s->paste_shift_down = 0;
    s->paste_until_cycles = 0;
    if (!s->paste_len) {
        g_free(s->paste_buf);
        s->paste_buf = NULL;
        return;
    }
    fprintf(stderr, "clipboard: pasting %zu characters\n", s->paste_len);
    to770_key_timer_arm(s, 100 * 1000LL);
}

/* The TO8/TO7 have a mechanical power switch and no software power-off.
 * QEMU's "Quit" menu item already closes the emulator, so a "Power Down"
 * request (Machine menu, `system_powerdown`) is mapped to what switching
 * the machine off and on again does: the RAM is lost (with the ROM's
 * warm-start marker, so the boot can no longer resume the previous
 * program) and the machine resets, which returns to the boot menu. */
static void to770_powerdown(Notifier *n, void *opaque)
{
    To770State *s = (To770State *)current_machine;

    if (s) {
        if (s->is_to8) {
            if (s->ram) {
                memset(s->ram, 0, s->ram_size);
            }
        } else {
            memset(s->vram, 0, sizeof(s->vram));
            memset(s->banks, 0, sizeof(s->banks));
            memset(s->base_ram, 0, sizeof(s->base_ram));
            memset(s->bank_ram, 0, sizeof(s->bank_ram));
        }
    }
    qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_UI);
}

static Notifier to770_powerdown_notifier = {
    .notify = to770_powerdown,
};

void to770_register_powerdown(void)
{
    qemu_register_powerdown_notifier(&to770_powerdown_notifier);
}

/* PIA0 CA2 drives the cassette motor on the MO family. */
static void to770_cassette_motor_hook(void *opaque, int level)
{
    to770_cassette_motor((To770State *)opaque, level);
}

void to770_keys_init(To770State *s)
{
    const char *held = getenv("TO770_KEYS");
    const char *joy = getenv("TO770_JOY");
    const char *script = getenv("TO770_KEY_SCRIPT");
    char **names;
    int i;

    if (held && held[0]) {
        names = g_strsplit(held, ",", -1);
        for (i = 0; names[i]; i++) {
            const char *name = g_strstrip(names[i]);
            const To770KeyDef *k = to770_key_lookup(name);
            QKeyCode code;

            if (k) {
                to770_input_set(s, k->code, true);
            } else if (to770_joy_name(name, &code)) {
                to770_input_set(s, code, true);
            } else {
                error_report("to770: unknown key '%s'", name);
            }
        }
        g_strfreev(names);
    }

    /* TO770_JOY holds game-port inputs without touching the key matrix. */
    if (joy && joy[0]) {
        names = g_strsplit(joy, ",", -1);
        for (i = 0; names[i]; i++) {
            const char *name = g_strstrip(names[i]);
            const To770KeyDef *k = to770_key_lookup(name);
            QKeyCode code;

            if (k) {
                to770_joy_set(s, k->code, true);
            } else if (to770_joy_name(name, &code)) {
                to770_joy_set(s, code, true);
            } else {
                error_report("to770: unknown joystick input '%s'", name);
            }
        }
        g_strfreev(names);
    }

    s->pia[0].ca2_out = to770_cassette_motor_hook;
    s->pia[0].ca2_level = 1;

    if (script && script[0]) {
        gchar *text = NULL;
        char **lines;
        int n = 0;

        if (!g_file_get_contents(script, &text, NULL, NULL)) {
            error_report("to770: cannot read key script '%s'", script);
            return;
        }
        lines = g_strsplit(text, "\n", -1);
        for (i = 0; lines[i] && n < TO770_MAX_KEY_EVENTS; i++) {
            int ms;
            char action[8], name[32];
            const To770KeyDef *k;
            QKeyCode code;

            uint64_t evhash = 0;

            if (lines[i][0] == '@') {
                if (sscanf(g_strstrip(lines[i]), "@%llx %7s %31s",
                           (unsigned long long *)&evhash, action, name) != 3) {
                    continue;
                }
            } else if (sscanf(g_strstrip(lines[i]), "%d %7s %31s",
                              &ms, action, name) != 3) {
                continue;
            }
            /* "joy:NAME" presses the game port only.  The action button
             * of the HCL disk is the game-pad button, and pressing the
             * keyboard CTRL at the same time makes the loader abort back
             * to the copier, so a scripted game-pad press must not touch
             * the key matrix. */
            if (!strncasecmp(name, "joy:", 4)) {
                if (!to770_joy_name(name + 4, &code)) {
                    error_report("to770: unknown joystick input '%s'",
                                 name + 4);
                    continue;
                }
                s->key_events[n].joy_only = true;
            } else {
                k = to770_key_lookup(name);
                if (k) {
                    code = k->code;
                } else if (!to770_joy_name(name, &code)) {
                    error_report("to770: unknown key '%s'", name);
                    continue;
                }
                s->key_events[n].joy_only = false;
            }
            s->key_events[n].at_ns = (int64_t)ms * 1000 * 1000;
            s->key_events[n].at_cycles = (int64_t)ms * 1000;
            s->key_events[n].by_hash = evhash != 0;
            s->key_events[n].hash = evhash;
            if (evhash) {
                /* Fired from the frame hash, never by the timer. */
                s->key_events[n].at_cycles = INT64_MAX;
                s->key_events[n].at_ns = INT64_MAX;
            }
            s->key_events[n].code = code;
            s->key_events[n].down = strcasecmp(action, "down") == 0;
            n++;
        }
        g_strfreev(lines);
        g_free(text);
        s->key_event_count = n;
        if (n) {
            to770_key_timer_arm(s, 1000 * 1000LL);
        }
    }

    /* Test/programming hook: inject literal text at a guest time (cycles)
     * without needing the host clipboard. */
    {
        const char *pt = getenv("TO770_PASTE_TEXT");

        if (pt && pt[0]) {
            const char *ms = getenv("TO770_PASTE_MS");

            s->paste_buf = g_strdup(pt);
            s->paste_len = strlen(pt);
            s->paste_pos = 0;
            s->paste_phase = 0;
            s->paste_until_cycles = ms ? strtoll(ms, NULL, 0) * 1000 : 0;
            to770_key_timer_arm(s, 100 * 1000LL);
        }
    }
}

/* ------------------------------------------------------------------ */
/* video                                                              */


/* ------------------------------------------------------------------ */
/* MEMO7 cartridge window $0000-$3FFF                                 */
/*                                                                     */
/* 16 KB window, up to four 16 KB banks.  A write to $0000-$1FFF and a  */
/* read of $0000-$0003 select the bank (offset & 3), exactly like the   */
/* TO7/TO7-70 address decoder (MAME to7_cartridge_w/_r).                */
/* ------------------------------------------------------------------ */

static uint64_t to770_cart_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;
    unsigned off = addr & 0x3fff;
    unsigned bank;
    uint8_t v;

    if (!s->cart_is_rom) {
        /* Test harness: a flat, writable window (the reference machine has
         * plain RAM there, and the Pulsar driver keeps its stack at $3BFE). */
        return s->cart_rom[off];
    }
    bank = s->cart_nbanks ? (s->cart_bank % s->cart_nbanks) : 0;
    v = s->cart_rom[bank * 0x4000 + off];
    if (off < 4) {
        s->cart_bank = off & 3;
    }
    return v;
}

static void to770_cart_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    if (!s->cart_is_rom) {
        s->cart_rom[addr & 0x3fff] = value;
        return;
    }
    if (addr < 0x2000) {
        s->cart_bank = addr & 3;
    }
}

static const MemoryRegionOps to770_cart_ops = {
    .read = to770_cart_read,
    .write = to770_cart_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* video window                                                       */
/* ------------------------------------------------------------------ */

static uint64_t to770_vram_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    if (s->bank_mode) {
        return s->banks[s->mc.pdr & 0x1f][addr & 0x1fff];
    }
    return s->vram[(((s->mc.pdr & 1) ? 0x2000 : 0) + addr) & 0x3fff];
}

static void to770_vram_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    THOMSON_ENV_FLAG(dbg_wlog, "TO770_WRITE_LOG");
    if (dbg_wlog && s->cpu) {
        fprintf(stderr, "W %04x %02x %04x %02x\n",
                cpu6809_cur_pc & 0xffff, s->mc.pdr & 0x1f,
                (unsigned)addr & 0x1fff, (unsigned)value & 0xff);
    }
    if (s->bank_mode) {
        s->banks[s->mc.pdr & 0x1f][addr & 0x1fff] = value;
        return;
    }
    s->vram[(((s->mc.pdr & 1) ? 0x2000 : 0) + addr) & 0x3fff] = value;
}

static const MemoryRegionOps to770_vram_ops = {
    .read = to770_vram_read,
    .write = to770_vram_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* banked RAM window                                                  */
/* ------------------------------------------------------------------ */

static uint64_t to770_bank_read(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    return s->bank_ram[((s->bank & 7) * 0x4000 + addr) % sizeof(s->bank_ram)];
}

static void to770_bank_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    To770State *s = opaque;

    s->bank_ram[((s->bank & 7) * 0x4000 + addr) % sizeof(s->bank_ram)] = value;
}

static const MemoryRegionOps to770_bank_ops = {
    .read = to770_bank_read,
    .write = to770_bank_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* I/O window 0xE7C0-0xE7FF                                           */
/* ------------------------------------------------------------------ */



/* Level-driven interrupt: the CPU takes it when its I mask allows and the
 * line stays high until the handler clears CSR bit 0. */










static uint64_t to770_io_read_inner(void *opaque, hwaddr addr, unsigned size)
{
    To770State *s = opaque;

    if (addr < 0x08) {
        return to770_mc6846_read(s, addr);
    }
    if (addr < 0x0c) {
        return pia_read(&s->pia[0], pia_reg(addr));
    }
    if (addr < 0x10) {
        return pia_read(&s->pia[1], pia_reg(addr));
    }
    if (s->is_to8 && addr >= 0x1a && addr <= 0x1d) {
        return to8_vreg_read(s, addr - 0x1a);
    }
    if (s->is_to8 && s->to9_kbd && addr >= 0x1e && addr <= 0x1f) {
        return to9_kbd_acia_read(s, addr - 0x1e);
    }
    if (addr >= 0x24 && addr < 0x28) {
        return s->is_to8 ? to8_ga_read(s, addr - 0x24) : s->ga[addr & 3];
    }
    if (s->is_to8 && addr >= 0x10 && addr < 0x18) {
        return thmfc1_read(s, addr - 0x10);
    }
    return 0xff;
}

static void to770_io_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    To770State *s = opaque;
    uint8_t v = value;

    if (addr < 0x08) {
        to770_mc6846_write(s, addr, value);
        return;
    }
    if (addr < 0x0c) {
        pia_write(&s->pia[0], pia_reg(addr), v);
        return;
    }
    if (addr < 0x10) {
        pia_write(&s->pia[1], pia_reg(addr), v);
        return;
    }
    if (s->is_to8 && s->to9_kbd && addr >= 0x1e && addr <= 0x1f) {
        to9_kbd_acia_write(s, addr - 0x1e, v);
        return;
    }
    if (s->is_to8 && addr >= 0x1a && addr <= 0x1d) {
        to8_vreg_write(s, addr - 0x1a, v);
        return;
    }
    if (addr >= 0x24 && addr < 0x28) {
        if (s->is_to8) {
            to8_ga_write(s, addr - 0x24, v);
        } else {
            s->ga[addr & 3] = v;
        }
        return;
    }
    if (s->is_to8 && addr >= 0x10 && addr < 0x18) {
        thmfc1_write(s, addr - 0x10, v);
        return;
    }
}

static uint64_t to770_io_read(void *opaque, hwaddr addr, unsigned size)
{
    uint64_t v = to770_io_read_inner(opaque, addr, size);

    THOMSON_ENV_FLAG(dbg_io, "TO770_IO_LOG");
    if (dbg_io) {
        fprintf(stderr, "IO %02llx -> %02llx\n",
                (unsigned long long)addr, (unsigned long long)v);
    }
    return v;
}

const MemoryRegionOps to770_io_ops = {
    .read = to770_io_read,
    .write = to770_io_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* ------------------------------------------------------------------ */
/* machine                                                            */
/* ------------------------------------------------------------------ */

static void load_monitor_rom(To770State *s, const char *path)
{
    uint8_t buf[0x2000];
    FILE *f = fopen(path, "rb");
    size_t n;

    if (!f) {
        error_report("to770: cannot open monitor '%s'", path);
        exit(1);
    }
    n = fread(buf, 1, sizeof(buf), f);
    fclose(f);

    /* The 6K dumps are 2K MC6846 ROM followed by the 4K monitor. */
    if (n >= 0x1800) {
        memcpy(s->timer_rom, buf, 0x800);
        memcpy(s->monitor, buf + 0x800, 0x1000);
    } else if (n == 0x1000) {
        memcpy(s->monitor, buf, 0x1000);
    } else if (n == 0x800) {
        memcpy(s->timer_rom, buf, 0x800);
    } else {
        error_report("to770: unsupported monitor size %zu", n);
        exit(1);
    }
}

/*
 * Load a program the way the monitor's cassette/BASIC loader does: the
 * Thomson binary container is
 *
 *     00          block kind (0x00 = binary)
 *     xxxx        big-endian payload length
 *     xxxx        big-endian load address
 *
 * and execution starts at the load address.  A file that does not start with
 * 0x00 is treated as a raw image at TO770_RUN_ADDR (default $A000).
 */
/*
 * .k7 files are demodulated tape streams: sync 0x3C, type, length, data,
 * checksum, repeated.  A file is a namefile block (type 0), data blocks
 * (type 1) and an end marker (0xFF).  Binary files carry the same 5-byte
 * container as TO770_RUN.  TO770_K7_FILE=n or TO770_K7_NAME=NAME selects a
 * file; by default the first binary one is loaded.
 */
typedef struct K7File {
    char name[9];
    char ext[4];
    GByteArray *data;
} K7File;

static void k7_file_free(gpointer p)
{
    K7File *f = p;

    g_byte_array_free(f->data, TRUE);
    g_free(f);
}

static GPtrArray *to770_k7_parse(const uint8_t *data, gsize size)
{
    GPtrArray *files = g_ptr_array_new_with_free_func(k7_file_free);
    K7File *cur = NULL;
    gsize i = 0;

    while (i < size) {
        unsigned type, len, sum, cks, k;

        while (i < size && data[i] != 0x3c) {
            i++;
        }
        if (i + 2 >= size) {
            break;
        }
        i++;                            /* sync */
        if (data[i] == 0x5a) {
            i++;                        /* second sync dialect */
        }
        if (i + 2 > size) {
            break;
        }
        type = data[i++];
        len = data[i++];
        if (i + len + 1 > size) {
            break;
        }
        sum = type + len;
        for (k = 0; k < len; k++) {
            sum += data[i + k];
        }
        cks = data[i + len];
        i += len + 1;
        if ((sum & 0xff) != cks) {
            continue;                   /* bad block: keep scanning */
        }
        if (type == 0x00 && len >= 12) {
            cur = g_new0(K7File, 1);
            memcpy(cur->name, data + i - len - 1, 8);
            cur->name[8] = 0;
            memcpy(cur->ext, data + i - len - 1 + 8, 3);
            cur->ext[3] = 0;
            g_strstrip(cur->name);
            g_strstrip(cur->ext);
            cur->data = g_byte_array_new();
            g_ptr_array_add(files, cur);
        } else if (type == 0x01 && cur) {
            g_byte_array_append(cur->data, data + i - len - 1, len);
        } else if (type == 0xff) {
            cur = NULL;
        }
    }
    return files;
}

static uint32_t to770_load_program(To770State *s, const char *path)
{
    gchar *data = NULL;
    gsize size = 0;
    unsigned addr, len;

    if (!g_file_get_contents(path, &data, &size, NULL)) {
        error_report("to770: cannot open program '%s'", path);
        exit(1);
    }
    if (size >= 5 && (uint8_t)data[0] == 0x00) {
        len = ((uint8_t)data[1] << 8) | (uint8_t)data[2];
        addr = ((uint8_t)data[3] << 8) | (uint8_t)data[4];
        if (len > size - 5) {
            error_report("to770: '%s': declared length %u, file has %zu",
                         path, len, (size_t)size - 5);
            exit(1);
        }
        address_space_write(&address_space_memory, addr,
                            MEMTXATTRS_UNSPECIFIED, data + 5, len);
        g_free(data);
        fprintf(stderr, "to770: loaded %u bytes at $%04x from %s\n",
                len, addr, path);
        return addr;
    }
    {
        GPtrArray *files = to770_k7_parse((const uint8_t *)data, size);
        const char *want_name = getenv("TO770_K7_NAME");
        const char *want_file = getenv("TO770_K7_FILE");
        K7File *picked = NULL;
        unsigned want_index = want_file ? strtoul(want_file, NULL, 0) : 0;
        unsigned i;

        for (i = 0; i < files->len; i++) {
            K7File *f = g_ptr_array_index(files, i);
            bool container = f->data->len >= 5 && f->data->data[0] == 0x00;
            unsigned tlen = container ?
                ((f->data->data[1] << 8) | f->data->data[2]) : 0;

            container = container && tlen <= f->data->len - 5;
            if (want_name && want_name[0]) {
                if (strcasecmp(f->name, want_name) == 0 && container) {
                    picked = f;
                    break;
                }
                continue;
            }
            if (want_file) {
                if (i == want_index && container) {
                    picked = f;
                    break;
                }
                continue;
            }
            if (container) {
                picked = f;
                break;
            }
        }
        if (picked) {
            unsigned tlen = (picked->data->data[1] << 8) | picked->data->data[2];
            unsigned taddr = (picked->data->data[3] << 8) |
                             picked->data->data[4];

            if (picked->data->len >= 5 && picked->data->data[0] == 0x00 &&
                tlen <= picked->data->len - 5) {
                address_space_write(&address_space_memory, taddr,
                                    MEMTXATTRS_UNSPECIFIED,
                                    picked->data->data + 5, tlen);
                fprintf(stderr,
                        "to770: loaded %s.%s: %u bytes at $%04x\n",
                        picked->name, picked->ext, tlen, taddr);
                g_ptr_array_free(files, TRUE);
                g_free(data);
                return taddr;
            }
        }
        g_ptr_array_free(files, TRUE);
    }
    {
        const char *v = getenv("TO770_RUN_ADDR");
        uint32_t base = v ? strtoul(v, NULL, 0) & 0xffff : 0xa000;

        if (size > 0x10000 - base) {
            error_report("to770: '%s' does not fit at $%04x",
                         path, base);
            exit(1);
        }
        address_space_write(&address_space_memory, base,
                            MEMTXATTRS_UNSPECIFIED, data, size);
        g_free(data);
        fprintf(stderr, "to770: loaded %zu raw bytes at $%04x from %s\n",
                (size_t)size, base, path);
        return base;
    }
}

void to770_test_hooks_init(To770State *s)
{
    const char *path = getenv("TO770_VRAM_DUMP");
    const char *ms = getenv("TO770_DUMP_MS");

    snprintf(to770_dump_path, sizeof(to770_dump_path), "%s",
             path ? path : "/dev/shm/to770-vram.bin");
    path = getenv("TO770_FRAME_DIR");
    snprintf(to770_frame_dir, sizeof(to770_frame_dir), "%s",
             path ? path : "");
    to770_dump_state = s;
    if (ms) {
        s->dump_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                     to770_dump_timer, s);
        s->dump_target_cycles = (int64_t)atoi(ms) * 1000;
        timer_mod(s->dump_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000 * 1000LL);
    }

    if (to770_frame_dir[0]) {
        cpu6809_test_dump = to770_dump_frame;
    }
    if (getenv("TO770_VRAM_DUMP")) {
        cpu6809_test_exit = to770_dump_on_exit;
    }
}

static void to770_init(MachineState *machine)
{
    To770State *s = (To770State *)machine;
    MemoryRegion *sys = get_system_memory();

    to770_test_hooks_init(s);

    /* The TO7/70 harness uses the synthetic 0x01 terminator; the real TO8D
     * (to8_machine_init) does not, so a program that executes the
     * undocumented 0x01 opcode keeps running there. */
    cpu6809_test_terminator = true;

    s->bank_mode = getenv("TO770_BANKS") != NULL;

    memset(s->cart_rom, 0x39, sizeof(s->cart_rom)); /* absent cart: RTS */
    s->cart_nbanks = 0;
    s->cart_bank = 0;
    s->cart_is_rom = 0;
    memset(s->timer_rom, 0xff, sizeof(s->timer_rom));
    memset(s->monitor, 0xff, sizeof(s->monitor));

    to770_mc6846_init(s);

    memory_region_init_io(&s->cart, NULL, &to770_cart_ops, s,
                          "to770.cart", 0x4000);
    memory_region_add_subregion(sys, 0x0000, &s->cart);

    memory_region_init_io(&s->vram_mr, NULL, &to770_vram_ops, s,
                          "to770.vram", 0x2000);
    memory_region_add_subregion(sys, 0x4000, &s->vram_mr);

    memory_region_init_ram_ptr(&s->base_ram_mr, NULL, "to770.base",
                               sizeof(s->base_ram), s->base_ram);
    memory_region_add_subregion(sys, 0x6000, &s->base_ram_mr);

    memory_region_init_io(&s->bank_ram_mr, NULL, &to770_bank_ops, s,
                          "to770.bank", 0x4000);
    memory_region_add_subregion(sys, 0xa000, &s->bank_ram_mr);

    memory_region_init_io(&s->io_mr, NULL, &to770_io_ops, s,
                          "to770.io", 0x40);
    memory_region_add_subregion(sys, 0xe7c0, &s->io_mr);

    memory_region_init_ram_ptr(&s->timer_rom_mr, NULL, "to770.timer-rom",
                               sizeof(s->timer_rom), s->timer_rom);
    memory_region_add_subregion(sys, 0xe800, &s->timer_rom_mr);

    memory_region_init_ram_ptr(&s->monitor_mr, NULL, "to770.monitor",
                               sizeof(s->monitor), s->monitor);
    memory_region_add_subregion(sys, 0xf000, &s->monitor_mr);

    s->pia[0].ddra = s->pia[0].ddrb = 0x00;
    s->pia[1].ddra = s->pia[1].ddrb = 0x00;
    s->pia[0].porta_in = to770_pia0_porta_in;
    s->pia[0].opaque = s;
    s->pia[1].porta_in = to770_pia1_porta_in;
    s->pia[1].portb_in = to770_pia1_portb_in;
    s->pia[1].opaque = s;
    s->bank = 0;

    if (machine->kernel_filename) {
        gchar *data = NULL;
        gsize size = 0;

        if (!g_file_get_contents(machine->kernel_filename, &data, &size,
                                 NULL)) {
            error_report("to770: cannot open cartridge '%s'",
                         machine->kernel_filename);
            exit(1);
        }
        if (size == 0 || size > sizeof(s->cart_rom)) {
            error_report("to770: cartridge '%s' is %zu bytes, expected 1-64K",
                         machine->kernel_filename, (size_t)size);
            exit(1);
        }
        memset(s->cart_rom, 0xff, sizeof(s->cart_rom));
        memcpy(s->cart_rom, data, size);
        s->cart_nbanks = (size + 0x3fff) / 0x4000;
        s->cart_is_rom = 1;
        g_free(data);
    }
    if (machine->firmware) {
        load_monitor_rom(s, machine->firmware);
    }

    {
        const char *image = getenv("TO770_IMAGE");
        if (image) {
            FILE *f = fopen(image, "rb");
            uint8_t *buf = g_malloc0(0x10000);
            if (!f || fread(buf, 1, 0x10000, f) != 0x10000) {
                error_report("to770: cannot load 64K image '%s'", image);
                exit(1);
            }
            fclose(f);
            /* The cart window decodes writes as bank selects, so load the
             * low 16 KB straight into bank 0 and the rest through the bus. */
            memcpy(s->cart_rom, buf, 0x4000);
            s->cart_nbanks = 1;
            s->cart_bank = 0;
            s->cart_is_rom = 0;
            address_space_write(&address_space_memory, 0x4000,
                                MEMTXATTRS_UNSPECIFIED, buf + 0x4000, 0xc000);
            /* The flat image also wrote zeroes into the 6846 timer
             * registers; restore the reset timer state (the reference
             * machine does not model the timer). */
            s->mc.tcr = 0x01;
            s->mc.latch = 0xffff;
            s->mc.preset = 0xffff;
            s->mc.csr = 0;
            s->mc.started = 0;
            s->mc.target_cycles = 0;
            g_free(buf);
        }
        image = getenv("TO770_VRAM_IMAGE");
        if (image) {
            uint8_t buf[0x4000];
            FILE *f = fopen(image, "rb");
            if (!f || fread(buf, 1, sizeof(buf), f) != sizeof(buf)) {
                error_report("to770: cannot load 16K vram image '%s'", image);
                exit(1);
            }
            fclose(f);
            if (s->bank_mode) {
                memcpy(s->banks[0], buf, 0x2000);
                memcpy(s->banks[1], buf + 0x2000, 0x2000);
            } else {
                memcpy(s->vram, buf, sizeof(buf));
            }
        }
    }

    {
        const char *run = getenv("TO770_RUN");
        uint32_t entry = 0;
        int have_entry = 0;

        if (run && run[0]) {
            entry = to770_load_program(s, run);
            have_entry = 1;
        }

        if (!getenv("TO770_ENTRY") && have_entry) {
            char buf[16];

            snprintf(buf, sizeof(buf), "%u", entry);
            g_setenv("TO770_ENTRY", buf, 1);
        }
        s->run_entry = have_entry ? entry : 0;
    }

    if (to770_frame_dir[0]) {
        cpu6809_test_dump = to770_dump_frame;
    }
    if (getenv("TO770_VRAM_DUMP")) {
        cpu6809_test_exit = to770_dump_on_exit;
    }

    {
        CPUState *cs = cpu_create(machine->cpu_type);
        CPU6809State *env = cpu_env(cs);
        s->cpu = cs;
        s->cpu_irq = qdev_get_gpio_in(DEVICE(cs), 0);
        const char *v;

        if ((v = getenv("TO770_ENTRY"))) env->pc = strtoul(v, NULL, 0) & 0xffff;
        if ((v = getenv("TO770_DP"))) env->dp = strtoul(v, NULL, 0) & 0xff;
        if ((v = getenv("TO770_CC"))) env->cc = strtoul(v, NULL, 0) & 0xff;
        if ((v = getenv("TO770_S"))) env->s = strtoul(v, NULL, 0) & 0xffff;
        if ((v = getenv("TO770_X"))) env->x = strtoul(v, NULL, 0) & 0xffff;
        if ((v = getenv("TO770_Y"))) env->y = strtoul(v, NULL, 0) & 0xffff;
        if ((v = getenv("TO770_U"))) env->u = strtoul(v, NULL, 0) & 0xffff;
        if ((v = getenv("TO770_A"))) env->a = strtoul(v, NULL, 0) & 0xff;
        if ((v = getenv("TO770_B"))) env->b = strtoul(v, NULL, 0) & 0xff;

        /* Run the monitor's power-on init first, then jump to the program:
         * the monitor fills its zero page (keyboard table pointer, PIA
         * setup, vectors), exactly like the cassette loader does. */
        if (s->run_entry && g_strcmp0(getenv("TO770_BOOT"), "monitor") == 0) {
            uint8_t vec[2];

            address_space_read(&address_space_memory, 0xfffe,
                               MEMTXATTRS_UNSPECIFIED, vec, 2);
            env->pc = ((uint32_t)vec[0] << 8) | vec[1];
            cpu6809_stop_pc = 0xfa72;   /* monitor menu loop */
            cpu6809_jump_pc = s->run_entry;
        }
    }

    to770_keys_init(s);
    to770_cassette_init(s);
    to770_register_powerdown();

    s->video = to770_video_create(s);
    thomson_vmstate_register(s);
}

static void to770_class_init(MachineClass *mc)
{
    mc->desc = "Thomson TO7/70 (M1 skeleton)";
    mc->init = to770_init;
    mc->default_cpu_type = TYPE_M6809_CPU;
    mc->default_ram_size = 0;
    mc->max_cpus = 1;
    mc->no_serial = 1;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
}

DEFINE_MACHINE_EXTENDED("to770", MACHINE, To770State,
                        to770_class_init, false, NULL)
