/*
 * Thomson 8-bit machines: VMState save/restore.
 *
 * The machines are plain MachineState subclasses with non-qdev devices and
 * timers, so one custom VMStateInfo field serializes the mutable state as a
 * versioned blob.  The CPU target has its own VMStateDescription; the QEMU
 * core (memory, icount, timers) and this blob together form a snapshot.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "migration/vmstate.h"
#include "migration/qemu-file-types.h"
#include "qemu/timer.h"
#include "to770.h"

#define PV8(x)   qemu_put_byte(f, (uint8_t)(x))
#define PG8(x)   do { (x) = qemu_get_byte(f); } while (0)
#define PV32(x)  qemu_put_be32(f, (uint32_t)(x))
#define PG32(x)  do { (x) = (int32_t)qemu_get_be32(f); } while (0)
#define PVU32(x) qemu_put_be32(f, (uint32_t)(x))
#define PGU32(x) do { (x) = qemu_get_be32(f); } while (0)
#define PV64(x)  qemu_put_be64(f, (uint64_t)(x))
#define PG64(x)  do { (x) = (int64_t)qemu_get_be64(f); } while (0)

static void put_buf(QEMUFile *f, const void *p, size_t n)
{
    qemu_put_buffer(f, (const uint8_t *)p, n);
}

static void get_buf(QEMUFile *f, void *p, size_t n)
{
    qemu_get_buffer(f, (uint8_t *)p, n);
}

static void put_timer(QEMUFile *f, QEMUTimer *t)
{
    if (t) {
        qemu_put_byte(f, 1);
        timer_put(f, t);
    } else {
        qemu_put_byte(f, 0);
    }
}

static void get_timer(QEMUFile *f, QEMUTimer *t)
{
    uint8_t has = qemu_get_byte(f);

    if (!has) {
        return;
    }
    if (t) {
        timer_get(f, t);
    } else {
        (void)qemu_get_be64(f);
    }
}

static void put_ram(QEMUFile *f, To770State *s)
{
    uint8_t has = s->ram != NULL;

    qemu_put_byte(f, has);
    if (!has) {
        return;
    }
    PVU32(s->ram_size);
    put_buf(f, s->ram, s->ram_size);
}

static void get_ram(QEMUFile *f, To770State *s)
{
    uint8_t has = qemu_get_byte(f);
    uint32_t size;

    if (!has) {
        return;
    }
    size = qemu_get_be32(f);
    if (!s->ram || s->ram_size != size) {
        g_free(s->ram);
        s->ram = g_malloc0(size);
    }
    s->ram_size = size;
    get_buf(f, s->ram, size);
}

static void put_soft_rom(QEMUFile *f, To770State *s)
{
    size_t size = 0;

    if (s->soft_rom) {
        size = s->is_mo5 ? 0x4000 : 0x10000;
    }
    PVU32(size);
    if (size) {
        put_buf(f, s->soft_rom, size);
    }
}

static void get_soft_rom(QEMUFile *f, To770State *s)
{
    uint32_t size = qemu_get_be32(f);

    if (!size) {
        return;
    }
    if (!s->soft_rom) {
        s->soft_rom = g_malloc0(size);
    }
    get_buf(f, s->soft_rom, size);
}

static void put_mo5_ext(QEMUFile *f, To770State *s)
{
    qemu_put_byte(f, s->mo5_ext_rom != NULL);
    if (s->mo5_ext_rom) {
        put_buf(f, s->mo5_ext_rom, 0x800);
    }
}

static void get_mo5_ext(QEMUFile *f, To770State *s)
{
    uint8_t has = qemu_get_byte(f);

    if (!has) {
        return;
    }
    if (!s->mo5_ext_rom) {
        s->mo5_ext_rom = g_malloc0(0x800);
    }
    get_buf(f, s->mo5_ext_rom, 0x800);
}

static void save_machine_state(To770State *s, QEMUFile *f)
{
    int i;

    /* Machine kind and common RAM/ROM. */
    PV32(s->is_to8); PV32(s->is_mo5); PV32(s->is_mo6);
    PV32(s->is_pro128); PV32(s->to9_kbd); PV32(s->video_is_mo);
    PVU32(s->cart_nbanks); PVU32(s->cart_bank); PV32(s->cart_is_rom);
    PV32(s->bank_mode);
    put_buf(f, s->cart_rom, sizeof(s->cart_rom));
    put_buf(f, s->vram, sizeof(s->vram));
    put_buf(f, s->banks, sizeof(s->banks));
    put_buf(f, s->base_ram, sizeof(s->base_ram));
    put_buf(f, s->bank_ram, sizeof(s->bank_ram));
    put_buf(f, s->timer_rom, sizeof(s->timer_rom));
    put_buf(f, s->monitor, sizeof(s->monitor));
    put_ram(f, s);
    put_soft_rom(f, s);
    put_buf(f, s->bios, s->bios ? 0x4000 : 0);
    qemu_put_byte(f, s->bios != NULL);

    /* PIA pair. */
    for (i = 0; i < 2; i++) {
        Pia6821 *p = &s->pia[i];
        PV8(p->ora); PV8(p->ddra); PV8(p->cra);
        PV8(p->orb); PV8(p->ddrb); PV8(p->crb);
        PV8(p->cb1_level); PV8(p->ca2_level);
    }

    /* MC6846 timer/port. */
    PV8(s->mc.csr); PV8(s->mc.pcr); PV8(s->mc.ddr); PV8(s->mc.pdr);
    PV8(s->mc.tcr); PV8(s->mc.tmsb);
    PV32(s->mc.latch); PV32(s->mc.preset); PV32(s->mc.target_cycles);
    PV32(s->mc.started);
    PV8(s->mc.csr0_pending); PV8(s->mc.csr1_pending); PV8(s->mc.cp1);

    /* THM-FC-1 FDC (TO8D). */
    PV8(s->fdc.cmd0); PV8(s->fdc.cmd1); PV8(s->fdc.cmd2);
    PV8(s->fdc.stat0); PV8(s->fdc.data); PV8(s->fdc.clk);
    PV8(s->fdc.sect); PV8(s->fdc.trck); PV8(s->fdc.cell);
    PV32(s->fdc.state); PV32(s->fdc.cyl); PV32(s->fdc.dir);
    PV32(s->fdc.stp); PV32(s->fdc.motor);
    PV64(s->fdc.image_size); PV32(s->fdc.tracks); PV32(s->fdc.sides);
    PV32(s->fdc.spt); PV32(s->fdc.sector_size);
    put_buf(f, s->fdc.buf, sizeof(s->fdc.buf));
    PV32(s->fdc.buflen); PV32(s->fdc.bufpos);

    /* CD 90-640 + WD1770 (MO5/MO6). */
    PV32(s->fdc640.present);
    for (i = 0; i < 2; i++) {
        PV64(s->fdc640.size[i]);
        PV32(s->fdc640.tracks[i]);
        PV32(s->fdc640.sides[i]);
    }
    PV8(s->fdc640.ctrl); PV8(s->fdc640.err); PV8(s->fdc640.track);
    PV8(s->fdc640.sector); PV8(s->fdc640.data);
    PV32(s->fdc640.status_type1); PV32(s->fdc640.busy);
    PV32(s->fdc640.drq); PV32(s->fdc640.state);
    put_buf(f, s->fdc640.buf, sizeof(s->fdc640.buf));
    PV32(s->fdc640.bufpos); PV32(s->fdc640.wpos);
    PV64(s->fdc640.woff); PV32(s->fdc640.drive); PV32(s->fdc640.side);
    PV32(s->fdc640.dden); PV32(s->fdc640.last_dir);

    /* SDDRIVE / SDMOTO controller. */
    PV32(s->sdd.present); PV32(s->sdd.selected); PV32(s->sdd.log);
    put_buf(f, s->sdd.eeprom, sizeof(s->sdd.eeprom));
    PVU32(s->sdd.card_blocks);
    PV64(s->sdd.card_size);
    qemu_put_byte(f, s->sdd.card != NULL);
    if (s->sdd.card) {
        put_buf(f, s->sdd.card, s->sdd.card_size);
    }
    PV8(s->sdd.in_byte); PV32(s->sdd.in_bits);
    PV8(s->sdd.out_byte); PV32(s->sdd.out_bits);
    put_buf(f, s->sdd.outq, sizeof(s->sdd.outq));
    PVU32(s->sdd.out_head); PVU32(s->sdd.out_count);
    PV32(s->sdd.state); PV64(s->sdd.cmd_sr); PV32(s->sdd.cmd_bits);
    PV32(s->sdd.multi); PVU32(s->sdd.multi_block);
    PV32(s->sdd.force); PV32(s->sdd.trace); PV32(s->sdd.trace_count);
    PV32(s->sdd.wstate); PV32(s->sdd.wcount); PVU32(s->sdd.wblock);
    put_buf(f, s->sdd.wbuf, sizeof(s->sdd.wbuf));

    PV32(s->sdmoto_present); PV32(s->sdmoto_sck); PV32(s->sdmoto_miso);
    PV32(s->pia_irq_level); PV32(s->mc_irq_level);
    PV64(s->last_50hz_frame);
    put_buf(f, s->ga, sizeof(s->ga));
    PV8(s->bank);
    PV64(s->dump_target_cycles);
    put_timer(f, s->dump_timer);

    /* Keyboard, joystick and audio. */
    put_buf(f, s->keys, sizeof(s->keys));
    PV8(s->joy_dirs); PV8(s->joy_buttons);
    PV32(s->buzzer_level); PV64(s->buzzer_toggle_ns);
    PV32(s->buzzer_half_samples); PV32(s->buzzer_phase);
    PV32(s->buzzer_out);
    PV32(s->dac_level); PV32(s->dac_filt);

    PV32(s->key_event_count); PV32(s->key_event_next);
    for (i = 0; i < s->key_event_count && i < TO770_MAX_KEY_EVENTS; i++) {
        To770KeyEvent *e = &s->key_events[i];
        PV64(e->at_ns); PV64(e->at_cycles); PV32(e->code);
        PV8(e->down); PV8(e->joy_only); PV8(e->by_hash); PV64(e->hash);
    }
    PV64(s->frame_hash); PV64(s->hash_hold_frame);
    PV32(s->hash_held); PV32(s->hash_hold); PV32(s->key_idle_ticks);
    put_timer(f, s->key_timer);
    PV32(s->auto_static); PV32(s->auto_hold);
    PV32(s->auto_cooldown); PV32(s->auto_phase);

    /* MO5 / MO6 bank state. */
    PV8(s->mo5_vram_page); PV8(s->mo5_border); PV8(s->mo5_ext);
    PV8(s->mo5_keynum);
    put_buf(f, s->mo5_keys, sizeof(s->mo5_keys));
    put_mo5_ext(f, s);
    PV8(s->mo6_data_vpage); PV8(s->mo6_bios_bank);
    PV8(s->mo5_reg_cart);
    put_buf(f, s->mo6_keys, sizeof(s->mo6_keys));
    PV32(s->mo6_cart_ro);

    /* TO8 / TO8D / TO9+ / MO6 / PC128 state. */
    if (s->is_to8) {
        PVU32(s->cart_vpage); PVU32(s->data_vpage);
        PV8(s->reg_sys1); PV8(s->reg_sys2); PV8(s->reg_ram);
        PV8(s->reg_cart); PV8(s->to8_bios_bank); PV8(s->to8_soft_select);
        PV8(s->to8_video_page); PV8(s->to8_page); PV8(s->to8_soft_bank);
        PV8(s->video_mode); PV8(s->border_col);
        put_buf(f, s->palette, sizeof(s->palette));
        PV64(s->log_frame); PV64(s->published_frame); PV32(s->vchg_count);
        put_buf(f, s->vchg_line, sizeof(s->vchg_line));
        put_buf(f, s->vchg_kind, sizeof(s->vchg_kind));
        put_buf(f, s->vchg_idx, sizeof(s->vchg_idx));
        put_buf(f, s->vchg_x, sizeof(s->vchg_x));
        put_buf(f, s->vchg_val, sizeof(s->vchg_val));
        PV32(s->rw_count); PV64(s->rw_frame);
        put_buf(f, s->rw_line, sizeof(s->rw_line));
        put_buf(f, s->rw_x, sizeof(s->rw_x));
        put_buf(f, s->rw_addr, sizeof(s->rw_addr));
        put_buf(f, s->rw_old, sizeof(s->rw_old));
        put_buf(f, s->rw_new, sizeof(s->rw_new));
        put_buf(f, s->frame_pal, sizeof(s->frame_pal));
        PV8(s->frame_mode); PV8(s->frame_page); PV8(s->frame_border);
        put_buf(f, s->line_pal, sizeof(s->line_pal));
        put_buf(f, s->line_gpal, sizeof(s->line_gpal));
        put_buf(f, s->line_mode, sizeof(s->line_mode));
        put_buf(f, s->line_page, sizeof(s->line_page));
        put_buf(f, s->line_border, sizeof(s->line_border));
        PV8(s->pal_idx);
        put_buf(f, s->pal_data, sizeof(s->pal_data));
        PV32(s->vblank_phase);
        put_buf(f, s->kbd_matrix, sizeof(s->kbd_matrix));
        PV32(s->kbd_ack); PV32(s->kbd_caps); PV32(s->kbd_step);
        PV32(s->kbd_data); PV32(s->kbd_last_key);
        PV32(s->kbd_key_count);
        PV64(s->kbd_signal_ns); PV64(s->kbd_insn_ns);
        put_timer(f, s->kbd_timer);

        PV8(s->k9_status); PV8(s->k9_ctrl); PV8(s->k9_in);
        PV32(s->k9_parity); PV32(s->k9_intr); PV32(s->k9_overrun);
        PV32(s->k9_caps); PV32(s->k9_pad); PV32(s->k9_periph);
        PV32(s->k9_byte_count); PV32(s->k9_last_key);
        PV32(s->k9_key_count); PV32(s->k9_irq_level);
        put_timer(f, s->k9_timer);
    }

    /* Cassette player cursor (the image stream itself is immutable). */
    qemu_put_byte(f, s->cass != NULL);
    if (s->cass) {
        To770Cassette *c = s->cass;
        PV64(c->bit_ns); PV64(c->pos_ns); PV64(c->start_cycle);
        PV64(c->last_ns); PV32(c->motor); PV32(c->started);
        PV32(c->dense); PV32(c->motor_line); PV32(c->nrz);
        PV32(c->per_read); PV32(c->fast); PV32(c->trap_pc);
        PV32(c->trap_var); PV64(c->raw_pos); PV32(c->dcmoto_patch);
        PV64(c->size);
    }
}

static void load_machine_state(To770State *s, QEMUFile *f)
{
    int i;

    PG32(s->is_to8); PG32(s->is_mo5); PG32(s->is_mo6);
    PG32(s->is_pro128); PG32(s->to9_kbd); PG32(s->video_is_mo);
    PGU32(s->cart_nbanks); PGU32(s->cart_bank); PG32(s->cart_is_rom);
    PG32(s->bank_mode);
    get_buf(f, s->cart_rom, sizeof(s->cart_rom));
    get_buf(f, s->vram, sizeof(s->vram));
    get_buf(f, s->banks, sizeof(s->banks));
    get_buf(f, s->base_ram, sizeof(s->base_ram));
    get_buf(f, s->bank_ram, sizeof(s->bank_ram));
    get_buf(f, s->timer_rom, sizeof(s->timer_rom));
    get_buf(f, s->monitor, sizeof(s->monitor));
    get_ram(f, s);
    get_soft_rom(f, s);
    get_buf(f, s->bios, s->bios ? 0x4000 : 0);
    qemu_get_byte(f);           /* bios presence marker */

    for (i = 0; i < 2; i++) {
        Pia6821 *p = &s->pia[i];
        PG8(p->ora); PG8(p->ddra); PG8(p->cra);
        PG8(p->orb); PG8(p->ddrb); PG8(p->crb);
        PG8(p->cb1_level); PG8(p->ca2_level);
    }

    PG8(s->mc.csr); PG8(s->mc.pcr); PG8(s->mc.ddr); PG8(s->mc.pdr);
    PG8(s->mc.tcr); PG8(s->mc.tmsb);
    PG32(s->mc.latch); PG32(s->mc.preset); PG32(s->mc.target_cycles);
    PG32(s->mc.started);
    PG8(s->mc.csr0_pending); PG8(s->mc.csr1_pending); PG8(s->mc.cp1);

    PG8(s->fdc.cmd0); PG8(s->fdc.cmd1); PG8(s->fdc.cmd2);
    PG8(s->fdc.stat0); PG8(s->fdc.data); PG8(s->fdc.clk);
    PG8(s->fdc.sect); PG8(s->fdc.trck); PG8(s->fdc.cell);
    PG32(s->fdc.state); PG32(s->fdc.cyl); PG32(s->fdc.dir);
    PG32(s->fdc.stp); PG32(s->fdc.motor);
    PG64(s->fdc.image_size); PG32(s->fdc.tracks); PG32(s->fdc.sides);
    PG32(s->fdc.spt); PG32(s->fdc.sector_size);
    get_buf(f, s->fdc.buf, sizeof(s->fdc.buf));
    PG32(s->fdc.buflen); PG32(s->fdc.bufpos);

    PG32(s->fdc640.present);
    for (i = 0; i < 2; i++) {
        PG64(s->fdc640.size[i]);
        PG32(s->fdc640.tracks[i]);
        PG32(s->fdc640.sides[i]);
    }
    PG8(s->fdc640.ctrl); PG8(s->fdc640.err); PG8(s->fdc640.track);
    PG8(s->fdc640.sector); PG8(s->fdc640.data);
    PG32(s->fdc640.status_type1); PG32(s->fdc640.busy);
    PG32(s->fdc640.drq); PG32(s->fdc640.state);
    get_buf(f, s->fdc640.buf, sizeof(s->fdc640.buf));
    PG32(s->fdc640.bufpos); PG32(s->fdc640.wpos);
    PG64(s->fdc640.woff); PG32(s->fdc640.drive); PG32(s->fdc640.side);
    PG32(s->fdc640.dden); PG32(s->fdc640.last_dir);

    PG32(s->sdd.present); PG32(s->sdd.selected); PG32(s->sdd.log);
    get_buf(f, s->sdd.eeprom, sizeof(s->sdd.eeprom));
    PGU32(s->sdd.card_blocks);
    PG64(s->sdd.card_size);
    {
        uint8_t has_card = qemu_get_byte(f);

        if (has_card) {
            if (!s->sdd.card || s->sdd.card_size != (size_t)0) {
                /* rebuilt below with the saved size */
            }
            g_free(s->sdd.card);
            s->sdd.card = g_malloc(s->sdd.card_size ? s->sdd.card_size : 1);
            get_buf(f, s->sdd.card, s->sdd.card_size);
        } else {
            g_free(s->sdd.card);
            s->sdd.card = NULL;
            s->sdd.card_size = 0;
        }
    }
    PG8(s->sdd.in_byte); PG32(s->sdd.in_bits);
    PG8(s->sdd.out_byte); PG32(s->sdd.out_bits);
    get_buf(f, s->sdd.outq, sizeof(s->sdd.outq));
    PGU32(s->sdd.out_head); PGU32(s->sdd.out_count);
    PG32(s->sdd.state); PG64(s->sdd.cmd_sr); PG32(s->sdd.cmd_bits);
    PG32(s->sdd.multi); PGU32(s->sdd.multi_block);
    PG32(s->sdd.force); PG32(s->sdd.trace); PG32(s->sdd.trace_count);
    PG32(s->sdd.wstate); PG32(s->sdd.wcount); PGU32(s->sdd.wblock);
    get_buf(f, s->sdd.wbuf, sizeof(s->sdd.wbuf));

    PG32(s->sdmoto_present); PG32(s->sdmoto_sck); PG32(s->sdmoto_miso);
    PG32(s->pia_irq_level); PG32(s->mc_irq_level);
    PG64(s->last_50hz_frame);
    get_buf(f, s->ga, sizeof(s->ga));
    PG8(s->bank);
    PG64(s->dump_target_cycles);
    get_timer(f, s->dump_timer);

    get_buf(f, s->keys, sizeof(s->keys));
    PG8(s->joy_dirs); PG8(s->joy_buttons);
    PG32(s->buzzer_level); PG64(s->buzzer_toggle_ns);
    PG32(s->buzzer_half_samples); PG32(s->buzzer_phase);
    PG32(s->buzzer_out);
    PG32(s->dac_level); PG32(s->dac_filt);
    to770_dac_reset(s);

    PG32(s->key_event_count);
    if (s->key_event_count < 0 || s->key_event_count > TO770_MAX_KEY_EVENTS) {
        s->key_event_count = 0;
    }
    PG32(s->key_event_next);
    for (i = 0; i < s->key_event_count; i++) {
        To770KeyEvent *e = &s->key_events[i];
        PG64(e->at_ns); PG64(e->at_cycles); PG32(e->code);
        PG8(e->down); PG8(e->joy_only); PG8(e->by_hash); PG64(e->hash);
    }
    PG64(s->frame_hash); PG64(s->hash_hold_frame);
    PG32(s->hash_held); PG32(s->hash_hold); PG32(s->key_idle_ticks);
    get_timer(f, s->key_timer);
    PG32(s->auto_static); PG32(s->auto_hold);
    PG32(s->auto_cooldown); PG32(s->auto_phase);

    PG8(s->mo5_vram_page); PG8(s->mo5_border); PG8(s->mo5_ext);
    PG8(s->mo5_keynum);
    get_buf(f, s->mo5_keys, sizeof(s->mo5_keys));
    get_mo5_ext(f, s);
    PG8(s->mo6_data_vpage); PG8(s->mo6_bios_bank);
    PG8(s->mo5_reg_cart);
    get_buf(f, s->mo6_keys, sizeof(s->mo6_keys));
    PG32(s->mo6_cart_ro);

    if (s->is_to8) {
        PGU32(s->cart_vpage); PGU32(s->data_vpage);
        PG8(s->reg_sys1); PG8(s->reg_sys2); PG8(s->reg_ram);
        PG8(s->reg_cart); PG8(s->to8_bios_bank); PG8(s->to8_soft_select);
        PG8(s->to8_video_page); PG8(s->to8_page); PG8(s->to8_soft_bank);
        PG8(s->video_mode); PG8(s->border_col);
        get_buf(f, s->palette, sizeof(s->palette));
        PG64(s->log_frame); PG64(s->published_frame); PG32(s->vchg_count);
        get_buf(f, s->vchg_line, sizeof(s->vchg_line));
        get_buf(f, s->vchg_kind, sizeof(s->vchg_kind));
        get_buf(f, s->vchg_idx, sizeof(s->vchg_idx));
        get_buf(f, s->vchg_x, sizeof(s->vchg_x));
        get_buf(f, s->vchg_val, sizeof(s->vchg_val));
        PG32(s->rw_count); PG64(s->rw_frame);
        get_buf(f, s->rw_line, sizeof(s->rw_line));
        get_buf(f, s->rw_x, sizeof(s->rw_x));
        get_buf(f, s->rw_addr, sizeof(s->rw_addr));
        get_buf(f, s->rw_old, sizeof(s->rw_old));
        get_buf(f, s->rw_new, sizeof(s->rw_new));
        get_buf(f, s->frame_pal, sizeof(s->frame_pal));
        PG8(s->frame_mode); PG8(s->frame_page); PG8(s->frame_border);
        get_buf(f, s->line_pal, sizeof(s->line_pal));
        get_buf(f, s->line_gpal, sizeof(s->line_gpal));
        get_buf(f, s->line_mode, sizeof(s->line_mode));
        get_buf(f, s->line_page, sizeof(s->line_page));
        get_buf(f, s->line_border, sizeof(s->line_border));
        PG8(s->pal_idx);
        get_buf(f, s->pal_data, sizeof(s->pal_data));
        PG32(s->vblank_phase);
        get_buf(f, s->kbd_matrix, sizeof(s->kbd_matrix));
        PG32(s->kbd_ack); PG32(s->kbd_caps); PG32(s->kbd_step);
        PG32(s->kbd_data); PG32(s->kbd_last_key);
        PG32(s->kbd_key_count);
        PG64(s->kbd_signal_ns); PG64(s->kbd_insn_ns);
        get_timer(f, s->kbd_timer);

        PG8(s->k9_status); PG8(s->k9_ctrl); PG8(s->k9_in);
        PG32(s->k9_parity); PG32(s->k9_intr); PG32(s->k9_overrun);
        PG32(s->k9_caps); PG32(s->k9_pad); PG32(s->k9_periph);
        PG32(s->k9_byte_count); PG32(s->k9_last_key);
        PG32(s->k9_key_count); PG32(s->k9_irq_level);
        get_timer(f, s->k9_timer);
    }

    {
        uint8_t has_cass = qemu_get_byte(f);

        if (has_cass && s->cass) {
            To770Cassette *c = s->cass;
            PG64(c->bit_ns); PG64(c->pos_ns); PG64(c->start_cycle);
            PG64(c->last_ns); PG32(c->motor); PG32(c->started);
            PG32(c->dense); PG32(c->motor_line); PG32(c->nrz);
            PG32(c->per_read); PG32(c->fast); PG32(c->trap_pc);
            PG32(c->trap_var); PG64(c->raw_pos); PG32(c->dcmoto_patch);
            PG64(c->size);
        } else if (has_cass) {
            /* No tape object in this process: skip in the same order. */
            int64_t dummy64;
            int32_t dummy32;
            int k;
            for (k = 0; k < 6; k++) { PG64(dummy64); }
            for (k = 0; k < 4; k++) { PG32(dummy32); }
            for (k = 0; k < 8; k++) { PG32(dummy32); }
            PG64(dummy64); PG32(dummy32);
            (void)dummy64;
            (void)dummy32;
        }
    }

    /* Recompute bank pointers and IRQ levels after restoring registers. */
    if (s->is_to8) {
        to8_banks_update(s);
    } else if (s->is_mo6) {
        mo6_banks_update(s);
    }
    to770_update_irq(s);
}

static bool vms_thomson_save(QEMUFile *f, void *pv, size_t size,
                             const VMStateField *field, JSONWriter *vmdesc,
                             Error **errp)
{
    To770State *s = container_of(pv, To770State, vmstate_anchor);

    save_machine_state(s, f);
    to770_video_vmstate_save(s, f);
    return true;
}

static bool vms_thomson_load(QEMUFile *f, void *pv, size_t size,
                             const VMStateField *field, Error **errp)
{
    To770State *s = container_of(pv, To770State, vmstate_anchor);

    load_machine_state(s, f);
    to770_video_vmstate_load(s, f);
    return true;
}

static const VMStateInfo vmstate_info_thomson = {
    .name = "thomson-machine",
    .save = vms_thomson_save,
    .load = vms_thomson_load,
};

static const VMStateField vmstate_thomson_fields[] = {
    VMSTATE_SINGLE(vmstate_anchor, To770State, 0, vmstate_info_thomson, uint8_t),
    VMSTATE_END_OF_LIST()
};

static const VMStateDescription vmstate_thomson = {
    .name = "thomson-machine",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = vmstate_thomson_fields,
};

void thomson_vmstate_register(To770State *s)
{
    vmstate_register(NULL, 0, &vmstate_thomson, s);
}
