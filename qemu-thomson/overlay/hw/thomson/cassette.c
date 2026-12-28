/*
 * Thomson cassette (.k7) playback.
 *
 * A .k7 image is the tape as logical bytes, not a waveform.  The wire
 * itself carries a self-clocked signal: every bit flips the level at its
 * boundary, and a 1 bit flips again in the middle of the bit.  The MO5
 * ROM writes exactly that from its SAVE routine at $F1AF (one BSR to the
 * toggle at each bit, a second one for a 1) and reads it back
 * differentially in $F168: wait for an edge, wait about 0.63 bit, then
 * compare the level with the one seen at the previous sample - equal is a
 * 1, flipped is a 0.  The reference pulsar-2_mo5.wav from DCMOK7 shows the
 * same signal (36.75 samples per bit, runs of one bit and of 0.46+0.52).
 *
 * Bytes are eight bits, MSB first, with no start or stop bit, and each
 * block on the tape is preceded by sixteen 0x01 bytes and separated from
 * the next one by a silence: the recorder leaves the data pin at 5 V
 * (high) there, which is the level the MO5 checks before loading.
 *
 * So load-time builds the symbol stream from the image (frames, leader and
 * the gaps between blocks) and the player turns a guest cycle position in
 * that stream into the level on the wire:
 *
 * - timed: the position follows the guest cycle counter from the moment the
 *   loader polls at its cadence, so the tape rolls at a constant speed even
 *   while the ROM is busy between two blocks;
 * - per_read: one symbol per cassette read, for ROMs with no timing to
 *   match.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/error-report.h"
#include "hw/core/cpu.h"
#include "system/address-spaces.h"
#include "cpu.h"
#include "to770.h"
#include "media.h"

/* One wire bit: an edge at the boundary, plus a mid-bit edge for a 1.
 * Silence holds the level: it is the gap between two blocks, where the
 * ROM must see no edge at all. */
enum { CASS_BIT0, CASS_BIT1, CASS_SILENCE };

/* Append the eight wire bits of one tape byte, most significant first. */
static void cass_frame_byte(GByteArray *bits, uint8_t b)
{
    int i;

    for (i = 7; i >= 0; i--) {
        guint8 v = (b >> i) & 1;

        g_byte_array_append(bits, &v, 1);
    }
}

/* The silence between two blocks: n bit periods with no edge. */
static void cass_gap(GByteArray *bits, unsigned n)
{
    guint8 silence = CASS_SILENCE;

    while (n--) {
        g_byte_array_append(bits, &silence, 1);
    }
}

/* Silence between two blocks, in bit periods.  The reference DCMOK7 .wav
 * leaves 61 ms (73 bits) there, but a .k7 carries no timing at all and the
 * MO5 prints "Found: <name>" before reading the next block at one character
 * per 50 Hz frame: 73 bits is not enough for that print, the ROM misses the
 * following leader and waits for an edge that never comes ("Error 60").
 * 400 bits (0.33 s) lets every block of the reference image load. */
static unsigned cass_gap_bits(void)
{
    const char *v = getenv("TO770_CASS_GAP_BITS");

    return v ? strtoul(v, NULL, 0) : 400;
}

/* Build the symbol stream: sixteen 0x01 leader bytes (the image stores the
 * first one as 0xDC), then the block (3c 5a type length payload checksum),
 * then a gap.  A block is recognised by its 3c 5a marker and validated by
 * the checksum: the payload summed with the checksum byte gives 0 modulo
 * 256 (Coulom).  The scan stops at the end-of-file record: the image also
 * carries the loaded program's own data after it (see docs/roms.md),
 * which the ROM's LOADM would read as another file and reject. */
static GByteArray *cass_build_bits(const uint8_t *d, gsize size,
                                   gsize *tail_off)
{
    GByteArray *bits = g_byte_array_new();
    gsize i = 0;
    int blocks = 0;
    int after_ff = 0;           /* the previous block ended a file */

    while (i + 6 < size) {
        gsize j, n, k, start;
        unsigned sum = 0;

        for (j = i; j + 5 < size; j++) {
            if (d[j] == 0x3c && d[j + 1] == 0x5a) {
                break;
            }
        }
        if (j + 5 >= size) {
            break;
        }
        /* A record of another type (the loaded program's own data, type
         * 0x3C in the reference images) is not a ROM block: its checksum is
         * not the ROM one, and everything from here on is the program's
         * tape.  Recognise it by the sixteen-byte leader in front. */
        if (d[j + 2] != 0x00 && d[j + 2] != 0x01 && d[j + 2] != 0xff &&
            j >= 16 && d[j - 16] == 0xdc) {
            gsize q, ok = 1;

            for (q = 1; q < 16; q++) {
                if (d[j - 16 + q] != 0x01) {
                    ok = 0;
                    break;
                }
            }
            if (ok) {
                i = j - 16;
                break;
            }
        }
        /* The length byte counts itself plus the payload; the last of the
         * length-1 bytes is the checksum, and payload+checksum sums to 0. */
        n = (d[j + 3] == 0) ? 256 : d[j + 3];
        if (j + 4 + n > size) {
            n = size - j - 4;
        }
        for (k = 0; k < n - 1; k++) {
            sum += d[j + 4 + k];
        }
        if ((sum & 0xff) != 0) {
            i = j + 2;              /* not a block, keep looking */
            continue;
        }
        /* A tape image can hold several files (a BASIC loader, then its
         * binary): every record that is not a ROM one (type 00/01/FF) is
         * the loaded program's private data, which follows the last end
         * record. */
        if (d[j + 2] != 0x00 && d[j + 2] != 0x01 && d[j + 2] != 0xff) {
            i = (j >= 16 && d[j - 16] == 0xdc) ? j - 16 : j;
            break;
        }
        /* the synchronisation header sits just before the sync marker */
        start = j;
        while (start > 0 && d[start - 1] == 0x01 && j - start < 16) {
            start--;
        }
        if (start > 0 && d[start - 1] == 0xdc) {
            start--;
        }
        /* A file boundary keeps the silence a recorded tape has there:
         * the MO6 reference .wav measures a 4 s gap between a BASIC loader
         * and the binary it loads (4801 bits), which is the window a user
         * needs to type RUN; the .k7 carries no timing at all. */
        cass_gap(bits, !blocks ? 1200 : after_ff ? 4801 : cass_gap_bits());
        /* The tape always carries sixteen 0x01 bytes there, whatever the
         * image kept: the 0xDC marker stands for the first of them. */
        for (k = start; k < j; k++) {
            cass_frame_byte(bits, d[k] == 0xdc ? 0x01 : d[k]);
        }
        for (k = j; k < j + 4 + n - 1; k++) {
            cass_frame_byte(bits, d[k]);
        }
        after_ff = (d[j + 2] == 0xff);
        blocks++;
        i = j + 4 + n - 1;
    }
    /* The raw image offset of the private tail is where DCMOTO's patched
     * byte device resumes after LOADM has consumed the ROM blocks. */
    if (tail_off) {
        *tail_off = i;
    }
    /* Serve the private region as waveform too: the original loaders of
     * games such as Pulsar II read it from the wire (the ROM's LOADM has
     * stopped the motor at the end record, so it does not see this tail). */
    if (i < size) {
        gsize m;

        cass_gap(bits, 3600);       /* the tape change / inter-file silence */
        while (i < size) {
            if (i + 18 <= size && d[i] == 0xdc &&
                d[i + 16] == 0x3c && d[i + 17] == 0x5a) {
                for (m = 0; m < 16; m++) {
                    cass_frame_byte(bits, 0x01);
                }
                i += 16;
                continue;
            }
            cass_frame_byte(bits, d[i]);
            i++;
        }
    }

    if (bits->len == 0) {
        g_byte_array_free(bits, TRUE);
        return NULL;
    }
    return bits;
}

/* TO7/70 cassette: the .k7 container is the byte stream the BIOS returns
 * after the LEP hardware demodulates the FSK.  On the wire the monitor's
 * K7$ routine expects an asynchronous frame per byte: start bit 0, eight
 * data bits LSB first, two stop bits 1, at 900 baud (1114 us).
 * MAME's thom_cas.cpp rebuilds the same stream from the .k7 blocks; port
 * that logic here so a .k7 loads through the real monitor ROM. */
static void to7_put_bit(GByteArray *bits, int b)
{
    guint8 v = b ? CASS_BIT1 : CASS_BIT0;
    g_byte_array_append(bits, &v, 1);
}

static void to7_put_byte(GByteArray *bits, uint8_t byte)
{
    int x;

    to7_put_bit(bits, 0);              /* start bit */
    for (x = 0; x < 8; x++) {
        to7_put_bit(bits, (byte >> x) & 1);   /* LSB first */
    }
    to7_put_bit(bits, 1);              /* two stop bits */
    to7_put_bit(bits, 1);
}

static void to7_fill_bits(GByteArray *bits, unsigned n, int bit)
{
    while (n--) {
        to7_put_bit(bits, bit);
    }
}

static void to7_fill_bytes(GByteArray *bits, unsigned n)
{
    while (n--) {
        to7_put_byte(bits, 0xff);
    }
}

static int popcount8(uint8_t v)
{
    int n = 0;

    while (v) {
        n += v & 1;
        v >>= 1;
    }
    return n;
}

static GByteArray *cass_build_bits_to7(const uint8_t *d, gsize size)
{
    GByteArray *bits = g_byte_array_new();
    gsize pos = 0;

    /* Skip to the first 0xff filler (DCMOTO's 0xdc marker is ignored by
     * MAME's loader too); the block loop then counts filler bytes it sees. */
    while (pos < size && d[pos] != 0xff) {
        pos++;
    }
    while (pos < size) {
        gsize filler = 0;
        gsize block_start;
        uint8_t typ;
        unsigned sz2, i;

        while (pos < size && popcount8(d[pos]) >= 5) {
            pos++;
            filler++;
        }
        if (pos + 4 > size) {
            pos -= filler;
            break;
        }
        block_start = pos;
        if (d[pos] != 0x01 || d[pos + 1] != 0x3c ||
            (d[pos + 2] != 0x00 && d[pos + 2] != 0x01 &&
             d[pos + 2] != 0xff)) {
            pos -= filler;
            break;
        }
        typ = d[pos + 2];
        sz2 = (unsigned)d[pos + 3] + 1;     /* size + checksum */
        if (pos + 4 + sz2 > size) {
            pos -= filler;
            break;
        }
        pos += 4 + sz2;
        if (typ == 0x00 || typ == 0xff) {
            to7_fill_bits(bits, 1000, 1);
        }
        to7_fill_bytes(bits, (unsigned)filler);
        for (i = 0; i < 4 + sz2; i++) {
            to7_put_byte(bits, d[block_start + i]);
        }
        if (typ == 0x00 || typ == 0xff) {
            to7_fill_bits(bits, 1000, 1);
        }
    }
    /* Trailing non-block bytes: emit raw bytes, keeping 0xff runs framed
     * like MAME's to7_k7_load trailing path (short files end cleanly). */
    while (pos < size) {
        gsize ff = 0;

        while (pos < size && d[pos] == 0xff) {
            pos++;
            ff++;
        }
        if (ff) {
            to7_fill_bytes(bits, (unsigned)ff);
        }
        if (pos < size) {
            to7_put_byte(bits, d[pos]);
            pos++;
        }
    }
    if (bits->len == 0) {
        g_byte_array_free(bits, TRUE);
        return NULL;
    }
    return bits;
}

/* Demodulate a .wav cassette image (DCMOTO ships them, DCMOK7 builds them).
 * The signal is the same self-clocked waveform, so the honest decoder is the
 * ROM's own $F168: wait for a front, wait 0.63 bit, compare the level with
 * the previous sample.  That gives the bit sequence whatever the recording
 * phase is; a run of more than four bit periods without a front is the
 * silence between blocks and becomes idle symbols. */
static GByteArray *cass_build_bits_from_wav(const uint8_t *raw, gsize size)
{
    GByteArray *bits = g_byte_array_new();
    const uint8_t *pcm = NULL;
    gsize n = 0, i, k, nedges = 0, maxedges;
    unsigned rate = 44100, bitsamp = 3;
    double spb, delay, t, last_bit_time;
    gsize *edges;
    guint8 zero = CASS_BIT0, one = CASS_BIT1, silence = CASS_SILENCE;
    int st44;

    if (size > 44 && !memcmp(raw, "RIFF", 4) && !memcmp(raw + 8, "WAVE", 4)) {
        gsize off;

        for (off = 12; off + 8 <= size; ) {
            guint32 len = raw[off + 4] | (raw[off + 5] << 8) |
                          (raw[off + 6] << 16) | (raw[off + 7] << 24);

            if (!memcmp(raw + off, "fmt ", 4) && off + 8 + 16 <= size) {
                rate = raw[off + 12] | (raw[off + 13] << 8) |
                       (raw[off + 14] << 16) | (raw[off + 15] << 24);
                bitsamp = raw[off + 22] | (raw[off + 23] << 8);
            } else if (!memcmp(raw + off, "data", 4)) {
                pcm = raw + off + 8;
                n = len;
                if (off + 8 + len > size) {
                    n = size - off - 8;
                }
                break;
            }
            off += 8 + len + (len & 1);
        }
    }
    if (!pcm || n < 100 || rate < 8000 || bitsamp != 8) {
        g_byte_array_free(bits, TRUE);
        return NULL;
    }
    spb = (double)rate / 1200.0;
    delay = 0.63 * spb;

    /* Every sign change is a front; the reference file is a few MB. */
    maxedges = n / 2 + 2;
    edges = g_new(gsize, maxedges);
    for (i = 1; i < n; i++) {
        if ((pcm[i] >= 128) != (pcm[i - 1] >= 128)) {
            edges[nedges++] = i;
        }
    }
    if (nedges < 8) {
        g_free(edges);
        g_byte_array_free(bits, TRUE);
        return NULL;
    }

    st44 = pcm[0] >= 128;
    t = 0.0;
    last_bit_time = 0.0;
    for (k = 0; k < nedges; k++) {
        double e = edges[k];
        double cur;

        if (e < t) {
            continue;
        }
        /* a long run before this front is the inter-block silence */
        if ((e - last_bit_time) / spb > 4.0) {
            unsigned gap = (unsigned)((e - last_bit_time) / spb) - 1;

            while (gap--) {
                g_byte_array_append(bits, &silence, 1);
            }
            last_bit_time = e - spb;   /* the front starts the next bit */
        }
        t = e + delay;
        cur = (t < (double)n && pcm[(gsize)t] >= 128) ? 1 : 0;
        if ((int)cur != st44) {
            st44 = (int)cur;
            g_byte_array_append(bits, &zero, 1);
        } else {
            g_byte_array_append(bits, &one, 1);
        }
        last_bit_time = e;
    }
    g_free(edges);
    if (bits->len == 0) {
        g_byte_array_free(bits, TRUE);
        return NULL;
    }
    return bits;
}

/* DCMOTO's .k7 images carry a patched loader using 0x11 0xF1 as a
 * "read next raw image byte" trap.  Recognise that stub in the image. */
static int cass_has_dcmoto_stub(const uint8_t *d, gsize size)
{
    static const uint8_t sig[] = {
        0xf6, 0x20, 0x45, 0x11, 0xf1, 0xf7, 0x20, 0x45
    };
    gsize i;

    for (i = 0; i + sizeof(sig) <= size; i++) {
        if (!memcmp(d + i, sig, sizeof(sig))) {
            return 1;
        }
    }
    return 0;
}

/* Serve the patched loader's 0x11 0xF1 trap from the raw image tail. */
static bool to770_cassette_dcmoto_byte(CPU6809State *env)
{
    To770State *s = (To770State *)current_machine;
    To770Cassette *c = s ? s->cass : NULL;

    if (!c || !c->dcmoto_patch) {
        return false;
    }
    env->a = (c->raw_pos < c->size) ? c->data[c->raw_pos++] : 0xff;
    thomson_media_activity(THOMSON_MEDIA_CASSETTE, 1);
    return true;
}

static void to770_cassette_trap(uint16_t pc);

static void to770_cassette_free(To770Cassette *c)
{
    if (!c) {
        return;
    }
    if (c->bits) {
        g_byte_array_unref(c->bits);
    }
    g_free(c->level);
    g_free(c->data);
    g_free(c);
}

/* Decode a .k7 or .wav image without touching the current tape. */
static To770Cassette *to770_cassette_open(To770State *s, const char *path,
                                          unsigned baud, int motor_line,
                                          char **errmsg)
{
    gchar *data = NULL;
    gsize size = 0;
    gsize tail_off = 0;
    To770Cassette *c;

    if (!path || !path[0]) {
        *errmsg = g_strdup("no cassette image");
        return NULL;
    }
    if (!g_file_get_contents(path, &data, &size, NULL) || size == 0) {
        *errmsg = g_strdup_printf("cannot read '%s'", path);
        g_free(data);
        return NULL;
    }
    c = g_new0(To770Cassette, 1);
    c->data = (uint8_t *)data;
    c->size = size;
    c->bits = NULL;
    c->act_byte = -1;
    c->nrz = !s->is_mo5 && !s->is_mo6 && !s->is_to8;
    if (size > 44 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WAVE", 4)) {
        /* A .wav is a waveform, never a .k7: the block scanner would find a
         * "3c 5a" pair in the PCM samples and build a nonsense stream. */
        if (c->nrz) {
            *errmsg = g_strdup("TO7/70 .wav playback is not implemented "
                               "(use a .k7 image)");
            to770_cassette_free(c);
            return NULL;
        }
        c->bits = cass_build_bits_from_wav((const uint8_t *)data, size);
    } else if (c->nrz) {
        c->bits = cass_build_bits_to7((const uint8_t *)data, size);
    } else {
        c->bits = cass_build_bits((const uint8_t *)data, size, &tail_off);
        c->raw_pos = tail_off;
        c->dcmoto_patch = cass_has_dcmoto_stub((const uint8_t *)data, size);
    }
    if (c->bits) {
        /* Level before each bit: a 0 bit flips it at its boundary, a 1 bit
         * flips twice (boundary and middle) and leaves it unchanged. */
        gsize i, n = c->bits->len;
        uint8_t p = 1;

        c->level = g_new(uint8_t, n + 1);
        c->level[0] = p;
        for (i = 0; i < n; i++) {
            /* silence is the idle level the recorder leaves on the data
             * pin: 5 V, i.e. high, and it resets the phase before the next
             * block (the MO5 checks that level before loading). */
            p = (c->bits->data[i] == CASS_SILENCE) ? 1
                : p ^ (c->bits->data[i] == CASS_BIT0);
            c->level[i + 1] = p;
        }
    }
    /* TO7/70: MAME's TO7_BIT_LENGTH is 1114 us; MO: 833 us at 1200 baud. */
    c->bit_ns = c->nrz ? 1114 : (int64_t)(1000000 / baud);
    if (getenv("TO770_CASS_BIT_NS")) {
        c->bit_ns = strtoll(getenv("TO770_CASS_BIT_NS"), NULL, 0);
    }
    c->motor_line = motor_line;
    c->motor = motor_line ? 0 : 1;
    c->last_ns = s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : 0;
    c->per_read = getenv("TO770_CASS_PER_READ") ? 1 : 0;
    fprintf(stderr, "cassette: %s, %zu bytes, %u baud, %u wire bits\n",
            path, size, baud, c->bits ? c->bits->len : 0);
    return c;
}

static void to770_cassette_replace(To770State *s, To770Cassette *c)
{
    To770Cassette *old = s->cass;

    s->cass = c;
    if (old) {
        if (old->fast && cpu6809_pc_hook == to770_cassette_trap) {
            cpu6809_pc_hook = NULL;
        }
        to770_cassette_free(old);
    }
    if (c->dcmoto_patch) {
        cpu6809_cass_byte_hook = to770_cassette_dcmoto_byte;
    } else if (cpu6809_cass_byte_hook == to770_cassette_dcmoto_byte) {
        cpu6809_cass_byte_hook = NULL;
    }
}

/* Load a .k7 image: keep the bytes, precompute the wire stream. */
void to770_cassette_load(To770State *s, const char *path, unsigned baud,
                         int motor_line)
{
    char *errmsg = NULL;
    To770Cassette *c = to770_cassette_open(s, path, baud, motor_line, &errmsg);

    if (!c) {
        error_report("cassette: %s", errmsg);
        g_free(errmsg);
        return;
    }
    to770_cassette_replace(s, c);
}

/* Change the cassette while the machine runs (GTK menu / HMP). */
bool to770_cassette_change(To770State *s, const char *path, char **errmsg)
{
    unsigned baud;
    int motor_line;
    To770Cassette *c;

    baud = (s->is_mo5 || s->is_mo6 || s->is_to8) ? 1200 : 900;
    motor_line = (s->is_mo5 || (!s->is_mo6 && !s->is_to8)) ? 1 : 0;
    c = to770_cassette_open(s, path, baud, motor_line, errmsg);
    if (!c) {
        return false;
    }
    to770_cassette_replace(s, c);
    if (getenv("TO770_CASS_FAST") && s->is_mo5) {
        to770_cassette_set_fast(s, 0xf168, 0x0045);
    }
    return true;
}

/* Choose the tape speed from the machine type and load TO770_K7. */
void to770_cassette_init(To770State *s)
{
    const char *path = getenv("TO770_K7");
    unsigned baud;

    if (!path || !path[0]) {
        return;
    }
    /* TO7/70 cassettes are 900 baud, the MO family 1200 baud. */
    baud = (s->is_mo5 || s->is_mo6 || s->is_to8) ? 1200 : 900;
    /* PIA0 CA2 is the cassette motor on the MO5 and on the TO7/70; the
     * other machines keep the free-running tape model for now. */
    to770_cassette_load(s, path, baud,
                        (s->is_mo5 || (!s->is_mo6 && !s->is_to8)) ? 1 : 0);
}

/* Level on the wire at a position given in bits plus a fraction of a bit.
 * A 0 bit is one boundary edge, a 1 bit is a boundary edge and a mid-bit
 * edge, silence is no edge at all.  The level is 1 when idle. */
static int cass_level(const To770Cassette *c, int64_t bit, int64_t frac)
{
    uint8_t sym;

    if (bit < 0 || bit >= (int64_t)c->bits->len) {
        return 1;                   /* end of tape: idle high */
    }
    sym = c->bits->data[bit];
    if (c->nrz) {
        return sym == CASS_SILENCE ? 1 : (sym == CASS_BIT1);
    }
    if (sym == CASS_SILENCE) {
        return 1;                   /* idle: no edge, data-in pin at 5 V */
    }
    if (sym == CASS_BIT0) {
        return c->level[bit] ^ 1;
    }
    /* CASS_BIT1: an edge at the boundary and another one mid-bit */
    return (frac * 2 < c->bit_ns) ? (c->level[bit] ^ 1) : c->level[bit];
}

/* Count each tape byte once for the activity LED and `info media`. */
static void cass_note_activity(To770Cassette *c, int64_t bit)
{
    int64_t byte = bit >> 3;

    if (bit < 0 || !c->bits || bit >= (int64_t)c->bits->len ||
        byte == c->act_byte) {
        return;
    }
    c->act_byte = byte;
    thomson_media_activity(THOMSON_MEDIA_CASSETTE, 1);
}

/* Current tape bit, or 0 when there is no tape (MAME returns 0 too). */
int to770_cassette_bit(To770State *s)
{
    THOMSON_ENV_FLAG(dbg_cass, "TO770_CASS_DEBUG");
    To770Cassette *c = s->cass;
    int64_t pos, bit, frac;
    int level;

    if (!c || !c->bits) {
        return 0;
    }
    if (c->per_read) {
        pos = c->pos_ns;
        c->pos_ns++;
        if (pos < 0 || pos >= (int64_t)c->bits->len) {
            return 1;
        }
        cass_note_activity(c, pos);
        level = (c->bits->data[pos] == CASS_BIT1) ? 1
              : (c->bits->data[pos] == CASS_BIT0) ? 0 : 1;
    } else if (c->motor_line) {
        int64_t cyc = s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : 0;
        int64_t delta = cyc - c->last_ns;

        if (delta < 0) {
            delta = 0;
        }
        /* The MO5 drives the cassette motor from PIA0 CA2: the ROM's
         * LOADM stops the tape when the file ends and the game restarts it
         * with SWI $22 just before reading its own blocks.  The tape
         * position only advances while the motor runs. */
        if (c->motor) {
            c->pos_ns += delta;
        }
        c->last_ns = cyc;
        pos = c->pos_ns;
        bit = pos / c->bit_ns;
        frac = pos - bit * c->bit_ns;
        if (c->motor) {
            cass_note_activity(c, bit);
        }
        level = cass_level(c, bit, frac);
    } else {
        int64_t cyc, delta;

        cyc = s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : 0;
        delta = cyc - c->last_ns;
        if (delta < 0) {
            delta = 0;
        }
        /* The loader polls the data pin every eleven cycles once it reads
         * for real; a presence check samples it far more sparsely, and must
         * see a steady high level.  Start the tape only when the reads come
         * at the loader's cadence. */
        if (delta <= 20) {
            if (c->dense < 1000) {
                c->dense++;
            }
        } else {
            c->dense = 0;
        }
        if (!c->started && c->dense > 100) {
            c->started = 1;
            c->start_cycle = cyc;
        }
        /* A real tape rolls at a constant speed as soon as it is playing:
         * the position follows the guest clock, including while the ROM is
         * busy between two blocks and does not poll at all.  Rewinding here
         * (as the first model did) replayed block 0 for ever. */
        if (c->started) {
            c->pos_ns = cyc - c->start_cycle;
        }
        c->last_ns = cyc;
        pos = c->pos_ns;
        bit = pos / c->bit_ns;
        frac = pos - bit * c->bit_ns;
        if (c->started) {
            cass_note_activity(c, bit);
        }
        level = cass_level(c, bit, frac);
    }
    if (dbg_cass) {
        static unsigned n;

        if (n++ < 200000) {
            fprintf(stderr, "cass cyc=%lld pos=%lld sym=%d lvl=%d pc=%04x\n",
                    (long long)(s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : -1),
                    (long long)c->pos_ns,
                    (int)(pos < (int64_t)c->bits->len ? c->bits->data[pos] : -1),
                    level, cpu6809_cur_pc & 0xffff);
        }
    }
    return level;
}

/* Fast load: answer the ROM's read-a-byte routine with the image bytes.
 * DCMOTO reads .k7 the same way (the format has no timing). */
static void to770_cassette_trap(uint16_t pc)
{
    To770State *s = (To770State *)current_machine;
    To770Cassette *c = s ? s->cass : NULL;
    CPU6809State *env;
    uint8_t b;

    if (!c || !c->fast || pc != c->trap_pc) {
        return;
    }
    env = cpu_env(s->cpu);
    if ((gsize)c->pos_ns >= c->size) {
        b = 0xff;
    } else {
        b = c->data[c->pos_ns];
        c->pos_ns++;
    }
    address_space_write(&address_space_memory, c->trap_var,
                        MEMTXATTRS_UNSPECIFIED, &b, 1);
    thomson_media_activity(THOMSON_MEDIA_CASSETTE, 1);
    env->a = b;
    env->pc = c->trap_pc + 0x18;   /* resume at the routine's RTS */
}

void to770_cassette_set_fast(To770State *s, uint16_t trap_pc, uint16_t var)
{
    if (!s->cass) {
        return;
    }
    s->cass->fast = 1;
    s->cass->trap_pc = trap_pc;
    s->cass->trap_var = var;
    s->cass->pos_ns = 0;
    cpu6809_pc_hook = to770_cassette_trap;
    fprintf(stderr, "cassette: fast load through $%04x (byte in $%04x)\n",
            trap_pc, var);
}

/* PIA0 CA2 drives the motor on the MO family: low = motor on. */
void to770_cassette_motor(To770State *s, int level)
{
    To770Cassette *c = s->cass;
    int64_t cyc;

    if (!c || !c->motor_line) {
        return;
    }
    cyc = s->cpu ? (int64_t)cpu_env(s->cpu)->cycles : 0;
    /* Freeze the current position at the exact cycle the motor stops. */
    if (c->motor) {
        int64_t delta = cyc - c->last_ns;
        if (delta > 0) {
            c->pos_ns += delta;
        }
    }
    c->last_ns = cyc;
    c->motor = level ? 0 : 1;
}
