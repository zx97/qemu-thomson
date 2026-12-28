/*
 * SDDRIVE controller (Daniel Coulom) - AT28C64 EEPROM + GAL SPI interface.
 *
 * The controller is the real one: its 6809 firmware (sddrive_control.bin)
 * runs unchanged and simulates a Thomson floppy controller on top of a
 * FAT-formatted SD card.  This model implements the hardware the firmware
 * talks to:
 *
 *   - the EEPROM, whose first 1792 bytes are mapped read-only over the
 *     monitor ROM at $E000-$E6FF when the extension is selected;
 *   - the SD interface at $E7BF: every access clocks one bit, the byte
 *     written drives MOSI (D0) and the byte read returns MISO on D7
 *     (the other bits read high, like the pulled-up bus);
 *   - a virtual SD card living in RAM, exposed through the SPI command
 *     set (CMD0/8/55/41/58/17/18/12/24) and backed by a FAT16 image built
 *     from the sddrive.sel program and the .sd file given on the command
 *     line.
 *
 * Hardware reference: https://dcmoto.pages-perso.free.fr/bricolage/sddrive/
 * The CPLD re-implementation used for the address decode is
 * Thomson-SDDRIVE-MusiqueJeu.v (f1ac0/Thomson).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "cpu.h"
#include "system/address-spaces.h"
#include "exec/memattrs.h"
#include "to770.h"
#include "media.h"

#define SDD_EEPROM_SIZE 0x800
#define SDD_SECTOR      512
#define SDD_SPC         4           /* 2 KB clusters */
#define SDD_RESERVED    1
#define SDD_NUM_FATS    2
#define SDD_ROOT_ENTRIES 512
#define SDD_PART_START  1

/* ------------------------------------------------------------------ */
/* Virtual SD card: FAT16 image built in RAM                          */
/* ------------------------------------------------------------------ */

typedef struct SddFil {
    char name[12];              /* 8.3, upper case, space padded */
    const uint8_t *data;
    size_t size;
} SddFil;

static void sdd_wr16(uint8_t *p, unsigned v)
{
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
}

static void sdd_wr32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff;
    p[3] = (v >> 24) & 0xff;
}

/* Build the 8.3 name field from a file name: base (8) + ext (3). */
static void sdd_83_name(const char *path, char out[12])
{
    const char *base = strrchr(path, '/');
    const char *dot;
    unsigned i;

    base = base ? base + 1 : path;
    dot = strrchr(base, '.');
    memset(out, ' ', 11);
    out[11] = 0;

    for (i = 0; i < 8 && base[i] && base + i != dot; i++) {
        char c = g_ascii_toupper(base[i]);
        out[i] = g_ascii_isalnum(c) || c == '-' || c == '_' ? c : '_';
    }
    if (dot) {
        for (i = 0; i < 3 && dot[1 + i]; i++) {
            char c = g_ascii_toupper(dot[1 + i]);
            out[8 + i] = g_ascii_isalnum(c) || c == '-' || c == '_' ? c : '_';
        }
    }
}

/* Build the card image.  Returns the image size in bytes (0 on error). */
static uint8_t *sdd_build_card(const SddFil *files, int nfiles, size_t *out_len,
                               char *err, size_t errlen)
{
    uint32_t part_sectors, fat_size, clusters, root_sectors, data_start;
    uint32_t need_sectors = 0;
    uint32_t first_cluster, next_cluster;
    uint8_t *img;
    uint8_t *fat;
    uint8_t *root;
    int i;
    unsigned c;

    root_sectors = SDD_ROOT_ENTRIES * 32 / SDD_SECTOR;
    for (i = 0; i < nfiles; i++) {
        unsigned long n = (files[i].size + SDD_SPC * SDD_SECTOR - 1) /
                          (SDD_SPC * SDD_SECTOR);
        need_sectors += (uint32_t)MAX(n, 1) * SDD_SPC;
    }

    /* Solve the FAT16 geometry: partition sector count, FAT size, clusters. */
    part_sectors = SDD_RESERVED + 2 * root_sectors + need_sectors + 1024;
    fat_size = (part_sectors / SDD_SPC) * 2 / SDD_SECTOR + 2;
    for (;;) {
        uint32_t data_sectors = part_sectors - SDD_RESERVED -
                                SDD_NUM_FATS * fat_size - root_sectors;
        uint32_t c2 = data_sectors / SDD_SPC;
        uint32_t fs = (c2 + 2) * 2 / SDD_SECTOR + 1;

        if (fs <= fat_size) {
            clusters = c2;
            break;
        }
        fat_size = fs;
    }
    if (clusters < 16) {
        snprintf(err, errlen, "card too small");
        return NULL;
    }

    data_start = SDD_PART_START + SDD_RESERVED + SDD_NUM_FATS * fat_size +
                 root_sectors;
    img = g_malloc0((size_t)(SDD_PART_START + part_sectors) * SDD_SECTOR);
    fat = g_malloc0((size_t)fat_size * SDD_SECTOR);
    root = g_malloc0((size_t)root_sectors * SDD_SECTOR);

    sdd_wr16(fat + 0, 0xFFF8);
    sdd_wr16(fat + 2, 0xFFFF);

    next_cluster = 2;
    for (i = 0; i < nfiles; i++) {
        unsigned nclust = MAX((files[i].size + SDD_SPC * SDD_SECTOR - 1) /
                              (SDD_SPC * SDD_SECTOR), 1);
        uint8_t *ent = root + i * 32;
        unsigned j;

        first_cluster = next_cluster;
        for (j = 0; j < nclust; j++) {
            uint32_t cl = first_cluster + j;
            sdd_wr16(fat + cl * 2, j + 1 < nclust ? cl + 1 : 0xFFFF);
        }
        next_cluster += nclust;
        if (next_cluster > clusters + 2) {
            snprintf(err, errlen, "clusters exhausted");
            g_free(img);
            g_free(fat);
            g_free(root);
            return NULL;
        }

        memcpy(ent, files[i].name, 11);
        ent[11] = 0x20;
        sdd_wr16(ent + 26, first_cluster);
        sdd_wr32(ent + 28, files[i].size);

        for (j = 0; j < nclust; j++) {
            uint32_t lba = data_start + (first_cluster + j - 2) * SDD_SPC;
            size_t off = (size_t)j * SDD_SPC * SDD_SECTOR;
            size_t len = MIN((size_t)SDD_SPC * SDD_SECTOR,
                             files[i].size - MIN(off, files[i].size));
            memcpy(img + (size_t)lba * SDD_SECTOR,
                   files[i].data + off, len);
        }
    }

    /* FAT copies. */
    for (c = 0; c < SDD_NUM_FATS; c++) {
        memcpy(img + (size_t)(SDD_PART_START + SDD_RESERVED + c * fat_size) *
               SDD_SECTOR, fat, (size_t)fat_size * SDD_SECTOR);
    }
    /* Root directory. */
    memcpy(img + (size_t)(SDD_PART_START + SDD_RESERVED +
                          SDD_NUM_FATS * fat_size) * SDD_SECTOR,
           root, (size_t)root_sectors * SDD_SECTOR);

    /* Volume boot record. */
    {
        uint8_t *vbr = img + (size_t)SDD_PART_START * SDD_SECTOR;

        vbr[0] = 0xeb; vbr[1] = 0x3c; vbr[2] = 0x90;
        memcpy(vbr + 3, "MSDOS5.0", 8);
        sdd_wr16(vbr + 11, SDD_SECTOR);
        vbr[13] = SDD_SPC;
        sdd_wr16(vbr + 14, SDD_RESERVED);
        vbr[16] = SDD_NUM_FATS;
        sdd_wr16(vbr + 17, SDD_ROOT_ENTRIES);
        sdd_wr16(vbr + 19, part_sectors < 65536 ? part_sectors : 0);
        vbr[21] = 0xF8;
        sdd_wr16(vbr + 22, fat_size);
        sdd_wr16(vbr + 24, 32);
        sdd_wr16(vbr + 26, 2);
        sdd_wr32(vbr + 28, SDD_PART_START);
        sdd_wr32(vbr + 32, part_sectors < 65536 ? 0 : part_sectors);
        vbr[36] = 0x80;
        vbr[38] = 0x29;
        vbr[39] = 0x34; vbr[40] = 0x12;
        memcpy(vbr + 43, "SDDRIVE    ", 11);
        memcpy(vbr + 54, "FAT16   ", 8);
        vbr[510] = 0x55; vbr[511] = 0xaa;
    }
    /* Master boot record. */
    {
        uint8_t *mbr = img;
        uint8_t *p = mbr + 0x1BE;

        mbr[0] = 0xfa; mbr[1] = 0x33; mbr[2] = 0xc0;
        p[0] = 0x80;
        p[4] = 0x06;
        sdd_wr32(p + 8, SDD_PART_START);
        sdd_wr32(p + 12, part_sectors);
        mbr[510] = 0x55; mbr[511] = 0xaa;
    }

    g_free(fat);
    g_free(root);
    *out_len = (size_t)(SDD_PART_START + part_sectors) * SDD_SECTOR;
    return img;
}

/* ------------------------------------------------------------------ */
/* SD SPI protocol                                                    */
/* ------------------------------------------------------------------ */

/* Command indexes (the command byte is 0x40 | index). */
#define SD_CMD0     0
#define SD_CMD8     8
#define SD_CMD9     9
#define SD_CMD12    12
#define SD_CMD13    13
#define SD_CMD16    16
#define SD_CMD17    17
#define SD_CMD18    18
#define SD_CMD24    24
#define SD_CMD55    55
#define SD_CMD58    58
#define SD_ACMD41   41
#define SD_ACMD51   51

static inline void sdd_queue_byte(Sddrive *d, uint8_t v)
{
    if (d->out_count < SDD_OUTQ_SIZE) {
        d->outq[(d->out_head + d->out_count) % SDD_OUTQ_SIZE] = v;
        d->out_count++;
    }
}

static void sdd_queue_data(Sddrive *d, const uint8_t *p, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        sdd_queue_byte(d, p[i]);
    }
}

static uint8_t sdd_pop_byte(Sddrive *d)
{
    uint8_t v;

    if (d->out_count == 0) {
        return 0xFF;
    }
    v = d->outq[d->out_head];
    d->out_head = (d->out_head + 1) % SDD_OUTQ_SIZE;
    d->out_count--;
    return v;
}

/* Queue a data block: token, payload, two CRC bytes. */
static void sdd_queue_block(Sddrive *d, uint32_t block)
{
    const uint8_t *data;

    sdd_queue_byte(d, 0xFE);
    if (d->card && block < d->card_blocks) {
        data = d->card + (size_t)block * SDD_SECTOR;
        sdd_queue_data(d, data, SDD_SECTOR);
        thomson_media_activity(THOMSON_MEDIA_SD, SDD_SECTOR);
    } else {
        int i;
        for (i = 0; i < SDD_SECTOR; i++) {
            sdd_queue_byte(d, 0xFF);
        }
    }
    sdd_queue_byte(d, 0xFF);
    sdd_queue_byte(d, 0xFF);
}

/* Keep one or two blocks queued while a multi-block read is running. */
static void sdd_refill(Sddrive *d)
{
    while (d->multi && d->out_count < 3 * (SDD_SECTOR + 3)) {
        sdd_queue_block(d, d->multi_block++);
    }
}

static void sdd_card_cmd(Sddrive *d, uint8_t idx, uint32_t arg)
{
    if (d->log) {
        uint8_t base[4] = { 0, 0, 0, 0 };

        address_space_read(&address_space_memory, 0x6051,
                           MEMTXATTRS_UNSPECIFIED, base, 4);
        fprintf(stderr, "sddrive: CMD%u arg=%08x base=%02x%02x%02x%02x\n",
                idx, arg, base[0], base[1], base[2], base[3]);
    }
    switch (idx) {
    case SD_CMD0:
        d->multi = 0;
        d->out_count = 0;
        d->out_head = 0;
        d->state = 0;
        sdd_queue_byte(d, 0x01);
        break;
    case SD_CMD8:
        sdd_queue_byte(d, 0x00);
        /* R7: voltage accepted, check pattern. */
        sdd_queue_byte(d, 0x00);
        sdd_queue_byte(d, 0x00);
        sdd_queue_byte(d, 0x01);
        sdd_queue_byte(d, 0xAA);
        break;
    case SD_CMD9: {
        /* CSD: 16 bytes.  SDHC v2.0, capacity from the card size. */
        uint8_t csd[16];

        memset(csd, 0, sizeof(csd));
        csd[0] = 0x40;                      /* CSD_STRUCTURE 2.0 */
        csd[1] = 0x0E;                      /* TAAC */
        csd[2] = 0x00;                      /* NSAC */
        csd[3] = 0x32;                      /* TRAN_SPEED 25 MHz */
        {
            uint32_t csize = d->card_blocks / 1024;
            csd[7] = (csize >> 16) & 0x3F;
            csd[8] = (csize >> 8) & 0xFF;
            csd[9] = csize & 0xFF;
        }
        csd[14] = 0x01;                     /* CRC (not checked) */
        sdd_queue_byte(d, 0x00);
        sdd_queue_byte(d, 0xFE);
        sdd_queue_data(d, csd, sizeof(csd));
        sdd_queue_byte(d, 0xFF);
        sdd_queue_byte(d, 0xFF);
        break;
    }
    case SD_CMD12:
        d->multi = 0;
        d->out_count = 0;
        d->out_head = 0;
        sdd_queue_byte(d, 0x00);
        break;
    case SD_CMD13:
        sdd_queue_byte(d, 0x00);
        sdd_queue_byte(d, 0x00);
        break;
    case SD_CMD16:
        sdd_queue_byte(d, 0x00);
        break;
    case SD_CMD17:
        d->multi = 0;
        sdd_queue_byte(d, 0x00);
        sdd_queue_block(d, arg);
        break;
    case SD_CMD18:
        d->multi = 1;
        d->multi_block = arg;
        sdd_queue_byte(d, 0x00);
        sdd_refill(d);
        break;
    case SD_CMD24:
        /* Single block write: the payload is collected in process_byte(). */
        d->wblock = arg;
        d->wstate = 1;                    /* waiting for a data token */
        d->wcount = 0;
        sdd_queue_byte(d, 0x00);
        break;
    case SD_CMD55:
        sdd_queue_byte(d, 0x00);
        break;
    case SD_CMD58:
        /* OCR: power up done, SDHC (CCS = 1). */
        sdd_queue_byte(d, 0x00);
        sdd_queue_byte(d, 0xC0);
        sdd_queue_byte(d, 0xFF);
        sdd_queue_byte(d, 0x80);
        sdd_queue_byte(d, 0x00);
        break;
    case SD_ACMD41:
        sdd_queue_byte(d, 0x00);
        break;
    case SD_ACMD51:
        sdd_queue_byte(d, 0x00);
        break;
    default:
        sdd_queue_byte(d, 0x00);
        break;
    }
}

/* A host write-data byte has been clocked in (CMD24 payload/CRC). */
static void sdd_write_byte(Sddrive *d, uint8_t b)
{
    if (d->wstate == 1) {
        if (b == 0xFE) {
            d->wstate = 2;
            d->wcount = 0;
        }
        return;
    }
    if (d->wstate == 2) {
        if (d->wcount < SDD_SECTOR) {
            /* Payload byte that will be stored once complete. */
            d->wbuf[d->wcount++] = b;
            return;
        }
        d->wcount++;
        if (d->wcount == SDD_SECTOR + 2) {
            /* Two CRC bytes consumed: commit and answer. */
            if (d->card && d->wblock < d->card_blocks) {
                memcpy(d->card + (size_t)d->wblock * SDD_SECTOR, d->wbuf,
                       SDD_SECTOR);
                thomson_media_activity(THOMSON_MEDIA_SD, SDD_SECTOR);
            }
            d->wstate = 0;
            sdd_queue_byte(d, 0x05);           /* data accepted */
            sdd_queue_byte(d, 0xFF);           /* ready, not busy */
        }
        return;
    }
}

/* One SCK pulse: sample MOSI, return MISO.
 *
 * Command framing is bit-oriented, like a real SD card: the card idles
 * with MOSI high and starts a 48-bit frame on the first low bit (start
 * bit), then expects the transmission bit (1), 6 command bits, 32
 * argument bits, 7 CRC bits and the end bit.  This resynchronises the
 * command byte boundary after any stray clock (the SDMOTO host toggles
 * SCK while reconfiguring DDRA), instead of shifting every byte. */
static int sdd_spi_clock(Sddrive *d, int mosi)
{
    int bit = mosi & 1;
    int miso;

    if (d->out_bits >= 8) {
        if (d->multi && d->out_count < 2 * (SDD_SECTOR + 3)) {
            sdd_queue_block(d, d->multi_block++);
        }
        d->out_byte = sdd_pop_byte(d);
        d->out_bits = 0;
    }
    miso = (d->out_byte >> (7 - d->out_bits)) & 1;
    d->out_bits++;

    if (d->wstate != 0) {
        d->in_byte = (uint8_t)((d->in_byte << 1) | bit);
        d->in_bits++;
        if (d->in_bits == 8) {
            d->in_bits = 0;
            sdd_write_byte(d, d->in_byte);
        }
    } else if (d->state == 0) {
        if (bit == 0) {
            d->state = 1;
            d->cmd_sr = 0;
            d->cmd_bits = 0;
        }
    } else {
        d->cmd_sr = (d->cmd_sr << 1) | (uint64_t)bit;
        d->cmd_bits++;
        if (d->cmd_bits == 47) {
            uint8_t tx = (d->cmd_sr >> 46) & 1;
            uint8_t idx = (d->cmd_sr >> 40) & 0x3f;
            uint32_t arg = (d->cmd_sr >> 8) & 0xffffffffu;

            d->state = 0;
            if (tx) {
                /* The response starts on the next byte boundary. */
                d->out_bits = 8;
                d->in_bits = 0;
                sdd_card_cmd(d, idx, arg);
            }
        }
    }
    return miso;
}

/* ------------------------------------------------------------------ */
/* Device                                                             */
/* ------------------------------------------------------------------ */

uint8_t sddrive_reg_read(To770State *s)
{
    Sddrive *d = &s->sdd;

    if (!d->present || !d->selected) {
        return 0xFF;
    }
    return 0x7F | (sdd_spi_clock(d, 1) << 7);
}

void sddrive_reg_write(To770State *s, uint8_t value)
{
    Sddrive *d = &s->sdd;

    if (!d->present || !d->selected) {
        return;
    }
    sdd_spi_clock(d, value & 1);
}

/* Read from the EEPROM window $E000-$E6FF when selected. */
int sddrive_eeprom_read(To770State *s, hwaddr off, uint8_t *value)
{
    Sddrive *d = &s->sdd;

    if (!d->present || !d->selected || off >= 0x700) {
        return 0;
    }
    if (d->trace && d->trace_count < 200) {
        d->trace_count++;
        fprintf(stderr, "sddrom %04x pc=%04x\n", (unsigned)(0xE000 + off),
                s->cpu ? (unsigned)cpu_env(s->cpu)->pc : 0);
    }
    *value = d->eeprom[off];
    return 1;
}

static int sdd_load_file(const char *path, uint8_t **out, size_t *len,
                         char *err, size_t errlen)
{
    GError *gerr = NULL;

    if (!path) {
        snprintf(err, errlen, "no path");
        return -1;
    }
    if (!g_file_get_contents(path, (gchar **)out, len, &gerr)) {
        snprintf(err, errlen, "%s", gerr->message);
        g_error_free(gerr);
        return -1;
    }
    return 0;
}

void sddrive_init(To770State *s)
{
    Sddrive *d = &s->sdd;
    const char *eeprom_path = getenv("TO770_SDD_EEPROM");
    const char *sel_path = getenv("TO770_SDD_SEL");
    const char *sd_path = getenv("TO770_SDD");
    uint8_t *eeprom = NULL, *sel = NULL, *sd = NULL;
    size_t eeprom_len = 0, sel_len = 0, sd_len = 0;
    char err[256];
    SddFil files[2];
    int nfiles = 0;
    uint8_t *card;

    /* The controller is optional: no TO770_SDD / TO770_SDD_EEPROM means the
     * machine has no extension card, exactly like an unmodified TO8D. */
    if (!(sd_path && sd_path[0]) && !(eeprom_path && eeprom_path[0])) {
        return;
    }
    if (!eeprom_path) {
        eeprom_path = "testdata/sddrive/sddrive_control.bin";
    }
    if (!sel_path) {
        sel_path = "testdata/sddrive/sddrive.sel";
    }
    if (sdd_load_file(eeprom_path, &eeprom, &eeprom_len, err, sizeof(err))) {
        error_report("sddrive: cannot read EEPROM '%s': %s",
                     eeprom_path, err);
        return;
    }
    if (eeprom_len < SDD_EEPROM_SIZE) {
        error_report("sddrive: EEPROM '%s' is %zu bytes, expected %u",
                     eeprom_path, eeprom_len, SDD_EEPROM_SIZE);
        g_free(eeprom);
        return;
    }

    memset(d, 0, sizeof(*d));
    memcpy(d->eeprom, eeprom, SDD_EEPROM_SIZE);
    g_free(eeprom);
    d->out_bits = 8;

    if (sdd_load_file(sel_path, &sel, &sel_len, err, sizeof(err))) {
        error_report("sddrive: cannot read selector '%s': %s", sel_path, err);
        return;
    }
    sdd_83_name("SDDRIVE.SEL", files[nfiles].name);
    files[nfiles].data = sel;
    files[nfiles].size = sel_len;
    nfiles++;

    if (sd_path && sd_path[0]) {
        if (sdd_load_file(sd_path, &sd, &sd_len, err, sizeof(err))) {
            error_report("sddrive: cannot read '%s': %s", sd_path, err);
            return;
        }
        sdd_83_name(sd_path, files[nfiles].name);
        files[nfiles].data = sd;
        files[nfiles].size = sd_len;
        nfiles++;
    }

    card = sdd_build_card(files, nfiles, &d->card_size, err, sizeof(err));
    if (!card) {
        error_report("sddrive: cannot build card: %s", err);
        g_free(sel);
        g_free(sd);
        return;
    }
    d->card = card;
    d->card_blocks = d->card_size / SDD_SECTOR;
    d->present = 1;
    {
        const char *dump = getenv("TO770_SDD_DUMP_CARD");

        if (dump && dump[0]) {
            g_file_set_contents(dump, (const char *)card, d->card_size, NULL);
        }
    }
    d->log = getenv("TO770_SDD_LOG") != NULL;
    d->trace = getenv("TO770_SDD_TRACE") != NULL;
    d->force = getenv("TO770_SDD_FORCE") != NULL;
    if (d->force) {
        d->selected = 1;
    }
    if (d->log) {
        fprintf(stderr, "sddrive: card %u blocks, files %d\n",
                d->card_blocks, nfiles);
    }
    /* The card and selector stay allocated for the machine lifetime. */
}

/* Resolve a controller data file from an environment override or the usual
 * Thomson data directories. */
static char *sdd_resolve_path(const char *env1, const char *env2,
                              const char *rel)
{
    const char *v;

    if (env1 && (v = getenv(env1)) && v[0]) {
        return g_strdup(v);
    }
    if (env2 && (v = getenv(env2)) && v[0]) {
        return g_strdup(v);
    }
    return thomson_find_data(rel);
}

/* Rebuild the SDDRIVE FAT16 card with a new .sd while the machine runs.
 * Initialises the controller if the session started without it. */
bool sddrive_change_sd(To770State *s, const char *sd_path, char **errmsg)
{
    Sddrive *d = &s->sdd;
    char *eeprom_path = NULL, *sel_path = NULL;
    uint8_t *eeprom = NULL, *sel = NULL, *sd = NULL;
    size_t eeprom_len = 0, sel_len = 0, sd_len = 0;
    SddFil files[2];
    uint8_t *card;
    size_t card_size = 0;
    char err[256];

    if (!sd_path || !sd_path[0]) {
        *errmsg = g_strdup("no SD image");
        return false;
    }

    if (!d->present) {
        eeprom_path = sdd_resolve_path("TO770_SDD_EEPROM", "SDDRIVE_EEPROM",
                                       "sddrive/sddrive_control.bin");
        if (!eeprom_path) {
            *errmsg = g_strdup("SDDRIVE EEPROM not found "
                               "(set TO770_SDD_EEPROM)");
            return false;
        }
        if (sdd_load_file(eeprom_path, &eeprom, &eeprom_len, err,
                          sizeof(err))) {
            *errmsg = g_strdup_printf("cannot read EEPROM '%s': %s",
                                      eeprom_path, err);
            g_free(eeprom_path);
            return false;
        }
        if (eeprom_len < SDD_EEPROM_SIZE) {
            *errmsg = g_strdup_printf("EEPROM '%s' is %zu bytes, expected %u",
                                      eeprom_path, eeprom_len,
                                      (unsigned)SDD_EEPROM_SIZE);
            g_free(eeprom); g_free(eeprom_path);
            return false;
        }
        memset(d, 0, sizeof(*d));
        memcpy(d->eeprom, eeprom, SDD_EEPROM_SIZE);
        d->out_bits = 8;
        d->present = 1;
        d->log = getenv("TO770_SDD_LOG") != NULL;
        d->trace = getenv("TO770_SDD_TRACE") != NULL;
        d->force = getenv("TO770_SDD_FORCE") != NULL;
        g_free(eeprom);
        g_free(eeprom_path);
    }

    sel_path = sdd_resolve_path("TO770_SDD_SEL", "SDDRIVE_SEL",
                                "sddrive/sddrive.sel");
    if (!sel_path) {
        *errmsg = g_strdup("SDDRIVE selector not found (set TO770_SDD_SEL)");
        return false;
    }
    if (sdd_load_file(sel_path, &sel, &sel_len, err, sizeof(err))) {
        *errmsg = g_strdup_printf("cannot read selector '%s': %s",
                                  sel_path, err);
        g_free(sel_path);
        return false;
    }
    if (sdd_load_file(sd_path, &sd, &sd_len, err, sizeof(err))) {
        *errmsg = g_strdup_printf("cannot read '%s': %s", sd_path, err);
        g_free(sel); g_free(sel_path);
        return false;
    }

    memset(files, 0, sizeof(files));
    sdd_83_name("SDDRIVE.SEL", files[0].name);
    files[0].data = sel;
    files[0].size = sel_len;
    sdd_83_name(sd_path, files[1].name);
    files[1].data = sd;
    files[1].size = sd_len;
    card = sdd_build_card(files, 2, &card_size, err, sizeof(err));
    g_free(sel);
    g_free(sd);
    g_free(sel_path);
    if (!card) {
        *errmsg = g_strdup_printf("cannot build SD card: %s", err);
        return false;
    }

    g_free(d->card);
    d->card = card;
    d->card_size = card_size;
    d->card_blocks = card_size / SDD_SECTOR;
    /* Drop the previous card's SPI/command state. */
    d->in_byte = 0;
    d->in_bits = 0;
    d->out_byte = 0;
    d->out_bits = 8;
    d->out_head = 0;
    d->out_count = 0;
    memset(d->outq, 0, sizeof(d->outq));
    d->state = 0;
    d->cmd_sr = 0;
    d->cmd_bits = 0;
    d->multi = 0;
    d->multi_block = 0;
    d->wstate = 0;
    d->wcount = 0;
    d->wblock = 0;
    memset(d->wbuf, 0, sizeof(d->wbuf));
    d->present = 1;
    sddrive_update_select(s);
    {
        const char *dump = getenv("TO770_SDD_DUMP_CARD");

        if (dump && dump[0]) {
            g_file_set_contents(dump, (const char *)card, d->card_size, NULL);
        }
    }
    if (d->log) {
        fprintf(stderr, "sddrive: card %u blocks, files 2\n",
                d->card_blocks);
    }
    return true;
}

void sddrive_update_select(To770State *s)
{
    Sddrive *d = &s->sdd;

    if (!d->present) {
        d->selected = 0;
        return;
    }
    d->selected = d->force || (s->reg_sys1 & 0x80) != 0;
}

/* ------------------------------------------------------------------ */
/* SDMOTO interface                                                   */
/* ------------------------------------------------------------------ */

/* Called whenever PIA1 port A (ORA or DDRA) is written.  The SDMOTO
 * module wires PA5 to SCK, PA6 to MOSI and PA7 to MISO. */
void to770_pia1_porta_out(void *opaque)
{
    To770State *s = opaque;
    uint8_t pins;
    int sck, mosi;

    if (!s->sdmoto_present) {
        return;
    }
    pins = s->pia[1].ora & s->pia[1].ddra;
    sck = (pins >> 5) & 1;
    mosi = (pins >> 6) & 1;
    if (sck && !s->sdmoto_sck) {
        s->sdmoto_miso = sdd_spi_clock(&s->sdd, mosi);
    }
    s->sdmoto_sck = sck;
}

/* Replace the SDMOTO/SDDISK card at runtime with a new .sd image. */
bool sdmoto_change_sd(To770State *s, const char *sd_path, char **errmsg)
{
    char *sel_path;
    uint8_t *sel = NULL, *sd = NULL;
    size_t sel_len = 0, sd_len = 0;
    SddFil files[2];
    uint8_t *card;
    size_t card_size = 0;
    char err[256];

    if (!sd_path || !sd_path[0]) {
        *errmsg = g_strdup("no SD image");
        return false;
    }
    sel_path = sdd_resolve_path("TO770_SDMOTO_SEL", NULL,
                                "sddisk/sddisk.sel");
    if (!sel_path) {
        *errmsg = g_strdup("SDDISK selector not found "
                           "(set TO770_SDMOTO_SEL)");
        return false;
    }
    if (sdd_load_file(sel_path, &sel, &sel_len, err, sizeof(err))) {
        *errmsg = g_strdup_printf("cannot read selector '%s': %s",
                                  sel_path, err);
        g_free(sel_path);
        return false;
    }
    g_free(sel_path);
    if (sdd_load_file(sd_path, &sd, &sd_len, err, sizeof(err))) {
        *errmsg = g_strdup_printf("cannot read '%s': %s", sd_path, err);
        g_free(sel);
        return false;
    }

    memset(files, 0, sizeof(files));
    memcpy(files[0].name, "SDDISK  SEL", 11);
    files[0].data = sel;
    files[0].size = sel_len;
    sdd_83_name(sd_path, files[1].name);
    files[1].data = sd;
    files[1].size = sd_len;
    card = sdd_build_card(files, 2, &card_size, err, sizeof(err));
    g_free(sel);
    g_free(sd);
    if (!card) {
        *errmsg = g_strdup_printf("cannot build SD card: %s", err);
        return false;
    }

    g_free(s->sdd.card);
    memset(&s->sdd, 0, sizeof(s->sdd));
    s->sdd.card = card;
    s->sdd.card_size = card_size;
    s->sdd.card_blocks = card_size / SDD_SECTOR;
    s->sdd.out_bits = 8;
    s->sdd.log = getenv("TO770_SDD_LOG") != NULL;
    s->sdmoto_present = 1;
    s->sdmoto_sck = 0;
    s->sdmoto_miso = 1;
    s->pia[1].porta_out = to770_pia1_porta_out;
    {
        const char *dump = getenv("TO770_SDMOTO_DUMP_CARD");

        if (dump && dump[0]) {
            g_file_set_contents(dump, (const char *)card, s->sdd.card_size,
                                NULL);
        }
    }
    fprintf(stderr, "sdmoto: card %u blocks, files 2\n",
            s->sdd.card_blocks);
    return true;
}

/* Attach SDMOTO with a virtual card containing SDDISK.SEL and one or more
 * .sd files (TO770_SDMOTO is a colon-separated list).  SDDISK's firmware
 * finds the selector by its 8.3 name and lists the rest. */
void sdmoto_init(To770State *s)
{
    const char *paths = getenv("TO770_SDMOTO");
    const char *sel_path = getenv("TO770_SDMOTO_SEL");
    gchar **list = NULL;
    SddFil *files = NULL;
    uint8_t *sel = NULL, *sd = NULL;
    size_t sel_len = 0, sd_len = 0;
    gsize i, count = 0, n = 0;
    char err[256];
    uint8_t *card;

    if (!paths || !paths[0]) {
        return;
    }
    if (!sel_path || !sel_path[0]) {
        sel_path = "testdata/sddisk/sddisk.sel";
    }
    if (sdd_load_file(sel_path, &sel, &sel_len, err, sizeof(err))) {
        error_report("sdmoto: cannot read selector '%s': %s", sel_path, err);
        return;
    }
    list = g_strsplit(paths, ":", -1);
    for (i = 0; list[i]; i++) {
        if (list[i][0]) {
            count++;
        }
    }
    files = g_new0(SddFil, count + 2);
    memcpy(files[0].name, "SDDISK  SEL", 11);
    files[0].data = sel;
    files[0].size = sel_len;
    n = 1;
    for (i = 0; list[i]; i++) {
        if (!list[i][0]) {
            continue;
        }
        if (sdd_load_file(list[i], &sd, &sd_len, err, sizeof(err))) {
            error_report("sdmoto: cannot read '%s': %s", list[i], err);
            goto fail;
        }
        sdd_83_name(list[i], files[n].name);
        files[n].data = sd;
        files[n].size = sd_len;
        n++;
    }
    memset(&s->sdd, 0, sizeof(s->sdd));
    card = sdd_build_card(files, n, &s->sdd.card_size, err, sizeof(err));
    if (!card) {
        error_report("sdmoto: cannot build card: %s", err);
        goto fail;
    }
    s->sdd.card = card;
    s->sdd.card_blocks = s->sdd.card_size / SDD_SECTOR;
    s->sdd.out_bits = 8;
    s->sdd.log = getenv("TO770_SDD_LOG") != NULL;
    s->sdmoto_present = 1;
    s->sdmoto_sck = 0;
    s->sdmoto_miso = 1;
    s->pia[1].porta_out = to770_pia1_porta_out;
    {
        const char *dump = getenv("TO770_SDMOTO_DUMP_CARD");

        if (dump && dump[0]) {
            g_file_set_contents(dump, (const char *)card, s->sdd.card_size,
                                NULL);
        }
    }
    fprintf(stderr, "sdmoto: card %u blocks, %zu files\n",
            s->sdd.card_blocks, n);
fail:
    for (i = 0; i < n; i++) {
        g_free((void *)files[i].data);
    }
    g_free(files);
    g_strfreev(list);
}
