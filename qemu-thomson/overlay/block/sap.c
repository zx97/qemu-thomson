/*
 * Thomson SAP (Systeme d'Archivage Pukall) disk image.
 *
 * The .sap container stores one side of a Thomson 3"1/2 or 5"1/4 floppy as
 * a sequence of sectors, each preceded by a four-byte header (size flags,
 * physical track, logical sector) and followed by a two-byte CRC.  The data
 * bytes are XORed with 0xb3.  This driver decodes the whole side into a flat
 * .fd image in memory, so the THM-FC-1 model can read it like any other
 * image.
 *
 * The decoder follows MAME's sap_dsk.cpp (BSD-3-Clause, copyright AJR);
 * the container was documented by Daniel Coulom (dcmoto) as a one-side
 * encrypted 3"1/2 image.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "block/block-io.h"
#include "block/block_int.h"
#include "qemu/module.h"

#define SAP_HEADER_LENGTH 66
#define SAP_MAGIC_XOR 0xb3
#define SAP_SECTORS_PER_TRACK 16

typedef struct BDRVSapState {
    uint8_t *data;
    int64_t length;
} BDRVSapState;

static const char sap_magic[] =
    "SYSTEME D'ARCHIVAGE PUKALL S.A.P. (c) Alexandre PUKALL Avril 1998";

static int sap_probe(const uint8_t *buf, int buf_size, const char *filename)
{
    if (buf_size < SAP_HEADER_LENGTH) {
        return 0;
    }
    if (memcmp(buf + 1, sap_magic, sizeof(sap_magic) - 1) != 0) {
        return 0;
    }
    return 100;
}

static int sap_open(BlockDriverState *bs, QDict *options, int flags,
                    Error **errp)
{
    BDRVSapState *s = bs->opaque;
    uint8_t header[SAP_HEADER_LENGTH];
    uint8_t disk_type;
    int tracks, heads, sector_size, sector_octets;
    int64_t offset = SAP_HEADER_LENGTH;
    int ret, head, track;

    GLOBAL_STATE_CODE();

    bdrv_graph_rdlock_main_loop();
    ret = bdrv_apply_auto_read_only(bs, NULL, errp);
    bdrv_graph_rdunlock_main_loop();
    if (ret < 0) {
        return ret;
    }

    ret = bdrv_open_file_child(NULL, options, "file", bs, errp);
    if (ret < 0) {
        return ret;
    }

    GRAPH_RDLOCK_GUARD_MAINLOOP();

    ret = bdrv_pread(bs->file, 0, sizeof(header), header, 0);
    if (ret < 0) {
        return ret;
    }
    if (memcmp(header + 1, sap_magic, sizeof(sap_magic) - 1) != 0) {
        error_setg(errp, "Not a Thomson SAP image");
        return -EINVAL;
    }

    disk_type = header[0];
    if ((disk_type & 0x03) == 0) {
        error_setg(errp, "Unsupported SAP disk type 0x%02x", disk_type);
        return -EINVAL;
    }
    tracks = (disk_type & 0x02) ? 40 : 80;
    heads = (disk_type & 0x80) ? 2 : 1;
    sector_octets = (disk_type & 0x01) ? 256 : 128;

    s->length = (int64_t)tracks * heads * SAP_SECTORS_PER_TRACK *
                sector_octets;
    s->data = g_try_malloc0(s->length);
    if (!s->data) {
        error_setg(errp, "Cannot allocate %" PRId64 " bytes for SAP image",
                   s->length);
        return -ENOMEM;
    }
    /* Unwritten sectors read as blank. */
    memset(s->data, 0xff, s->length);

    for (head = 0; head < heads; head++) {
        for (track = 0; track < tracks; track++) {
            uint8_t sector_buf[16 * 1024];
            uint8_t sector_header[4];
            uint8_t sector_crc[2];
            uint8_t *bufptr = sector_buf;
            int track_size = SAP_SECTORS_PER_TRACK;
            int sector_count = 0;
            bool is_mfm = disk_type & 0x01;

            while (track_size != 0) {
                uint8_t *dst;
                int64_t pos;
                int unit, i;

                ret = bdrv_pread(bs->file, offset, sizeof(sector_header),
                                 sector_header, 0);
                if (ret < 0) {
                    goto fail;
                }
                if (sector_count == 0 && sector_header[0] == 0x01) {
                    is_mfm = false;
                }
                unit = (sector_header[0] & 0x02) ?
                       (4 >> (sector_header[0] & 0x01)) : 1;
                if (track_size < unit) {
                    error_setg(errp, "Bad SAP track layout at %" PRId64,
                               offset);
                    ret = -EINVAL;
                    goto fail;
                }
                sector_size = unit * (is_mfm ? 256 : 128);

                ret = bdrv_pread(bs->file, offset + 4, sector_size, bufptr, 0);
                if (ret < 0) {
                    goto fail;
                }
                ret = bdrv_pread(bs->file, offset + 4 + sector_size, 2,
                                 sector_crc, 0);
                if (ret < 0) {
                    goto fail;
                }
                for (i = 0; i < sector_size; i++) {
                    bufptr[i] ^= SAP_MAGIC_XOR;
                }

                pos = ((int64_t)head * tracks + track) *
                      SAP_SECTORS_PER_TRACK * sector_octets +
                      ((int)sector_header[3] - 1) * (int64_t)sector_octets;
                if (sector_header[3] >= 1 &&
                    sector_header[3] <= SAP_SECTORS_PER_TRACK &&
                    pos >= 0 && pos + sector_size <= s->length) {
                    dst = s->data + pos;
                    memcpy(dst, bufptr, sector_size);
                }

                offset += sector_size + 6;
                bufptr += sector_size;
                track_size -= unit;
                sector_count++;
            }
        }
    }

    bs->total_sectors = s->length / BDRV_SECTOR_SIZE;

    if (getenv("SAP_DUMP")) {
        FILE *f = fopen(getenv("SAP_DUMP"), "wb");

        if (f) {
            fwrite(s->data, 1, s->length, f);
            fclose(f);
        }
    }
    return 0;

fail:
    g_free(s->data);
    s->data = NULL;
    return ret;
}

static void sap_close(BlockDriverState *bs)
{
    BDRVSapState *s = bs->opaque;

    g_free(s->data);
    s->data = NULL;
}

static int64_t coroutine_fn GRAPH_RDLOCK
sap_co_getlength(BlockDriverState *bs)
{
    BDRVSapState *s = bs->opaque;

    return s->length;
}

static int coroutine_fn GRAPH_RDLOCK
sap_co_preadv(BlockDriverState *bs, int64_t offset, int64_t bytes,
              QEMUIOVector *qiov, BdrvRequestFlags flags)
{
    BDRVSapState *s = bs->opaque;

    if (offset < 0 || bytes < 0 || offset + bytes > s->length) {
        return -EIO;
    }
    qemu_iovec_from_buf(qiov, 0, s->data + offset, bytes);
    return 0;
}

static void sap_refresh_limits(BlockDriverState *bs, Error **errp)
{
    bs->bl.request_alignment = 1;
}

static BlockDriver bdrv_sap = {
    .format_name         = "sap",
    .instance_size       = sizeof(BDRVSapState),
    .bdrv_probe          = sap_probe,
    .bdrv_open           = sap_open,
    .bdrv_child_perm     = bdrv_default_perms,
    .bdrv_close          = sap_close,
    .bdrv_co_getlength   = sap_co_getlength,
    .bdrv_refresh_limits = sap_refresh_limits,
    .bdrv_co_preadv      = sap_co_preadv,
    .is_format           = true,
};

static void bdrv_sap_init(void)
{
    bdrv_register(&bdrv_sap);
}

block_init(bdrv_sap_init);
