/*
 * Thomson host clipboard integration.
 *
 *  - Ctrl+Alt+V: paste the host text clipboard as key presses through the
 *    emulated keyboard matrix (to770_paste_start drives the matrix, so it
 *    works for MO5/MO6/TO7/TO8/TO9+ with the French AZERTY layout).
 *  - Ctrl+Alt+C: copy the text displayed on screen.  The Thomson machines
 *    have no hardware text mode: BASIC draws an 8x8 character set into the
 *    bitmap video RAM.  The font table lives in the machine ROM (monitor,
 *    BASIC or MC6846 ROM depending on the model); it is located at runtime
 *    by its 'A'/'B' glyph signature and used to match the 8x8 cells of the
 *    current framebuffer.  40-column (doubled horizontally) and 80-column
 *    layouts are both tried; the best match wins.
 *
 * The GTK clipboard is used when the GTK display is active (the default
 * launchers); with -display none / sdl the text is still decoded for
 * TO770_COPY_DEBUG but no host clipboard is touched.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "to770.h"

#ifdef CONFIG_GTK
#include <gtk/gtk.h>
#endif

#define SCREEN_W 640
#define SCREEN_H 200
#define FONT_FIRST 32
#define FONT_LAST  126
#define FONT_ENTRIES (FONT_LAST - FONT_FIRST + 1)

/* Glyph rows of 'A' then 'B' in the ROM font tables (bottom-to-top byte
 * order in the ROM; every Thomson machine uses the same 8x8 font). */
static const uint8_t font_sig[16] = {
    0x42, 0x42, 0x7e, 0x42, 0x24, 0x18, 0x00, 0x00,
    0x7e, 0x22, 0x22, 0x3c, 0x22, 0x7c, 0x00, 0x00,
};

static const uint8_t *find_font_rom(const uint8_t *buf, size_t size)
{
    size_t base_off = 0;
    size_t i;

    if (!buf || size < sizeof(font_sig)) {
        return NULL;
    }
    /* 'A' is entry (65 - 32); the signature starts one byte into its
     * 8-byte cell (leading blank row in this ROM layout). */
    base_off = (65 - FONT_FIRST) * 8 + 1;
    if (size < base_off + 16) {
        return NULL;
    }
    for (i = 0; i + sizeof(font_sig) <= size; i++) {
        if (memcmp(buf + i, font_sig, sizeof(font_sig)) == 0) {
            if (i < base_off ||
                i - base_off + FONT_ENTRIES * 8 > size) {
                continue;
            }
            return buf + i - base_off;
        }
    }
    return NULL;
}

static const uint8_t *to770_find_font(To770State *s)
{
    const uint8_t *p;

    if (!s) {
        return NULL;
    }
    if (s->bios) {
        p = find_font_rom(s->bios, 0x4000);
        if (p) {
            return p;
        }
    }
    if (s->soft_rom && s->soft_rom_size) {
        p = find_font_rom(s->soft_rom, s->soft_rom_size);
        if (p) {
            return p;
        }
    }
    if (s->monitor[0] != 0xff) {
        p = find_font_rom(s->monitor, sizeof(s->monitor));
        if (p) {
            return p;
        }
    }
    p = find_font_rom(s->timer_rom, sizeof(s->timer_rom));
    return p;
}

/* Normalize a ROM glyph: strip leading/trailing zero rows.  The displayed
 * cell is the vertical reverse of this sequence. */
static int glyph_trim(const uint8_t *g, uint8_t out[8])
{
    int a = 0, b = 8, n;

    while (a < b && g[a] == 0) {
        a++;
    }
    while (b > a && g[b - 1] == 0) {
        b--;
    }
    n = b - a;
    memcpy(out, g + a, n);
    return n;
}

static bool cell_matches_glyph(const uint8_t cell[8], int cell_len,
                               const uint8_t *g, int glen)
{
    int i;

    if (cell_len != glen) {
        return false;
    }
    for (i = 0; i < glen; i++) {
        if (cell[i] != g[glen - 1 - i]) {
            return false;
        }
    }
    return true;
}

static char cell_decode(const uint8_t *font, const uint8_t cell[8],
                        int cell_len, bool *matched)
{
    uint8_t g[8];
    int ch, glen;

    *matched = false;
    if (cell_len == 0) {
        return ' ';
    }
    for (ch = FONT_FIRST; ch <= FONT_LAST; ch++) {
        glen = glyph_trim(font + (ch - FONT_FIRST) * 8, g);
        if (cell_matches_glyph(cell, cell_len, g, glen)) {
            *matched = true;
            return (char)ch;
        }
    }
    return '?';
}

typedef struct DecodedText {
    char *text;
    int matched;
    int missed;
    int chars;
} DecodedText;

/* Decode one grid (40 columns doubled or 80 columns single width). */
static DecodedText decode_grid(const uint8_t *frame, const uint8_t *font,
                               int cols, int cellw, int step, uint8_t bg)
{
    DecodedText res = { NULL, 0, 0, 0 };
    int rows = SCREEN_H / 8;
    GString *out = g_string_new(NULL);
    int row, col;

    for (row = 0; row < rows; row++) {
        for (col = 0; col < cols; col++) {
            uint8_t cell[8];
            uint8_t trim[8];
            int a = 0, b = 8, len, y;
            bool matched;
            char c;

            for (y = 0; y < 8; y++) {
                int k;
                uint8_t v = 0;

                for (k = 0; k < 8; k++) {
                    int x = col * cellw + k * step;

                    if (frame[(row * 8 + y) * SCREEN_W + x] != bg) {
                        v |= 1 << (7 - k);
                    }
                }
                cell[y] = v;
            }
            while (a < b && cell[a] == 0) {
                a++;
            }
            while (b > a && cell[b - 1] == 0) {
                b--;
            }
            len = b - a;
            memcpy(trim, cell + a, len);
            c = cell_decode(font, trim, len, &matched);
            if (len > 0) {
                res.chars++;
                if (matched) {
                    res.matched++;
                } else {
                    res.missed++;
                }
            }
            g_string_append_c(out, c);
        }
        /* Trim trailing spaces on each screen line. */
        while (out->len > 0 && out->str[out->len - 1] == ' ') {
            out->str[--out->len] = 0;
        }
        if (row != rows - 1) {
            g_string_append_c(out, '\n');
        }
    }
    /* Drop trailing empty lines. */
    while (out->len > 0 && out->str[out->len - 1] == '\n') {
        out->str[--out->len] = 0;
    }
    res.text = g_string_free(out, false);
    return res;
}

static char *to770_copy_screen_text(To770State *s)
{
    const uint8_t *frame = to770_video_frame_ptr(s);
    const uint8_t *font;
    int counts[16] = { 0 };
    uint8_t c1 = 0, c2 = 1;
    int i, n1 = 0, n2 = 0;
    DecodedText best = { NULL, 0, 0, 0 };
    static const int modes[2][3] = {
        { 40, 16, 2 },          /* 40 columns, 320-dot mode doubled */
        { 80, 8, 1 },           /* 80 columns, 640-dot mode */
    };

    if (!frame) {
        return NULL;
    }
    font = to770_find_font(s);
    if (!font) {
        return NULL;
    }
    for (i = 0; i < SCREEN_W * SCREEN_H; i++) {
        counts[frame[i] & 15]++;
    }
    for (i = 0; i < 16; i++) {
        if (counts[i] > n1) {
            n2 = n1;
            c2 = c1;
            n1 = counts[i];
            c1 = i;
        } else if (counts[i] > n2) {
            n2 = counts[i];
            c2 = i;
        }
    }
    if (n2 == 0) {              /* single-colour screen: nothing to copy */
        return NULL;
    }

    for (i = 0; i < 2; i++) {
        int m;
        uint8_t bgs[2] = { c1, c2 };

        for (m = 0; m < 2; m++) {
            DecodedText d = decode_grid(frame, font, modes[m][0], modes[m][1],
                                        modes[m][2], bgs[i]);
            int score = d.matched * 2 - d.missed;

            if (!best.text || score > best.matched * 2 - best.missed) {
                g_free(best.text);
                best = d;
            } else {
                g_free(d.text);
            }
        }
    }
    /* Reject graphics screens (or a blank text screen): a real text screen
     * has mostly recognised glyphs. */
    if (!best.text || best.matched < 2 ||
        (best.missed > 2 && best.matched < best.missed * 2)) {
        g_free(best.text);
        return NULL;
    }
    return best.text;
}

#ifdef CONFIG_GTK
static void paste_text_received(GtkClipboard *clipboard, const gchar *text,
                                gpointer data)
{
    To770State *s = data;

    (void)clipboard;
    if (!s || !text || !text[0]) {
        fprintf(stderr, "clipboard: empty host clipboard\n");
        return;
    }
    to770_paste_start(s, text);
}

static bool gtk_clipboard_ready(void)
{
    return gdk_display_get_default() != NULL;
}

void to770_clipboard_paste(To770State *s)
{
    if (!gtk_clipboard_ready()) {
        fprintf(stderr, "clipboard: GTK display not active "
                        "(start with -display gtk)\n");
        return;
    }
    gtk_clipboard_request_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                               paste_text_received, s);
}

void to770_clipboard_copy(To770State *s)
{
    char *text;

    if (!s) {
        return;
    }
    text = to770_copy_screen_text(s);
    if (!text) {
        fprintf(stderr, "clipboard: no text screen found\n");
        return;
    }
    if (getenv("TO770_COPY_DEBUG")) {
        fprintf(stderr, "clipboard text (%zu chars):\n%s\n",
                strlen(text), text);
    }
    if (!gtk_clipboard_ready()) {
        fprintf(stderr, "clipboard: GTK display not active "
                        "(start with -display gtk)\n");
        g_free(text);
        return;
    }
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                           text, -1);
    fprintf(stderr, "clipboard: copied %zu characters\n", strlen(text));
    g_free(text);
}
#else
void to770_clipboard_paste(To770State *s)
{
    (void)s;
    fprintf(stderr, "clipboard: built without GTK support\n");
}

void to770_clipboard_copy(To770State *s)
{
    char *text = to770_copy_screen_text(s);

    if (!text) {
        fprintf(stderr, "clipboard: no text screen found\n");
        return;
    }
    if (getenv("TO770_COPY_DEBUG")) {
        fprintf(stderr, "clipboard text (%zu chars):\n%s\n",
                strlen(text), text);
    }
    fprintf(stderr, "clipboard: built without GTK support\n");
    g_free(text);
}
#endif
