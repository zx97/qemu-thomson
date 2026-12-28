/*
 * Thomson TO7/70 video and keyboard/game-port input device.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/main-loop.h"
#include "hw/core/qdev.h"
#include "ui/console.h"
#include "ui/input.h"
#include "cpu.h"
#include "system/address-spaces.h"
#include "exec/memattrs.h"
#include "to770.h"
#include "migration/qemu-file-types.h"

#define TO770_BORDER_X 32
#define TO770_BORDER_Y 16
#define TO770_SURF_W (TO770_SCREEN_W + 2 * TO770_BORDER_X)
/* Square-pixel display: each scanline is shown twice so the window
 * keeps the 1.6 aspect of the previous 320-wide surface (the TO8 picture
 * is 640x200 dots over a 4:3 screen). */
#define TO770_SURF_H (2 * (TO770_SCREEN_H + 2 * TO770_BORDER_Y))

#define TYPE_TO770_VIDEO "to770-video"
OBJECT_DECLARE_SIMPLE_TYPE(To770VideoState, TO770_VIDEO)

struct To770VideoState {
    DeviceState parent_obj;

    To770State *m;
    QemuConsole *con;
    QemuInputHandlerState *input;
    QemuInputHandlerState *abs_input;
    QEMUTimer *vblank;
    uint8_t frame[TO770_SCREEN_W * TO770_SCREEN_H];
    uint32_t rgb[TO770_SURF_W * TO770_SURF_H];
    unsigned frame_index;
    int64_t last_cycles;
    int64_t last_ns;
    int64_t publish_phase;       /* cycle offset of the frame publish point */
    int64_t next_publish_cycle;  /* next guest cycle to publish a frame */
    int64_t next_frame_cycle;    /* next guest cycle starting a 50 Hz frame */
    bool cycle_armed;
};

/* TO8: 16-entry EF9369 palette, 12-bit RGB (R 0-3, G 4-7, B 8-11),
 * with the chip's built-in gamma 2.8 (MAME thom_configure_palette). */
static const uint8_t to770_gamma4[16] = {
    0x00, 0x61, 0x7c, 0x90, 0x9f, 0xac, 0xb8, 0xc2,
    0xcc, 0xd4, 0xdd, 0xe4, 0xeb, 0xf2, 0xf9, 0xff,
};

static uint32_t to770_color_rgb(uint16_t c)
{
    uint8_t r = to770_gamma4[(c >> 0) & 15];
    uint8_t g = to770_gamma4[(c >> 4) & 15];
    uint8_t b = to770_gamma4[(c >> 8) & 15];

    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static uint32_t to770_palette_rgb(To770State *m, uint8_t index)
{
    return to770_color_rgb(m->palette[index & 15]);
}

/* 4-bit channel levels; the pastel bit halves every lit channel. */
static uint32_t to770_rgb(uint8_t index)
{
    static const uint8_t full[2] = { 0x00, 0xff };
    static const uint8_t pastel[2] = { 0x00, 0xcc };
    const uint8_t *level = (index & 8) ? pastel : full;
    int c = index & 7;

    return ((uint32_t)level[!!(c & 1)] << 16) |
           ((uint32_t)level[!!(c & 2)] << 8) |
           (uint32_t)level[!!(c & 4)];
}

static const uint8_t *to770_shape_plane(To770State *s)
{
    if (s->is_to8) {
        /* Plane written through the $4000 window with port bit 0 set. */
        return &s->ram[(s->to8_page & 3) * 0x4000 + 0x2000];
    }
    return s->bank_mode ? s->banks[1] : &s->vram[0x2000];
}

static const uint8_t *to770_colour_plane(To770State *s)
{
    if (s->is_to8) {
        return &s->ram[(s->to8_page & 3) * 0x4000];
    }
    return s->bank_mode ? s->banks[0] : &s->vram[0x0000];
}

/*
 * TO8 gate-array modes.  The byte layout and pixel packing follow MAME's
 * scandraw functions (to_video.cpp), with the two video planes swapped:
 * we store the "rama" plane (written with port bit 0 set) at base+0x2000
 * and the "ramb" plane at base+0, while MAME uses the opposite offsets.
 * The TO770-compatible mode applies the palette index XOR 8; the other
 * modes look colours up directly.
 */
/* Render one byte from each plane into 16 dots of the 640-dot line.  A
 * 320-dot mode shows each dot twice (same dot clock halved); the 640x2
 * mode (0x2A) uses the 16 real dots of the two bytes; bitmap16 shows each
 * of its four 4-bit pixels as four dots. */
static void to8_render_byte(unsigned mode, uint8_t a, uint8_t b,
                            uint8_t *d, bool is_mo)
{
    int k;

#define DOUBLE(k, v) do { d[2 * (k)] = (v); d[2 * (k) + 1] = (v); } while (0)
    switch (mode & 0x7f) {
    case 0x21:                           /* bitmap4: 320x200, 4 colours */
        for (k = 0; k < 8; k++) {
            int ab = (a >> (7 - k)) & 1;
            int bb = (b >> (7 - k)) & 1;

            /* DCMOTO Decode320x4: c0 (the $2000 plane) supplies bit 1,
             * c1 (the other plane) bit 0. */
            DOUBLE(k, (ab << 1) | bb);
        }
        break;

    case 0x2a:                           /* 80 columns: 640x200, 2 colours */
        /* One byte from each plane forms a 16-dot word, MSB (a7) first:
         * the gate array shifts all 16 dots onto the 640-dot line. */
        for (k = 0; k < 16; k++) {
            int bit = 15 - k;

            d[k] = (bit >= 8) ? ((a >> (bit - 8)) & 1)
                              : ((b >> bit) & 1);
        }
        break;

    case 0x41:                           /* bitmap4, alternate encoding */
        for (k = 0; k < 4; k++) {
            DOUBLE(7 - k, (b >> (2 * k)) & 3);
            DOUBLE(3 - k, (a >> (2 * k)) & 3);
        }
        break;

    case 0x59:                           /* bitmap4 alt, half width: 4 grey
                                          * levels from plane A, 4 dots each */
        for (k = 0; k < 4; k++) {
            uint8_t v = (a >> (6 - 2 * k)) & 3;

            d[4 * k + 0] = d[4 * k + 1] = d[4 * k + 2] = d[4 * k + 3] = v;
        }
        break;

    case 0x7b:                           /* bitmap16: 160x200, 16 colours */
    case 0x5b:
        for (k = 0; k < 4; k++) {
            d[4 * k + 0] = d[4 * k + 1] = d[4 * k + 2] = d[4 * k + 3] =
                (k == 0) ? (a >> 4) : (k == 1) ? (a & 15) :
                (k == 2) ? (b >> 4) : (b & 15);
        }
        break;

    case 0x24:                           /* page 1: 2 colours from plane A */
        for (k = 0; k < 8; k++) {
            DOUBLE(7 - k, (a >> k) & 1);
        }
        break;

    case 0x25:                           /* page 2: 2 colours from plane B */
        for (k = 0; k < 8; k++) {
            DOUBLE(7 - k, ((b >> k) & 1) ? 2 : 0);
        }
        break;

    case 0x26:                           /* overlay: 3 colours */
        for (k = 0; k < 8; k++) {
            int ab = (a >> (7 - k)) & 1;
            int bb = (b >> (7 - k)) & 1;

            DOUBLE(k, bb ? (ab ? 1 : 2) : (ab ? 1 : 0));
        }
        break;

    default:                             /* TO770-compatible mode */
    {
        uint8_t bg, fg;

        if (is_mo) {
            /* MO6/MO5: the colour byte is two nibbles, no pastel bit. */
            bg = b & 15;
            fg = (b >> 4) & 15;
        } else {
            bg = ((b & 7) | ((b & 0x80) ? 8 : 0)) ^ 8;
            fg = (((b >> 3) & 7) | ((b & 0x40) ? 8 : 0)) ^ 8;
        }

        for (k = 0; k < 8; k++) {
            DOUBLE(k, (a & (0x80 >> k)) ? fg : bg);
        }
        break;
    }
    }
#undef DOUBLE
}

static void to8_render_group(To770State *s, int y, int i, uint8_t *out)
{
    unsigned page = s->line_page[y][i];
    const uint8_t *base = &s->ram[(page & 3) * 0x4000];
    unsigned off = y * 40 + i;

    if (s->video_is_mo) {
        /* MO6/MO5 layout: the shape plane is the half the PIA points at
         * when bit 0 is set (ram+0), the colour plane the other half
         * (ram+0x2000).  Verified against a real MO6 boot: the ROM fills
         * ram+0 with the glyph bits and ram+0x2000 with the colour
         * nibbles. */
        to8_render_byte(s->line_mode[y][i], base[off], base[0x2000 + off],
                        out + i * 16, true);
        return;
    }
    to8_render_byte(s->line_mode[y][i], base[0x2000 + off], base[off],
                    out + i * 16, s->video_is_mo);
}

static void to8_render_line(To770State *s, int y, uint8_t *out)
{
    int i;

    for (i = 0; i < 40; i++) {
        to8_render_group(s, y, i, out);
    }
}

/* Apply one logged register change to the replay state. */
static void to8_apply_change(To770State *s, int i, uint16_t *pal,
                             unsigned *mode, unsigned *page_now,
                             unsigned *border)
{
    switch (s->vchg_kind[i]) {
    case 0:
        pal[s->vchg_idx[i] & 15] = s->vchg_val[i];
        break;
    case 1:
        *mode = s->vchg_val[i];
        break;
    case 2:
        *page_now = s->vchg_val[i];
        break;
    default:
        *border = s->vchg_val[i];
        break;
    }
}

/* Warm reset: forget the frame being assembled and the last composed
 * picture, so the frames the resetting ROM draws are never mixed with the
 * pre-reset raster state.  The video timers and the console are kept. */
void to770_video_reset(To770State *s)
{
    To770VideoState *v;

    if (!s || !s->video) {
        return;
    }
    v = TO770_VIDEO(s->video);
    memset(v->frame, 0, sizeof(v->frame));
    memset(v->rgb, 0, sizeof(v->rgb));
    s->vchg_count = 0;
    s->rw_count = 0;
    s->log_frame = -1;
    s->published_frame = -1;
    s->rw_frame = -1;
    s->frame_mode = 0;
    s->frame_page = 0;
    s->frame_border = 0;
    memset(s->frame_pal, 0, sizeof(s->frame_pal));
    memset(s->line_pal, 0, sizeof(s->line_pal));
    memset(s->line_gpal, 0, sizeof(s->line_gpal));
    memset(s->line_mode, 0, sizeof(s->line_mode));
    memset(s->line_page, 0, sizeof(s->line_page));
    memset(s->line_border, 0, sizeof(s->line_border));
    s->vblank_phase = 0;
    v->cycle_armed = false;
}

/* Register writes that land after the visible area (bottom vblank) belong
 * to the next frame's base state; apply them before the log is dropped. */
void to770_video_apply_pending(To770State *s)
{
    uint16_t pal[16];
    unsigned mode, page, border;
    int i;

    if (!s->is_to8) {
        return;
    }
    memcpy(pal, s->frame_pal, sizeof(pal));
    mode = s->frame_mode;
    page = s->frame_page;
    border = s->frame_border;
    for (i = 0; i < s->vchg_count; i++) {
        if (s->vchg_line[i] >= 200) {
            to8_apply_change(s, i, pal, &mode, &page, &border);
        }
    }
    memcpy(s->frame_pal, pal, sizeof(pal));
    s->frame_mode = mode;
    s->frame_page = page;
    s->frame_border = border;
}

static void to770_render(To770VideoState *v, uint8_t *out)
{
    To770State *s = v->m;
    const uint8_t *shape;
    const uint8_t *colour;
    int i, bit;

    if (!s->is_to8) {
        shape = to770_shape_plane(s);
        colour = to770_colour_plane(s);
        for (i = 0; i < 8000; i++) {
            uint8_t sb = shape[i];
            uint8_t cb = colour[i];
            uint8_t bg, fg;

            if (s->is_mo5) {
                /* MO5 colour byte: low nibble = background, high nibble =
                 * foreground, no pastel bit (MAME mo5_scandraw). */
                bg = cb & 15;
                fg = (cb >> 4) & 15;
            } else {
                bg = (cb & 7) | ((cb & 0x80) ? 8 : 0);
                fg = ((cb >> 3) & 7) | ((cb & 0x40) ? 8 : 0);
            }

            for (bit = 0; bit < 8; bit++) {
                out[i * 16 + 2 * bit] =
                out[i * 16 + 2 * bit + 1] = (sb & (0x80 >> bit)) ? fg : bg;
            }
        }
        for (i = 0; i < TO770_SCREEN_H; i++) {
            memcpy(s->line_pal[i], s->palette, sizeof(s->line_pal[i]));
            s->line_border[i] = s->border_col & 15;
        }
        return;
    }

    /*
     * Replay the mid-frame register writes into a per-line palette and a
     * per-8-pixel-group mode/page state.  The state carries from one line
     * to the next, so a mode change at group x applies from that group to
     * the end of the line and to the following lines.
     *
     * Entries logged before the visible area (line -1) apply from the
     * first line on; entries logged after it (line 200) are not drawn in
     * this frame but become the base state of the next one.
     */
    uint16_t pal[16];
    unsigned mode = s->frame_mode;
    unsigned page_now = s->frame_page;
    unsigned border = s->frame_border;
    int ci = 0, y, x;

    memcpy(pal, s->frame_pal, sizeof(pal));
    while (ci < s->vchg_count && s->vchg_line[ci] < 0) {
        to8_apply_change(s, ci, pal, &mode, &page_now, &border);
        ci++;
    }
    for (y = 0; y < TO770_SCREEN_H; y++) {
        for (x = 0; x <= 40; x++) {
            while (ci < s->vchg_count && s->vchg_line[ci] == y &&
                   s->vchg_x[ci] <= x) {
                to8_apply_change(s, ci, pal, &mode, &page_now, &border);
                ci++;
            }
            if (x < 40) {
                memcpy(s->line_gpal[y][x], pal, sizeof(pal));
                s->line_mode[y][x] = mode;
                s->line_page[y][x] = page_now;
            }
        }
        memcpy(s->line_pal[y], pal, sizeof(pal));
        s->line_border[y] = border;
    }
    while (ci < s->vchg_count) {
        to8_apply_change(s, ci, pal, &mode, &page_now, &border);
        ci++;
    }
    memcpy(s->frame_pal, pal, sizeof(pal));
    s->frame_mode = mode;
    s->frame_page = page_now;
    s->frame_border = border;

    /*
     * Draw the lines from the RAM state the beam would have read.  The
     * frame is published at the end of the visible area, so the RAM holds
     * the writes of the whole frame; undo the writes newer than each line
     * before drawing it, then put the RAM back.  A software scroller that
     * copies its band during the frame is then rendered exactly like the
     * machine, instead of from one half-built snapshot.
     */
    if (s->rw_frame == s->log_frame && s->rw_count > 0) {
        int idx = s->rw_count - 1;
        int j;

        for (y = TO770_SCREEN_H - 1; y >= 0; y--) {
            uint8_t *dst = out + y * TO770_SCREEN_W;
            int col;

            /* Undo by 8-pixel group, not by line: a horizontal scroller
             * moves bytes inside the line being displayed, so the left of
             * the line must show the old bytes and the right the new ones.
             * Undoing per line made the bottom text row show two different
             * copies of itself (shifted letters). */
            for (col = 39; col >= 0; col--) {
                while (idx >= 0 &&
                       (s->rw_line[idx] > y ||
                        (s->rw_line[idx] == y && s->rw_x[idx] > col))) {
                    s->ram[s->rw_addr[idx]] = s->rw_old[idx];
                    idx--;
                }
                to8_render_group(s, y, col, dst);
            }
        }
        for (j = 0; j < s->rw_count; j++) {
            s->ram[s->rw_addr[j]] = s->rw_new[j];
        }
    } else {
        for (y = 0; y < TO770_SCREEN_H; y++) {
            to8_render_line(s, y, out + y * TO770_SCREEN_W);
        }
    }
}

static void to770_video_save(To770VideoState *v, const char *path)
{
    FILE *f;

    if (!v || !path || !path[0]) {
        return;
    }
    /* Save the frame that is actually displayed (rendered at the last
     * frame boundary), not a fresh replay of a half-filled log. */
    f = fopen(path, "wb");
    if (f) {
        fwrite(v->frame, 1, sizeof(v->frame), f);
        fclose(f);
    }
}

/* Border colour: PRC bits 4-6 are RGB, bit 2 inverts the pastel bit. */
static uint32_t to770_border_rgb(To770State *m, uint8_t prc)
{
    uint8_t idx;

    if (m->is_to8) {
        return to770_palette_rgb(m, m->border_col & 15);
    }
    if (m->is_mo5) {
        /* MO5: the border colour is PIA0 PRA bits 1-4, a palette index. */
        return to770_palette_rgb(m, m->mo5_border & 15);
    }
    idx = (prc & 7) | ((prc & 0x04) ? 0 : 8);
    return to770_rgb(idx);
}

/* Compose the last rendered frame (indices + per-line palette + border)
 * into the RGB buffer.  Called once per frame, at the frame boundary. */
static void to770_compose(To770VideoState *v)
{
    To770State *m = v->m;
    uint32_t border = to770_border_rgb(m, m->mc.pdr);
    uint32_t pal16[16];
    int x, y, i;

    if (!m->is_to8) {
        for (i = 0; i < 16; i++) {
            pal16[i] = to770_rgb(i);
        }
    }

    for (y = 0; y < TO770_SURF_H; y++) {
        uint32_t *row = v->rgb + y * TO770_SURF_W;
        const uint8_t *src = NULL;
        int line = (y >> 1) - TO770_BORDER_Y;

        if (line >= 0 && line < TO770_SCREEN_H) {
            src = v->frame + line * TO770_SCREEN_W;
        }
        if (m->is_to8) {
            int bl = line < 0 ? 0 : (line >= TO770_SCREEN_H ?
                                     TO770_SCREEN_H - 1 : line);
            uint8_t bidx = m->line_border[bl] & 15;
            uint32_t left = to770_color_rgb(m->line_gpal[bl][0][bidx]);
            uint32_t right = to770_color_rgb(
                m->line_gpal[bl][TO770_SCREEN_W / 16 - 1][bidx]);
            int gx;

            /* Hardware behaviour (same as DCMOTO's Displaysegment): the
             * border uses the border palette index with the palette in
             * effect on that line.  A copper part that rewrites entry 0
             * therefore extends its bars into the border.  The border shows
             * the palette of the nearest 8-pixel group (COLORMANIA's 512
             * colours split the top/bottom border at the same group); the
             * side borders use the first/last group.  Fill by group: the
             * old per-pixel loop did 704 palette conversions per line. */
            for (x = 0; x < TO770_BORDER_X; x++) {
                row[x] = left;
            }
            for (gx = 0; gx < TO770_SCREEN_W / 16; gx++) {
                uint32_t c = to770_color_rgb(m->line_gpal[bl][gx][bidx]);
                uint32_t *dst = row + TO770_BORDER_X + gx * 16;

                for (x = 0; x < 16; x++) {
                    dst[x] = c;
                }
            }
            for (x = TO770_BORDER_X + TO770_SCREEN_W;
                 x < TO770_SURF_W; x++) {
                row[x] = right;
            }
        } else {
            for (x = 0; x < TO770_SURF_W; x++) {
                row[x] = border;
            }
        }
        if (!src) {
            continue;
        }
        if (m->is_to8) {
            for (x = 0; x < TO770_SCREEN_W; x++) {
                uint8_t idx = src[x];
                uint16_t c = m->line_gpal[line][x >> 4][idx & 15];

                row[x + TO770_BORDER_X] =
                    ((uint32_t)to770_gamma4[c & 15] << 16) |
                    ((uint32_t)to770_gamma4[(c >> 4) & 15] << 8) |
                    to770_gamma4[(c >> 8) & 15];
            }
        } else {
            for (x = 0; x < TO770_SCREEN_W; x++) {
                row[x + TO770_BORDER_X] = pal16[src[x] & 15];
            }
        }
    }
}

static bool to770_gfx_update(void *opaque)
{
    To770VideoState *v = opaque;
    DisplaySurface *surface = qemu_console_surface(v->con);
    uint32_t *dest = (uint32_t *)surface_data(surface);
    int stride = surface_stride(surface) / 4;
    int y;

    for (y = 0; y < TO770_SURF_H; y++) {
        memcpy(dest + y * stride, v->rgb + y * TO770_SURF_W,
               TO770_SURF_W * 4);
    }
    return true;
}

#define TO8_FRAME_NS (19968 * 1000LL)
#define TO8_FRAME_OFFSET_NS (3015 * 1000LL)

/* Debug automation (TO770_AUTO_ADVANCE): every demo part stops on a
 * message screen until a key is pressed, so a blind time-based key script
 * cannot walk through them.  When the displayed frame has not changed for
 * 0.8 s, press the next key of a small cycle (RETURN, CTRL, SHIFT+0, SPACE) for
 * about 120 ms, then wait before trying again.  This only exists to reach
 * a given part for a capture; it is disabled unless the variable is set. */
static void to770_auto_advance(To770State *s, To770VideoState *v)
{
    static uint8_t prev[TO770_SCREEN_W * TO770_SCREEN_H];
    static bool have_prev;
    bool same;

    if (!getenv("TO770_AUTO_ADVANCE")) {
        return;
    }
    same = have_prev && !memcmp(prev, v->frame, sizeof(prev));
    memcpy(prev, v->frame, sizeof(prev));
    have_prev = true;

    if (s->auto_hold > 0) {
        if (--s->auto_hold == 0) {
            to770_input_set(s, Q_KEY_CODE_RET, false);
            to770_input_set(s, Q_KEY_CODE_CTRL, false);
            to770_input_set(s, Q_KEY_CODE_0, false);
            to770_input_set(s, Q_KEY_CODE_SHIFT, false);
            s->auto_cooldown = 30;
        }
        return;
    }
    if (s->auto_cooldown > 0) {
        s->auto_cooldown--;
        return;
    }
    if (same) {
        s->auto_static++;
    } else {
        s->auto_static = 0;
    }
    if (s->auto_static < 40) {
        return;
    }
    s->auto_static = 0;
    switch (s->auto_phase++ % 4) {
    case 0:
        to770_input_set(s, Q_KEY_CODE_RET, true);
        break;
    case 1:
        to770_input_set(s, Q_KEY_CODE_CTRL, true);
        break;
    case 2:
        /* The copy counter of the HCL disk asks for a digit.  On both the
         * TO8 matrix and the TO9+ ACIA keyboard the digits are the shifted
         * positions of the AZERTY top row, so SHIFT+0 is what sends '0';
         * plain 0 sends the unshifted symbol and the copier ignores it. */
        to770_input_set(s, Q_KEY_CODE_SHIFT, true);
        to770_input_set(s, Q_KEY_CODE_0, true);
        break;
    default:
        to770_input_set(s, Q_KEY_CODE_SPC, true);
        break;
    }
    /* A polled keyboard only sees the key if it is still down when the
     * program runs its scan: 0.4 s survives one or two busy frames. */
    s->auto_hold = 20;
}

/* Publish the visible frame held in the log: render it, compose it, update
 * the window, then start a new log.  Called at the exact guest frame
 * boundary from the register write path, and from the timer for screens
 * that do not write video registers for a while. */
static uint64_t to770_frame_hash(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

/* Fire the screen-synchronised key events: the capture was made by a human
 * pressing a key on a given screen, so the replay presses when the same
 * frame hash appears again, whatever the wall-clock timing. */
static void to770_hash_events(To770State *s, To770VideoState *v)
{
    s->frame_hash = to770_frame_hash(v->frame, sizeof(v->frame));

    if (s->hash_hold > 0) {
        if (--s->hash_hold == 0) {
            to770_input_set(s, s->hash_held, false);
        }
        return;
    }
    while (s->key_event_next < s->key_event_count) {
        To770KeyEvent *e = &s->key_events[s->key_event_next];

        if (!e->by_hash || e->hash != s->frame_hash) {
            break;
        }
        to770_input_set(s, e->code, e->down);
        if (e->down) {
            s->hash_held = e->code;
            s->hash_hold = 5;      /* ~100 ms: the ROM scans the matrix */
        }
        s->key_event_next++;
    }
}

void to770_video_frame_flush(To770State *s)
{
    To770VideoState *v;
    const char *dir = getenv("TO770_RENDER_DIR");

    if (!s || !s->video) {
        return;
    }
    v = TO770_VIDEO(s->video);
    to770_render(v, v->frame);
    to770_compose(v);
    to770_hash_events(s, v);
    to770_auto_advance(s, v);
    if (dir && dir[0]) {
        static int every = -1;
        static bool dir_ready;
        char path[320];

        /* Create the capture directory instead of silently dropping every
         * frame when it does not exist yet. */
        if (!dir_ready) {
            g_mkdir_with_parents(dir, 0700);
            dir_ready = true;
        }

        if (every < 0) {
            const char *e = getenv("TO770_RENDER_EVERY");

            every = (e && atoi(e) > 0) ? atoi(e) : 1;
        }
        {
            const char *from = getenv("TO770_RENDER_FROM");
            static long from_idx = -1;

            if (from_idx < 0) {
                from_idx = (from && atol(from) > 0) ? atol(from) : 0;
            }
            if (v->frame_index < from_idx) {
                goto render_done;
            }
        }
        if (v->frame_index % every == 0 && getenv("TO770_RENDER_RGB")) {
            uint8_t rgb[TO770_SCREEN_W * TO770_SCREEN_H * 3];
            int x, y;

            for (y = 0; y < TO770_SCREEN_H; y++) {
                for (x = 0; x < TO770_SCREEN_W; x++) {
                    uint8_t idx = v->frame[y * TO770_SCREEN_W + x] & 15;
                    uint16_t c = s->line_gpal[y][x >> 4][idx];
                    uint8_t *p = rgb + (y * TO770_SCREEN_W + x) * 3;

                    p[0] = to770_gamma4[c & 15];
                    p[1] = to770_gamma4[(c >> 4) & 15];
                    p[2] = to770_gamma4[(c >> 8) & 15];
                }
            }
            snprintf(path, sizeof(path), "%s/frame_%05u.rgb",
                     dir, v->frame_index);
            {
                FILE *f = fopen(path, "wb");

                if (f) {
                    fwrite(rgb, 1, sizeof(rgb), f);
                    fclose(f);
                }
            }
        } else if (v->frame_index % every == 0) {
            snprintf(path, sizeof(path), "%s/frame_%05u.bin",
                     dir, v->frame_index);
            to770_video_save(v, path);
        }
    }
render_done:
    {
        const char *paldir = getenv("TO770_PALDIR");

        if (paldir && paldir[0]) {
            char pp[320];
            FILE *pf;

            snprintf(pp, sizeof(pp), "%s/pal_%05u.bin", paldir,
                     v->frame_index);
            pf = fopen(pp, "wb");
            if (pf) {
                fwrite(s->line_pal, 2, 200 * 16, pf);
                fclose(pf);
            }
        }
    }
    v->frame_index++;
    qemu_console_update_full(v->con);
    s->vchg_count = 0;
    s->published_frame = s->log_frame;
    if (getenv("TO770_PC_DEBUG") && (v->frame_index % 50) == 0 && s->cpu) {
        CPU6809State *env = cpu_env(s->cpu);

        fprintf(stderr, "pc=%04x cyc=%u frame=%u\n", env->pc,
                (unsigned)env->cycles, v->frame_index);
    }

    {
        const char *pdir = getenv("TO770_PAGEDIR");

        if (pdir && pdir[0]) {
            char pp[320];
            FILE *pf;

            snprintf(pp, sizeof(pp), "%s/page_%05u.bin", pdir,
                     v->frame_index - 1);
            pf = fopen(pp, "wb");
            if (pf) {
                fwrite(s->ram, 1, 0x4000, pf);
                fclose(pf);
            }
        }
    }
}

/* Publish the frame whose end of visible area has been reached.  The
 * per-instruction cycle hook calls this at the exact guest cycle; the
 * vblank timer keeps it as a fallback (and for the non-TO8 machines). */
static void to770_video_publish(To770State *s, int64_t frame)
{
    if (s->log_frame < frame) {
        if (s->published_frame != s->log_frame) {
            /* A frame with register writes was never published (late
             * timer): render it first, then render the current frame. */
            to770_video_frame_flush(s);
            s->log_frame = frame;
            to770_video_frame_flush(s);
            return;
        }
        /* No register write since an older frame: keep its bottom-vblank
         * writes as the new base state and render the current frame. */
        to770_video_apply_pending(s);
        s->vchg_count = 0;
        s->log_frame = frame;
        to770_video_frame_flush(s);
        return;
    }
    if (s->published_frame != s->log_frame) {
        to770_video_frame_flush(s);
    }
}

static To770State *to770_video_owner;

/* Called after every 6809 instruction: publish the frame at the end of the
 * visible area using the guest cycle count, and pulse the 50 Hz PIA tick
 * at each frame boundary.  QEMU's icount clock advances a fixed time per
 * instruction, so a virtual-ns timer drifts by whole frames when the
 * instruction mix changes (Sonic 2 EHZ renders slowly): the displayed page
 * was then read after the game had already redrawn it, giving flicker. */
static void to770_video_cycle_check(CPU6809State *env)
{
    To770State *s = to770_video_owner;
    To770VideoState *v;
    int64_t cyc = env->cycles;

    if (!s || !s->video || !s->is_to8 || !s->cpu) {
        return;
    }
    v = TO770_VIDEO(s->video);
    if (!v->cycle_armed) {
        int64_t frame = cyc / 19968;
        int64_t us = cyc % 19968;

        v->next_frame_cycle = (frame + 1) * 19968;
        v->next_publish_cycle = frame * 19968 + v->publish_phase;
        if (us >= v->publish_phase) {
            v->next_publish_cycle += 19968;
        }
        s->last_50hz_frame = frame;
        v->cycle_armed = true;
    }
    if (cyc >= v->next_frame_cycle) {
        int64_t frame = cyc / 19968;

        v->next_frame_cycle = (frame + 1) * 19968;
        if (frame != s->last_50hz_frame) {
            s->last_50hz_frame = frame;
            to770_pia_cb1(s, 1);
            to770_pia_cb1(s, 0);
        }
    }
    if (cyc >= v->next_publish_cycle) {
        int64_t frame = cyc / 19968;
        bool bql = bql_locked();

        v->next_publish_cycle = (frame + 1) * 19968 + v->publish_phase;
        if (!bql) {
            bql_lock();
        }
        to770_video_publish(s, frame);
        if (!bql) {
            bql_unlock();
        }
    }
}

static void to770_vblank(void *opaque)
{
    To770VideoState *v = opaque;
    To770State *s = v->m;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t frame;
    int64_t us;

    /* Test hook: at a given guest time, call a routine (like a BASIC EXEC).
     * Used to drive the SDDRIVE boot entry without typing on the console. */
    if (getenv("TO770_CALL_MS") && s->cpu) {
        static int64_t call_base = -1;
        static int called;
        int64_t cyc = cpu_env(s->cpu)->cycles;
        int64_t call_at;

        if (call_base < 0) {
            call_base = strtoll(getenv("TO770_CALL_MS"), NULL, 0) * 1000;
        }
        /* Follow any lateness shift applied to the key script, so the call
         * still lands the same guest time after the last scripted key. */
        call_at = call_base + s->key_script_shift_cycles;
        if (!called && call_at > 0 && cyc >= call_at) {
            const char *a = getenv("TO770_CALL_ADDR");
            uint16_t addr = a ? strtoul(a, NULL, 16) : 0xE007;
            CPU6809State *env = cpu_env(s->cpu);
            uint16_t sp = env->s;
            uint8_t ret[2];

            called = 1;
            ret[0] = env->pc >> 8;
            ret[1] = env->pc & 0xff;
            sp -= 2;
            address_space_write(&address_space_memory, sp,
                                MEMTXATTRS_UNSPECIFIED, ret, 2);
            env->s = sp;
            env->pc = addr;
            fprintf(stderr, "call hook: pc=%04x -> %04x sp=%04x\n",
                    (unsigned)((ret[0] << 8) | ret[1]), addr, sp);
        }
    }

    if (s->is_to8 && s->cpu) {
        int64_t cyc = cpu_env(s->cpu)->cycles;

        frame = cyc / 19968;
        us = cyc % 19968;
        /* 50 Hz video tick: the gate array pulses PIA0 CB1 once per frame.
         * The BIOS IRQ handler sets its delay flag from it. */
        if (frame != s->last_50hz_frame) {
            s->last_50hz_frame = frame;
            to770_pia_cb1(s, 1);
            to770_pia_cb1(s, 0);
        }
        if (getenv("TO770_VBLANK_DEBUG")) {
            fprintf(stderr, "vblank cyc=%u log=%d frame=%ld base=%ld\n",
                    (unsigned)cpu_env(s->cpu)->cycles, s->vchg_count,
                    (long)frame, (long)s->log_frame);
        }
        /* Publish once per frame, at the end of the visible area.  The RAM
         * write log then holds every write of the frame and the renderer
         * replays it line by line, so a software scroller that copies its
         * band during the frame is drawn from the state the beam saw.
         * TO770_PUBLISH_START is kept to reproduce the old behaviour
         * (single snapshot at the visible start). */
        {
            const int64_t vstart = 64 * 47 + 7;
            const int64_t vend = vstart + 200 * 64;
            const int64_t phase = getenv("TO770_PUBLISH_START") ? vstart : vend;
            /* Schedule by guest cycles, not by a fixed ns per cycle: the
             * icount clock advances a fixed ns per *instruction*, so the ns
             * per cycle depends on the instruction mix.  A fixed 1009 ns
             * drifts during long tight loops (two-cycle instructions) until
             * the timer no longer lands at the end of the visible area and
             * the frame is never published: the window then freezes on the
             * last frame, exactly what the MEGADEMO COPIER wait triggered. */
            int64_t ns_per_cycle = 1009;

            if (v->last_cycles > 0 && cyc > v->last_cycles &&
                now > v->last_ns) {
                ns_per_cycle = (now - v->last_ns) / (cyc - v->last_cycles);
                if (ns_per_cycle < 500 || ns_per_cycle > 4000) {
                    ns_per_cycle = 1009;
                }
            }
            v->last_cycles = cyc;
            v->last_ns = now;

            if (us >= phase) {
                to770_video_publish(s, frame);
            }
            {
                int64_t next_cycle = (us >= phase)
                                     ? (frame + 1) * 19968 + phase
                                     : frame * 19968 + phase;
                int64_t delta_cycles = next_cycle - cyc;

                if (delta_cycles < 1) {
                    delta_cycles = 1;
                }
                timer_mod(v->vblank, now + delta_cycles * ns_per_cycle);
            }
            return;
        }
        timer_mod(v->vblank, now + 2 * 1000 * 1000LL);
    } else {
        /* MO5: the gate array pulses PIA0 CB1 once per 50 Hz frame; the
         * ROM's IRQ handler scans the keyboard and drives the BASIC clock. */
        if (s->is_mo5 && s->cpu) {
            int64_t vframe = cpu_env(s->cpu)->cycles / 19968;

            if (vframe != s->last_50hz_frame) {
                s->last_50hz_frame = vframe;
                to770_pia_cb1(s, 1);
                to770_pia_cb1(s, 0);
            }
        }
        to770_video_frame_flush(s);
        timer_mod(v->vblank,
                  ((now - TO8_FRAME_OFFSET_NS) / TO8_FRAME_NS + 1) * TO8_FRAME_NS
                  + TO8_FRAME_OFFSET_NS);
    }
}

static void to770_input_event(DeviceState *dev, QemuConsole *src,
                              QemuInputEvent *evt)
{
    To770VideoState *v = TO770_VIDEO(dev);
    int qcode;

    if (evt->type != INPUT_EVENT_KIND_KEY) {
        return;
    }
    /* The UI delivers Linux keycodes; the matrix uses QEMU key codes. */
    qcode = qemu_input_linux_to_qcode(evt->key.key);
    if (qcode == Q_KEY_CODE_UNMAPPED) {
        return;
    }
    to770_input_set(v->m, qcode, evt->key.down);
}

static const QemuInputHandler to770_input_handler = {
    .name = "to770-keyboard",
    .mask = INPUT_EVENT_MASK_KEY,
    .event = to770_input_event,
};

/* No pointer device is wired on the Thomson machines (only the game port,
 * driven by keys/joystick).  Registering an absolute pointer handler makes
 * qemu_input_is_absolute() true, so the GTK/SDL UI stays in absolute mode:
 * it does not grab the host pointer on the first click in the guest area,
 * and the pointer can freely reach the Machine/View menus.  The console
 * hides the cursor over the guest screen, but clicking the menu bar works. */
static void to770_abs_event(DeviceState *dev, QemuConsole *src,
                            QemuInputEvent *evt)
{
    (void)dev;
    (void)src;
    (void)evt;
}

static const QemuInputHandler to770_abs_handler = {
    .name = "to770-pointer-absolute",
    .mask = INPUT_EVENT_MASK_ABS | INPUT_EVENT_MASK_BTN,
    .event = to770_abs_event,
};

static const GraphicHwOps to770_gfx_ops = {
    .gfx_update = to770_gfx_update,
};

static void to770_video_realize(DeviceState *dev, Error **errp)
{
    To770VideoState *v = TO770_VIDEO(dev);

    v->con = qemu_graphic_console_create(dev, 0, &to770_gfx_ops, v);
    qemu_console_resize(v->con, TO770_SURF_W, TO770_SURF_H);
    v->input = qemu_input_handler_register(dev, &to770_input_handler);
    qemu_input_handler_activate(v->input);
    v->abs_input = qemu_input_handler_register(dev, &to770_abs_handler);
    qemu_input_handler_activate(v->abs_input);
    v->vblank = timer_new_ns(QEMU_CLOCK_VIRTUAL, to770_vblank, v);
    timer_mod(v->vblank,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 20 * 1000 * 1000LL);
    {
        const int64_t vstart = 64 * 47 + 7;
        const int64_t vend = vstart + 200 * 64;

        v->publish_phase = getenv("TO770_PUBLISH_START") ? vstart : vend;
        v->cycle_armed = false;
    }
    if (TO770_VIDEO(dev)->m && TO770_VIDEO(dev)->m->is_to8) {
        to770_video_owner = TO770_VIDEO(dev)->m;
        cpu6809_cycle_hook2 = to770_video_cycle_check;
        memcpy(TO770_VIDEO(dev)->m->frame_pal, TO770_VIDEO(dev)->m->palette,
               sizeof(TO770_VIDEO(dev)->m->frame_pal));
        TO770_VIDEO(dev)->m->frame_mode = 0;
        TO770_VIDEO(dev)->m->frame_page = 0;
        TO770_VIDEO(dev)->m->frame_border = 0;
        TO770_VIDEO(dev)->m->log_frame = 0;
        TO770_VIDEO(dev)->m->published_frame = -1;
        TO770_VIDEO(dev)->m->last_50hz_frame = -1;
        TO770_VIDEO(dev)->m->vchg_count = 0;
        TO770_VIDEO(dev)->m->rw_count = 0;
        TO770_VIDEO(dev)->m->rw_frame = -1;
    }
}

static void to770_video_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "Thomson TO7/70 video and keyboard";
    dc->realize = to770_video_realize;
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
}

static const TypeInfo to770_video_info = {
    .name = TYPE_TO770_VIDEO,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(To770VideoState),
    .class_init = to770_video_class_init,
};

static void to770_register_types(void)
{
    type_register_static(&to770_video_info);
}

type_init(to770_register_types);

DeviceState *to770_video_create(To770State *s)
{
    DeviceState *dev = qdev_new(TYPE_TO770_VIDEO);

    TO770_VIDEO(dev)->m = s;
    qdev_realize(dev, NULL, &error_fatal);
    return dev;
}


/* Dump the full composed surface (active area + border) as PPM, for
 * comparing the live window without a display backend. */
void to770_video_save_surface(To770State *s, const char *path)
{
    To770VideoState *v;
    FILE *f;
    int x, y;

    if (!s->video || !path || !path[0]) {
        return;
    }
    v = TO770_VIDEO(s->video);
    /* v->rgb is the surface composed at the last frame boundary: exactly
     * what the window shows.  Do not re-render here, a mid-frame replay
     * would show a different (incomplete) frame. */
    f = fopen(path, "wb");
    if (!f) {
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", TO770_SURF_W, TO770_SURF_H);
    for (y = 0; y < TO770_SURF_H; y++) {
        for (x = 0; x < TO770_SURF_W; x++) {
            uint32_t p = v->rgb[y * TO770_SURF_W + x];

            putc((p >> 16) & 0xff, f);
            putc((p >> 8) & 0xff, f);
            putc(p & 0xff, f);
        }
    }
    fclose(f);
}

void to770_video_save_frame(To770State *s, const char *path)
{
    if (s->video) {
        to770_video_save(TO770_VIDEO(s->video), path);
    }
}


/* VMState helpers: the video device owns the frame/rgb buffers and the
 * vblank timer, all mutable state that a snapshot must restore. */
/* Current published frame (palette indices, 640x200), for the clipboard
 * text copy. */
const uint8_t *to770_video_frame_ptr(To770State *s)
{
    if (!s || !s->video) {
        return NULL;
    }
    return TO770_VIDEO(s->video)->frame;
}

void to770_video_vmstate_save(To770State *s, QEMUFile *f)
{
    To770VideoState *v;

    if (!s || !s->video) {
        return;
    }
    v = TO770_VIDEO(s->video);
    qemu_put_buffer(f, v->frame, sizeof(v->frame));
    qemu_put_buffer(f, (const uint8_t *)v->rgb, sizeof(v->rgb));
    qemu_put_be32(f, v->frame_index);
    qemu_put_be64(f, (uint64_t)v->last_cycles);
    qemu_put_be64(f, (uint64_t)v->last_ns);
    timer_put(f, v->vblank);
}

void to770_video_vmstate_load(To770State *s, QEMUFile *f)
{
    To770VideoState *v;

    if (!s || !s->video) {
        return;
    }
    v = TO770_VIDEO(s->video);
    qemu_get_buffer(f, v->frame, sizeof(v->frame));
    qemu_get_buffer(f, (uint8_t *)v->rgb, sizeof(v->rgb));
    v->frame_index = qemu_get_be32(f);
    v->last_cycles = (int64_t)qemu_get_be64(f);
    v->last_ns = (int64_t)qemu_get_be64(f);
    v->cycle_armed = false;
    timer_get(f, v->vblank);
}
