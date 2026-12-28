/*
 * Thomson TO7/70: Motorola MC6846 timer, parallel port, 1-bit buzzer.
 *
 * Register and counter semantics follow MAME's mc6846_device (BSD-3).
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/audio.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/irq.h"
#include "cpu.h"
#include "to770.h"

static unsigned mc6846_factor(Mc6846 *m)
{
    return (m->tcr & 0x04) ? 8 : 1;
}

static void mc6846_update_irq(To770State *s)
{
    Mc6846 *m = &s->mc;
    bool cif = ((m->csr & 0x01) && (m->tcr & 0x40)) ||
               ((m->csr & 0x02) && (m->pcr & 0x01)) ||
               ((m->csr & 0x04) && (m->pcr & 0x08) && !(m->pcr & 0x20));

    m->csr = (m->csr & ~0x80) | (cif ? 0x80 : 0);
    s->mc_irq_level = cif ? 1 : 0;
    to770_update_irq(s);
}

static uint16_t mc6846_counter(To770State *s)
{
    Mc6846 *m = &s->mc;
    int32_t remain;

    if (!m->started || !s->cpu) {
        return m->preset;
    }
    /* The timer is clocked by the CPU E clock: count in CPU cycles (1 MHz
     * in the guest cycle counter), not QEMU virtual nanoseconds.  The
     * raster also runs from the cycle counter, so a 50 Hz timer synced to
     * a screen line stays on that line even when the icount instruction
     * mix changes. */
    remain = (int32_t)(m->target_cycles - cpu_env(s->cpu)->cycles);
    if (remain < 0) {
        remain = 0;
    }
    remain /= mc6846_factor(m);
    return remain > 0xffff ? 0xffff : (uint16_t)remain;
}

static void mc6846_arm(To770State *s)
{
    Mc6846 *m = &s->mc;
    uint32_t now = s->cpu ? cpu_env(s->cpu)->cycles : 0;

    m->target_cycles = now +
                       mc6846_factor(m) * (uint32_t)(m->preset + 1);
}

static void to770_mc6846_expire(To770State *s)
{
    THOMSON_ENV_FLAG(dbg_mc, "TO770_MC_DEBUG");
    Mc6846 *m = &s->mc;
    unsigned mode = m->tcr & 0x38;

    m->preset = m->latch;
    switch (mode) {
    case 0x00:
    case 0x10:
    case 0x20:
    case 0x30:
        break;
    default:
        /* Frequency/pulse comparison modes are not modelled. */
        m->started = 0;
        return;
    }
    if (m->started) {
        uint32_t period = mc6846_factor(m) * (uint32_t)(m->preset + 1);
        uint32_t now = s->cpu ? cpu_env(s->cpu)->cycles : m->target_cycles;

        /* Keep the period exact: expire late by at most one instruction,
         * then advance the target by whole periods. */
        m->target_cycles += period;
        while ((int32_t)(now - m->target_cycles) >= 0) {
            m->target_cycles += period;
        }
    }
    m->csr |= 0x01;
    mc6846_update_irq(s);
    if (dbg_mc) {
        fprintf(stderr, "mc expire csr=%02x tcr=%02x\n", m->csr, m->tcr);
    }
}

/* Called after every instruction: the MC6846 timer runs on the CPU E clock. */
static To770State *mc6846_owner;

static void to770_mc6846_cycle_check(CPU6809State *env)
{
    To770State *s = mc6846_owner;

    if (!s || !s->mc.started) {
        return;
    }
    if ((int32_t)(env->cycles - s->mc.target_cycles) >= 0) {
        to770_mc6846_expire(s);
    }
}

static void mc6846_launch(To770State *s)
{
    Mc6846 *m = &s->mc;
    unsigned mode = m->tcr & 0x38;

    if (mode != 0x00 && mode != 0x10 && mode != 0x20 && mode != 0x30) {
        m->started = 0;
        return;
    }
    m->started = 1;
    m->csr &= ~0x01;
    mc6846_arm(s);
    mc6846_update_irq(s);
}

#define TO770_AUDIO_RATE 44100
#define TO770_AUDIO_AMP  0x2000
/* No toggle for 50 ms: the note stopped, output silence. */
#define TO770_BUZZER_TIMEOUT_NS (50 * 1000 * 1000LL)
/* Fallback half period (1 kHz) until the first measured one. */
#define TO770_BUZZER_DEFAULT_HALF (TO770_AUDIO_RATE / 2000)

/*
 * The guest toggles PCR bit 3 with a delay loop; the period between two
 * toggles is the half period of the tone.  Sampling the level once per audio
 * buffer would alias it (a low rumble), so record the half period and
 * synthesise the square wave from it.
 */
void to770_buzzer_set(To770State *s, int level)
{
    int64_t now;

    if (level == s->buzzer_level) {
        return;
    }
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (s->buzzer_toggle_ns) {
        int64_t delta = now - s->buzzer_toggle_ns;
        int64_t half = delta * TO770_AUDIO_RATE / 1000000000LL;

        if (half >= 2 && half <= TO770_AUDIO_RATE / 20) {
            s->buzzer_half_samples = (int)half;
        }
    }
    s->buzzer_toggle_ns = now;
    s->buzzer_level = level;
}

static void to770_buzzer_callback(void *opaque, int free)
{
    To770State *s = opaque;
    int16_t buf[1024];

    if (!s->buzzer) {
        return;
    }
    while (free > 0) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        int active = s->buzzer_toggle_ns &&
                     (now - s->buzzer_toggle_ns) < TO770_BUZZER_TIMEOUT_NS;
        int half = s->buzzer_half_samples;
        int frames = MIN(free / 2, (int)ARRAY_SIZE(buf));
        int i;

        if (half < 2) {
            half = TO770_BUZZER_DEFAULT_HALF;
        }
        for (i = 0; i < frames; i++) {
            if (!active) {
                buf[i] = 0;
                continue;
            }
            if (s->buzzer_phase >= half) {
                s->buzzer_phase = 0;
                s->buzzer_out ^= 1;
            }
            buf[i] = s->buzzer_out ? TO770_AUDIO_AMP : -TO770_AUDIO_AMP;
            s->buzzer_phase++;
        }
        frames = audio_be_write(s->audio_be, s->buzzer, buf, frames * 2) / 2;
        if (frames <= 0) {
            break;
        }
        free -= frames * 2;
    }
}

/*
 * 6-bit DAC on PIA1 port B (PB0-PB5).  The guest writes a new value at the
 * sample rate (5.9 kHz for SDVideo, faster for some music routines).  The
 * audio callback runs once per host audio buffer (about 1 ms, 44 frames in
 * the WAV capture), so reading dac_level once per callback threw away the
 * oversampling and aliased the 5.9 kHz samples down to ~1 kHz (a rough
 * "loose contact" crackle).  Expand each guest write interval, in virtual
 * time, into 44.1 kHz frames of the held level; the callback drains that
 * ring and applies the one-pole low-pass.  32 is mid-scale, i.e. silence.
 */
#define TO770_DAC_RING    65536     /* 1.5 s at 44.1 kHz */
#define TO770_DAC_PREFILL 2048      /* 46 ms cushion before starting */
#define TO770_DAC_GAP_NS  (200 * 1000 * 1000LL)

static void dac_ring_clear_locked(To770State *s)
{
    s->dac_ring_head = 0;
    s->dac_ring_count = 0;
    s->dac_frac_ns = 0;
    s->dac_started = 0;
    s->dac_last_raw = 0;
}

void to770_dac_reset(To770State *s)
{
    if (!s || !s->dac_ring) {
        return;
    }
    qemu_mutex_lock(&s->dac_lock);
    dac_ring_clear_locked(s);
    s->dac_filt = 0;
    s->dac_last_ns = 0;
    qemu_mutex_unlock(&s->dac_lock);
}

static void dac_ring_push_locked(To770State *s, int16_t v)
{
    unsigned tail;

    if (s->dac_ring_count == TO770_DAC_RING) {
        /* Audio backend behind the guest clock: drop the oldest frame. */
        s->dac_ring_head = (s->dac_ring_head + 1) % TO770_DAC_RING;
        s->dac_ring_count--;
    }
    tail = (s->dac_ring_head + s->dac_ring_count) % TO770_DAC_RING;
    s->dac_ring[tail] = v;
    s->dac_ring_count++;
}

void to770_dac_set(To770State *s, int level)
{
    THOMSON_ENV_FLAG(dbg_dac, "TO770_DAC_DEBUG");

    if (!s) {
        return;
    }
    if (level < 0) {
        level = 0;
    }
    if (level > 63) {
        level = 63;
    }
    if (s->dac_ring) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        qemu_mutex_lock(&s->dac_lock);
        if (s->dac_last_ns == 0 || now < s->dac_last_ns ||
            now - s->dac_last_ns > TO770_DAC_GAP_NS) {
            dac_ring_clear_locked(s);
            s->dac_last_ns = now;
        } else {
            int64_t num = (now - s->dac_last_ns) * TO770_AUDIO_RATE +
                          s->dac_frac_ns;
            unsigned frames = num / 1000000000LL;
            int16_t raw = (int16_t)((s->dac_level - 32) * 512);
            unsigned i;

            s->dac_frac_ns = num % 1000000000LL;
            s->dac_last_ns = now;
            if (frames > TO770_DAC_RING) {
                frames = TO770_DAC_RING;
            }
            for (i = 0; i < frames; i++) {
                dac_ring_push_locked(s, raw);
            }
        }
        qemu_mutex_unlock(&s->dac_lock);
    }
    s->dac_level = level;
    if (dbg_dac) {
        static int n;

        if ((n++ % 5000) == 0) {
            fprintf(stderr, "dac level=%d writes=%d\n", level, n);
        }
    }
}

static void to770_dac_callback(void *opaque, int free)
{
    To770State *s = opaque;
    int16_t buf[1024];

    if (!s->dac || !s->dac_ring) {
        return;
    }
    while (free > 0) {
        int frames = MIN(free / 2, (int)ARRAY_SIZE(buf));
        int i;

        qemu_mutex_lock(&s->dac_lock);
        if (!s->dac_started && s->dac_ring_count >= TO770_DAC_PREFILL) {
            s->dac_started = 1;
        }
        for (i = 0; i < frames; i++) {
            int16_t raw = s->dac_last_raw;

            if (s->dac_started) {
                if (s->dac_ring_count > 0) {
                    raw = s->dac_ring[s->dac_ring_head];
                    s->dac_ring_head = (s->dac_ring_head + 1) %
                                       TO770_DAC_RING;
                    s->dac_ring_count--;
                    s->dac_last_raw = raw;
                } else {
                    /* Underrun: hold the last level and rebuild the
                     * cushion before consuming the ring again. */
                    s->dac_started = 0;
                }
            }
            s->dac_filt += ((int)raw - s->dac_filt) / 2;
            buf[i] = s->dac_filt;
        }
        qemu_mutex_unlock(&s->dac_lock);
        frames = audio_be_write(s->audio_be, s->dac, buf, frames * 2) / 2;
        if (frames <= 0) {
            break;
        }
        free -= frames * 2;
    }
}

static void to770_audio_init(To770State *s)
{
    struct audsettings as = {
        TO770_AUDIO_RATE, 1, AUDIO_FORMAT_S16, 0
    };
    Error *err = NULL;

    qemu_mutex_init(&s->dac_lock);
    if (!audio_be_check(&s->audio_be, &err)) {
        if (err) {
            error_report_err(err);
        }
        return;
    }
    s->buzzer = audio_be_open_out(s->audio_be, NULL, "to770-buzzer", s,
                                  to770_buzzer_callback, &as);
    if (s->buzzer) {
        audio_be_set_active_out(s->audio_be, s->buzzer, 1);
    }
    s->dac_level = 32;          /* mid-scale: silence */
    s->dac_filt = 0;
    s->dac_ring = g_new0(int16_t, TO770_DAC_RING);
    s->dac = audio_be_open_out(s->audio_be, NULL, "to770-dac", s,
                               to770_dac_callback, &as);
    if (s->dac) {
        audio_be_set_active_out(s->audio_be, s->dac, 1);
    }
}

void to770_mc6846_set_cp1(To770State *s, int level)
{
    THOMSON_ENV_FLAG(dbg_cp1, "TO770_CP1_DEBUG");
    Mc6846 *m = &s->mc;

    level = level != 0;
    if (level == m->cp1) {
        return;
    }
    m->cp1 = level;
    if (dbg_cp1) {
        fprintf(stderr, "cp1 %lldus %d pcr=%02x\n",
                (long long)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL)/1000),
                level, m->pcr);
    }
    if ((level && (m->pcr & 0x02)) || (!level && !(m->pcr & 0x02))) {
        m->csr |= 0x02;
        mc6846_update_irq(s);
    }
}

uint64_t to770_mc6846_read(To770State *s, hwaddr addr)
{
    THOMSON_ENV_FLAG(dbg_kbd, "TO770_KBD_DEBUG");
    Mc6846 *m = &s->mc;

    switch (addr) {
    case 0:  /* CSR */
    case 4:
        if (dbg_kbd) {
            CPU6809State *env = cpu_env(s->cpu);
            fprintf(stderr, "csr %lldus pc=%04x -> %02x pcr=%02x\n",
                    (long long)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL)/1000),
                    (unsigned)env->pc, m->csr, m->pcr);
        }
        m->csr0_pending = m->csr & 0x01;
        m->csr1_pending = m->csr & 0x02;
        return m->csr;
    case 1:  /* PCR */
        return m->pcr;
    case 2:  /* DDRC */
        return m->ddr;
    case 3:  /* PRC: the port pins, output latch mixed with the inputs */
    {
        uint8_t port = m->pdr;

        if (s->is_to8) {
            port = (m->pdr & m->ddr) | (to8_timer_port_in(s) & ~m->ddr);
        } else if (s->cass) {
            /* TO7/70: PRC bit 7 is the demodulated cassette input (MAME
             * to7_timer_port_in).  The other seven bits keep their latch. */
            if (to770_cassette_bit(s)) {
                port |= 0x80;
            } else {
                port &= ~0x80;
            }
        }
        if (!(m->pcr & 0x80)) {
            if (m->csr1_pending && (m->csr & 0x02)) {
                m->csr &= ~0x02;
                mc6846_update_irq(s);
            }
            m->csr1_pending = 0;
        }
        return port;
    }
    case 5:  /* TCR */
        return m->tcr;
    case 6: { /* counter high, clears the timer flag */
        uint16_t c = mc6846_counter(s);

        if (m->csr0_pending) {
            m->csr &= ~0x01;
            mc6846_update_irq(s);
        }
        m->csr0_pending = 0;
        return c >> 8;
    }
    default: { /* counter low */
        uint16_t c = mc6846_counter(s);

        if (m->csr0_pending) {
            m->csr &= ~0x01;
            mc6846_update_irq(s);
        }
        m->csr0_pending = 0;
        return c & 0xff;
    }
    }
}

void to770_mc6846_write(To770State *s, hwaddr addr, uint64_t value)
{
    THOMSON_ENV_FLAG(dbg_mc, "TO770_MC_DEBUG");
    Mc6846 *m = &s->mc;
    uint8_t v = value;

    if (dbg_mc) {
        fprintf(stderr, "mc w %d=%02x\n", (int)addr, v);
    }
    switch (addr) {
    case 0:  /* CSR is read-only */
    case 4:
        return;
    case 1:  /* PCR */
        m->pcr = v;
        /* The TO7/70 wires the 1-bit buzzer to the PCR-3 latch.  Both the
         * monitor and the games toggle it without setting the CP2 mode
         * bits, so follow the latch directly. */
        to770_buzzer_set(s, (m->pcr >> 3) & 1);
        if (v & 0x80) {         /* data reset */
            m->pdr = 0;
            m->ddr = 0;
            m->csr &= ~0x06;
            mc6846_update_irq(s);
        }
        return;
    case 2:  /* DDRC */
        if (!(m->pcr & 0x80)) {
            m->ddr = v;
        }
        return;
    case 3:  /* PRC */
        if (!(m->pcr & 0x80)) {
            m->pdr = v;
            if (s->is_to8) {
                to8_port_write(s, v & m->ddr);
            }
        }
        return;
    case 5:  /* TCR */
        m->tcr = v;
        if (v & 0x01) {         /* preset: stop */
            m->preset = m->latch;
            m->csr &= ~0x01;
            m->started = 0;
        } else if (!m->started) {
            mc6846_launch(s);
        }
        mc6846_update_irq(s);
        return;
    case 6:  /* high byte of the preset */
        m->tmsb = v;
        return;
    default: /* low byte: latch the preset */
        m->latch = ((uint16_t)m->tmsb << 8) | v;
        if ((m->tcr & 0x38) == 0) {
            m->preset = m->latch;
            m->csr &= ~0x01;
            mc6846_update_irq(s);
            if (!(m->tcr & 0x01)) {
                mc6846_launch(s);
            }
        }
        return;
    }
}

/* Warm reset: stop the timer and return the control/port registers to
 * their power-on values, releasing the IRQ line. */
void to770_mc6846_reset(To770State *s)
{
    Mc6846 *m = &s->mc;

    m->csr = 0;
    m->pcr = 0x00;
    m->ddr = 0;
    m->pdr = 0;
    m->tcr = 0x01;              /* preset, stopped */
    m->tmsb = 0;
    m->latch = 0xffff;
    m->preset = 0xffff;
    m->target_cycles = 0;
    m->started = 0;
    m->csr0_pending = 0;
    m->csr1_pending = 0;
    m->cp1 = 0;
    mc6846_update_irq(s);
}

void to770_mc6846_init(To770State *s)
{
    s->mc.tcr = 0x01;           /* preset, stopped */
    s->mc.pcr = 0x00;           /* port enabled (the ROMs program it) */
    s->mc.latch = 0xffff;
    s->mc.preset = 0xffff;
    s->mc.target_cycles = 0;
    mc6846_owner = s;
    cpu6809_cycle_hook = to770_mc6846_cycle_check;
    to770_audio_init(s);
}
