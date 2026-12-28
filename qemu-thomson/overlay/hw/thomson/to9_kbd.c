/*
 * Thomson TO9+ keyboard: the detached serial keyboard (6850 ACIA at
 * $E7DE-$E7DF).
 *
 * The TO9+ speaks the ACIA protocol while the TO8/TO8D use the 6804 pulse
 * protocol implemented in to8.c.  This file is a port of MAME's
 * to9_keyboard_device (src/mame/thomson/to_kbd.cpp, BSD-3-Clause,
 * copyright-holders: Antoine Mine'), keeping its keycode table and repeat
 * timings; the mouse/peripheral bytes are sent as zero because no mouse is
 * wired on this machine.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "to770.h"

/* ACIA 6850 status bits (MAME to_kbd.cpp). */
#define ACIA_RDRF 0x01          /* data received */
#define ACIA_TDRE 0x02          /* ready to transmit */
#define ACIA_OVRN 0x20          /* overrun */
#define ACIA_PE   0x40          /* parity error */
#define ACIA_IRQ  0x80          /* interrupt */

/* Timing, from MAME: 10 ms poll, 300 us between the 4 peripheral bytes,
 * 9.1 ms after the last one, 800 ms first repeat then every 70 ms. */
#define TO9_POLL_NS       (10 * 1000 * 1000LL)
#define TO9_BYTE_SPACE_NS (300 * 1000LL)
#define TO9_END_SPACE_NS  (9100 * 1000LL)
#define TO9_REPEAT_DELAY  80
#define TO9_REPEAT_PERIOD 7

/* keycode (line * 8 + bit) => TO9 extended ASCII, unshifted and shifted.
 * Copied verbatim from MAME's to9_kbd_code[80][2]. */
static const int to9_kbd_code[80][2] = {
    { 145, 150 }, { '_', '6' }, { 'Y', 'Y' }, { 'H', 'H' },
    { 11, 11 },   { 9, 9 },     { 30, 12 },   { 'N', 'N' },

    { 146, 151 }, { '(', '5' }, { 'T', 'T' }, { 'G', 'G' },
    { '=', '+' }, { 8, 8 },     { 28, 28 },   { 'B', 'B' },

    { 147, 152 }, { '\'', '4' }, { 'R', 'R' }, { 'F', 'F' },
    { 22, 22 },   { 155, 155 },  { 29, 127 },  { 'V', 'V' },

    { 148, 153 }, { '"', '3' },  { 'E', 'E' }, { 'D', 'D' },
    { 161, 161 }, { 158, 158 },  { 154, 154 }, { 'C', 'C' },

    { 144, 149 }, { 128, '2' },  { 'Z', 'Z' }, { 'S', 'S' },
    { 162, 162 }, { 156, 156 },  { 164, 164 }, { 'X', 'X' },

    { '#', '@' }, { '*', '1' },  { 'A', 'A' }, { 'Q', 'Q' },
    { '[', '{' }, { 159, 159 },  { 160, 160 }, { 'W', 'W' },

    { 2, 2 },     { 129, '7' },  { 'U', 'U' }, { 'J', 'J' },
    { ' ', ' ' }, { 163, 163 },  { 165, 165 }, { ',', '?' },

    { 0, 0 },     { '!', '8' },  { 'I', 'I' }, { 'K', 'K' },
    { '$', '&' }, { 10, 10 },    { ']', '}' }, { ';', '.' },

    { 0, 0 },     { 130, '9' },  { 'O', 'O' }, { 'L', 'L' },
    { '-', '\\' }, { 132, '%' }, { 13, 13 },   { ':', '/' },

    { 0, 0 },     { 131, '0' },  { 'P', 'P' }, { 'M', 'M' },
    { ')', 134 }, { '^', 133 },  { 157, 157 }, { '>', '<' },
};

static void to9_kbd_update_irq(To770State *s)
{
    if ((s->k9_intr & 4) && (s->k9_status & ACIA_RDRF)) {
        s->k9_status |= ACIA_IRQ;
    }
    if ((s->k9_intr & 4) && (s->k9_status & ACIA_OVRN)) {
        s->k9_status |= ACIA_IRQ;
    }
    if ((s->k9_intr & 3) == 1 && (s->k9_status & ACIA_TDRE)) {
        s->k9_status |= ACIA_IRQ;
    }
    s->k9_irq_level = (s->k9_status & ACIA_IRQ) ? 1 : 0;
    to770_update_irq(s);
}

/* ASCII code of the key held down, or 0.  Same scan and repeat rules as
 * MAME's to9_keyboard_device::get_key(). */
static int to9_kbd_get_key(To770State *s)
{
    int control = (s->kbd_matrix[7] & 1) ? 1 : 0;
    int shift = (s->kbd_matrix[9] & 1) ? 1 : 0;
    int key = -1, line, bit;

    for (line = 0; line < 10; line++) {
        uint8_t port = s->kbd_matrix[line];

        if (line == 7 || line == 9) {
            port &= ~1;         /* shift and control are flags, not keys */
        }
        for (bit = 0; bit < 8; bit++) {
            if (port & (1 << bit)) {
                key = line * 8 + bit;
            }
        }
    }
    if (key == -1) {
        s->k9_last_key = 0xff;
        s->k9_key_count = 0;
        return 0;
    }
    if (key == 64) {            /* caps lock */
        if (s->k9_last_key == key) {
            return 0;
        }
        s->k9_last_key = key;
        s->k9_caps = !s->k9_caps;
        return 0;
    }

    {
        int asc = to9_kbd_code[key][shift];

        if (!asc) {
            return 0;
        }
        if (!s->k9_pad) {       /* numeric pad remapping */
            if (asc >= 154 && asc <= 163) {
                asc += '0' - 154;
            } else if (asc == 164) {
                asc = '.';
            } else if (asc == 165) {
                asc = 13;
            }
        }
        if (asc >= 'A' && asc <= 'Z' && !s->k9_caps && !shift) {
            asc += 'a' - 'A';
        }
        if (control) {
            asc &= ~0x40;
        }
        if (key == s->k9_last_key) {
            s->k9_key_count++;
            if (s->k9_key_count < TO9_REPEAT_DELAY ||
                (s->k9_key_count - TO9_REPEAT_DELAY) % TO9_REPEAT_PERIOD) {
                return 0;
            }
            return asc;
        }
        s->k9_last_key = key;
        s->k9_key_count = 0;
        return asc;
    }
}

/* Hand one byte to the CPU.  The parity bit is a ninth data bit, not a
 * checksum (MAME's comment), so it is compared with the expected parity. */
static void to9_kbd_send(To770State *s, uint8_t data, int parity)
{
    THOMSON_ENV_FLAG(dbg_k9, "TO9_KBD_DEBUG");
    if (dbg_k9) {
        fprintf(stderr, "kbd send %02x parity=%d status=%02x\n",
                data, parity, s->k9_status);
    }
    if (s->k9_status & ACIA_RDRF) {
        s->k9_overrun = 1;
    } else {
        s->k9_in = data;
        s->k9_status |= ACIA_RDRF;
        if (s->k9_parity == 2 || s->k9_parity == parity) {
            s->k9_status &= ~ACIA_PE;
        } else {
            s->k9_status |= ACIA_PE;
        }
    }
    to9_kbd_update_irq(s);
}

static void to9_kbd_timer(void *opaque)
{
    To770State *s = opaque;
    int64_t next;

    if (s->k9_periph) {
        /* Peripheral mode: four bytes per poll (key, x, y, buttons).  No
         * mouse is wired, so the axes and buttons are zero. */
        switch (s->k9_byte_count) {
        case 0:
            to9_kbd_send(s, (uint8_t)to9_kbd_get_key(s), 0);
            break;
        case 1:
        case 2:
            to9_kbd_send(s, 0, 1);
            break;
        default:
            to9_kbd_send(s, 0, 1);
            break;
        }
        s->k9_byte_count = (s->k9_byte_count + 1) & 3;
        next = s->k9_byte_count ? TO9_BYTE_SPACE_NS : TO9_END_SPACE_NS;
    } else {
        int key = to9_kbd_get_key(s);

        if (key) {
            to9_kbd_send(s, (uint8_t)key, 0);
        }
        next = TO9_POLL_NS;
    }
    timer_mod(s->k9_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + next);
}

void to9_kbd_reset(To770State *s)
{
    s->k9_overrun = 0;
    s->k9_status = ACIA_TDRE;
    s->k9_ctrl = 0;
    s->k9_intr = 0;
    s->k9_in = 0;
    s->k9_parity = 0;
    s->k9_caps = 1;
    s->k9_periph = 0;
    s->k9_pad = 0;
    s->k9_byte_count = 0;
    s->k9_key_count = 0;
    s->k9_last_key = 0xff;
    s->k9_irq_level = 0;
    to9_kbd_update_irq(s);
    if (s->k9_timer) {
        timer_mod(s->k9_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + TO9_POLL_NS);
    }
}

/* KTEST line as MAME's to9_keyboard_device::ktest_r: 1 while a matrix key
 * is down (the opposite sense of the TO8's 6804 KTEST line). */
int to9_kbd_ktest(To770State *s)
{
    int line, bit;

    for (line = 0; line < 10; line++) {
        uint8_t port = s->kbd_matrix[line];

        if (line == 7 || line == 9) {
            port &= ~1;             /* shift and control are flags */
        }
        for (bit = 0; bit < 8; bit++) {
            if (port & (1 << bit)) {
                return 1;
            }
        }
    }
    return 0;
}

void to9_kbd_init(To770State *s)
{
    s->k9_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, to9_kbd_timer, s);
    to9_kbd_reset(s);
}

uint8_t to9_kbd_acia_read(To770State *s, unsigned off)
{
    THOMSON_ENV_FLAG(dbg_k9, "TO9_KBD_DEBUG");
    if (dbg_k9) {
        fprintf(stderr, "acia read off=%u status=%02x\n", off, s->k9_status);
    }
    switch (off) {
    case 0:                     /* status */
        return s->k9_status;
    case 1:                     /* received data */
        s->k9_status &= ~(ACIA_IRQ | ACIA_PE);
        if (s->k9_overrun) {
            s->k9_status |= ACIA_OVRN;
        } else {
            s->k9_status &= ~(ACIA_OVRN | ACIA_RDRF);
        }
        s->k9_overrun = 0;
        to9_kbd_update_irq(s);
        return s->k9_in;
    default:
        return 0;
    }
}

void to9_kbd_acia_write(To770State *s, unsigned off, uint8_t data)
{
    THOMSON_ENV_FLAG(dbg_k9, "TO9_KBD_DEBUG");
    if (dbg_k9) {
        fprintf(stderr, "acia write off=%u data=%02x status=%02x\n",
                off, data, s->k9_status);
    }
    switch (off) {
    case 0:                     /* control */
        s->k9_ctrl = data;
        if ((data & 3) == 3) {  /* master reset */
            s->k9_overrun = 0;
            s->k9_status = ACIA_TDRE;
            s->k9_intr = 0;
        } else {
            if ((data & 0x18) == 0x10) {
                s->k9_parity = 2;       /* no parity */
            } else {
                s->k9_parity = (data >> 2) & 1;
            }
            s->k9_intr = data >> 5;
        }
        to9_kbd_update_irq(s);
        break;
    case 1:                     /* command to the keyboard */
        s->k9_status &= ~(ACIA_IRQ | ACIA_TDRE);
        to9_kbd_update_irq(s);
        s->k9_status |= ACIA_TDRE;
        to9_kbd_update_irq(s);
        switch (data) {
        case 0xf8:              /* reset */
            s->k9_caps = 1;
            s->k9_periph = 0;
            s->k9_pad = 0;
            break;
        case 0xf9: s->k9_caps = 1; break;
        case 0xfa: s->k9_caps = 0; break;
        case 0xfb: s->k9_pad = 1; break;
        case 0xfc: s->k9_pad = 0; break;
        case 0xfd: s->k9_periph = 1; break;
        case 0xfe: s->k9_periph = 0; break;
        default:
            break;
        }
        break;
    default:
        break;
    }
}
