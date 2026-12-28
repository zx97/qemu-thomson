/*
 * Runtime media changes for the Thomson machines.
 *
 * The GTK "Machine > Change Media..." item and the HMP `media_change`
 * command both call thomson_media_change().  The medium type is selected
 * from the file extension:
 *
 *   .fd / .sap      floppy disk   (THM-FC-1 on TO8D/TO9+, CD90-640 on MO)
 *   .k7 / .wav      cassette      (all machines; TO7/70 rejects .wav)
 *   .sd             SD card       (SDDRIVE on TO8D/TO9+, SDMOTO on MO)
 *   .m7 / .rom      MEMO7 cartridge
 *
 * A floppy or SD image can be loaded even when the corresponding extension
 * was not present at startup: the drive backend, controller firmware and
 * SD card are attached on demand, just like passing the file to a launcher.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/main-loop.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-block.h"
#include "qobject/qdict.h"
#include "block/block_int.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "monitor/hmp.h"
#include "hw/core/boards.h"
#include "cpu.h"
#include "to770.h"
#include "media.h"

typedef struct ThomsonMediaActivity {
    uint64_t ops;
    uint64_t bytes;
    int64_t last_us;            /* g_get_monotonic_time(), 0 = never */
} ThomsonMediaActivity;

static ThomsonMediaActivity media_activity[THOMSON_MEDIA_COUNT];

void thomson_media_activity(ThomsonMediaKind kind, unsigned bytes)
{
    ThomsonMediaActivity *a;

    if ((unsigned)kind >= THOMSON_MEDIA_COUNT) {
        return;
    }
    a = &media_activity[kind];
    a->ops++;
    a->bytes += bytes;
    a->last_us = g_get_monotonic_time();
}

static int media_activity_percent(const ThomsonMediaActivity *a,
                                  int64_t *idle_ms)
{
    int64_t now = g_get_monotonic_time();
    int64_t delta;

    if (!a->last_us) {
        if (idle_ms) {
            *idle_ms = -1;
        }
        return 0;
    }
    delta = now - a->last_us;
    if (delta < 0) {
        delta = 0;
    }
    if (idle_ms) {
        *idle_ms = delta / 1000;
    }
    if (delta >= (int64_t)THOMSON_MEDIA_ACTIVITY_MS * 1000) {
        return 0;
    }
    return 100 - (int)(delta * 100 /
                       ((int64_t)THOMSON_MEDIA_ACTIVITY_MS * 1000));
}

int thomson_media_activity_intensity(ThomsonMediaKind kind)
{
    if ((unsigned)kind >= THOMSON_MEDIA_COUNT) {
        return 0;
    }
    return media_activity_percent(&media_activity[kind], NULL);
}

void thomson_media_activity_get(ThomsonMediaKind kind, uint64_t *ops,
                                uint64_t *bytes, int64_t *idle_ms,
                                int *intensity)
{
    const ThomsonMediaActivity *a;
    int level = 0;

    if ((unsigned)kind >= THOMSON_MEDIA_COUNT) {
        if (ops) {
            *ops = 0;
        }
        if (bytes) {
            *bytes = 0;
        }
        if (idle_ms) {
            *idle_ms = -1;
        }
        if (intensity) {
            *intensity = 0;
        }
        return;
    }
    a = &media_activity[kind];
    level = media_activity_percent(a, idle_ms);
    if (ops) {
        *ops = a->ops;
    }
    if (bytes) {
        *bytes = a->bytes;
    }
    if (intensity) {
        *intensity = level;
    }
}

/* Resolve a data file in the checkout or the installed data directory. */
char *thomson_find_data(const char *relpath)
{
    const char *env;
    char *cand;
    char *exe = NULL, *dir = NULL, *prefix = NULL;

    if (!relpath || !relpath[0]) {
        return NULL;
    }
    env = getenv("THOMSON_DATA");
    if (env && env[0]) {
        cand = g_build_filename(env, relpath, NULL);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
            return cand;
        }
        g_free(cand);
    }
    env = getenv("XDG_DATA_HOME");
    if (env && env[0]) {
        cand = g_build_filename(env, "thomson-emu", relpath, NULL);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
            return cand;
        }
        g_free(cand);
    }
    env = getenv("HOME");
    if (env && env[0]) {
        cand = g_build_filename(env, ".local", "share", "thomson-emu",
                                relpath, NULL);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
            return cand;
        }
        g_free(cand);
    }
    cand = g_build_filename("testdata", relpath, NULL);
    if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
        return cand;
    }
    g_free(cand);

    /* Installed layout: <prefix>/bin/qemu-system-6809 and
     * <prefix>/share/thomson-emu/<relpath>. */
    exe = g_file_read_link("/proc/self/exe", NULL);
    if (exe) {
        dir = g_path_get_dirname(exe);
        prefix = g_path_get_dirname(dir);
        cand = g_build_filename(prefix, "share", "thomson-emu", relpath, NULL);
        g_free(exe);
        g_free(dir);
        g_free(prefix);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
            return cand;
        }
        g_free(cand);
    }
    return NULL;
}

static bool has_suffix_ci(const char *path, const char *suffix)
{
    size_t plen = strlen(path);
    size_t slen = strlen(suffix);

    return plen >= slen && g_ascii_strcasecmp(path + plen - slen, suffix) == 0;
}

static char *media_env_path(const char *env, const char *relpath)
{
    const char *v = getenv(env);

    if (v && v[0]) {
        return g_strdup(v);
    }
    return thomson_find_data(relpath);
}

/* Load an MO-series extension EPROM (CD90-640 or SDDISK).  If no image is
 * found, keep a ROM the user already supplied through TO770_EXT. */
static bool media_set_ext_rom(To770State *s, const char *env,
                              const char *relpath, char **errmsg)
{
    char *path = media_env_path(env, relpath);
    gchar *data = NULL;
    gsize size = 0;

    if (!path) {
        if (s->mo5_ext_rom) {
            return true;
        }
        *errmsg = g_strdup_printf("extension ROM '%s' not found", relpath);
        return false;
    }
    if (!g_file_get_contents(path, &data, &size, NULL) || size == 0) {
        *errmsg = g_strdup_printf("cannot read extension ROM '%s'", path);
        g_free(path);
        g_free(data);
        return false;
    }
    if (!s->mo5_ext_rom) {
        s->mo5_ext_rom = g_malloc0(0x800);
    } else if (size >= 0x800 && memcmp(s->mo5_ext_rom, data, 0x800) == 0) {
        g_free(path);
        g_free(data);
        return true;
    }
    memset(s->mo5_ext_rom, 0, 0x800);
    memcpy(s->mo5_ext_rom, data, MIN(size, (gsize)0x800));
    g_free(path);
    g_free(data);
    return true;
}

/* Find (or create) the BlockBackend backing the first floppy drive. */
static BlockBackend *media_ensure_fd0(char **errmsg)
{
    BlockBackend *blk = blk_by_name("fd0");
    DriveInfo *dinfo;
    Error *err = NULL;

    if (blk) {
        return blk;
    }
    dinfo = drive_get(IF_FLOPPY, 0, 0);
    if (dinfo) {
        blk = blk_by_legacy_dinfo(dinfo);
        if (blk) {
            if (!blk_name(blk)[0]) {
                if (!monitor_add_blk(blk, "fd0", &err)) {
                    *errmsg = g_strdup_printf("cannot name floppy drive: %s",
                                              error_get_pretty(err));
                    error_free(err);
                    return NULL;
                }
            }
            return blk;
        }
    }
    blk = blk_new(qemu_get_aio_context(), 0, BLK_PERM_ALL);
    blk_get_root_state(blk)->open_flags = BDRV_O_RDWR;
    if (!monitor_add_blk(blk, "fd0", &err)) {
        *errmsg = g_strdup_printf("cannot register floppy drive: %s",
                                  error_get_pretty(err));
        error_free(err);
        blk_unref(blk);
        return NULL;
    }
    return blk;
}

static bool media_load_floppy(To770State *s, const char *path,
                              const char *format, char **errmsg)
{
    BlockBackend *blk;
    Error *err = NULL;
    BlockdevChangeReadOnlyMode ro_mode;

    if (!s->is_mo5 && !s->is_mo6 && !s->is_to8) {
        *errmsg = g_strdup("this machine has no floppy controller");
        return false;
    }
    if ((s->is_mo5 || s->is_mo6) &&
        !media_set_ext_rom(s, "CD90_640_ROM", "mo5/cd90-640.rom", errmsg)) {
        return false;
    }
    blk = media_ensure_fd0(errmsg);
    if (!blk) {
        return false;
    }
    /* The SAP container is decoded read-only; .fd images are writable. */
    ro_mode = strcmp(format, "sap") == 0
              ? BLOCKDEV_CHANGE_READ_ONLY_MODE_READ_ONLY
              : BLOCKDEV_CHANGE_READ_ONLY_MODE_READ_WRITE;
    qmp_blockdev_change_medium(blk_name(blk), NULL, path, format,
                               false, false, true, ro_mode, &err);
    if (err) {
        *errmsg = g_strdup_printf("%s", error_get_pretty(err));
        error_free(err);
        return false;
    }
    if (s->is_mo5 || s->is_mo6) {
        cd90640_attach_blk(s, 0, blk);
    } else {
        thmfc1_change_medium(&s->fdc, blk);
    }
    return true;
}

static bool media_load_sd(To770State *s, const char *path, char **errmsg)
{
    if (s->is_mo5 || s->is_mo6) {
        if (!media_set_ext_rom(s, "SDDISK_ROM", "sddisk/sddisk_rom.bin",
                               errmsg)) {
            return false;
        }
        return sdmoto_change_sd(s, path, errmsg);
    }
    if (s->is_to8) {
        return sddrive_change_sd(s, path, errmsg);
    }
    *errmsg = g_strdup("this machine has no SD card interface");
    return false;
}

static bool media_load_cart(To770State *s, const char *path, char **errmsg)
{
    gchar *data = NULL;
    gsize size = 0;

    if (!g_file_get_contents(path, &data, &size, NULL)) {
        *errmsg = g_strdup_printf("cannot read cartridge '%s'", path);
        return false;
    }
    if (size == 0 || size > sizeof(s->cart_rom)) {
        *errmsg = g_strdup_printf("cartridge '%s' is %zu bytes, "
                                  "expected 1-64K", path, (size_t)size);
        g_free(data);
        return false;
    }
    memset(s->cart_rom, 0xff, sizeof(s->cart_rom));
    memcpy(s->cart_rom, data, MIN(size, (gsize)sizeof(s->cart_rom)));
    s->cart_nbanks = (size + 0x3fff) / 0x4000;
    s->cart_bank = 0;
    s->cart_is_rom = 1;
    g_free(data);
    if (s->is_mo6) {
        mo6_banks_update(s);
    } else if (s->is_to8) {
        to8_banks_update(s);
    }
    return true;
}

bool thomson_media_change(const char *path, char **errmsg)
{
    To770State *s = (To770State *)current_machine;
    const char *kind;

    *errmsg = NULL;
    if (!s) {
        *errmsg = g_strdup("no machine is running");
        return false;
    }
    if (!path || !path[0]) {
        *errmsg = g_strdup("no media file selected");
        return false;
    }
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        *errmsg = g_strdup_printf("cannot open '%s'", path);
        return false;
    }

    if (has_suffix_ci(path, ".fd")) {
        kind = "floppy";
        if (!media_load_floppy(s, path, "raw", errmsg)) {
            return false;
        }
    } else if (has_suffix_ci(path, ".sap")) {
        kind = "floppy";
        if (!media_load_floppy(s, path, "sap", errmsg)) {
            return false;
        }
    } else if (has_suffix_ci(path, ".k7") || has_suffix_ci(path, ".wav")) {
        kind = "cassette";
        if (!to770_cassette_change(s, path, errmsg)) {
            return false;
        }
    } else if (has_suffix_ci(path, ".sd")) {
        kind = "SD card";
        if (!media_load_sd(s, path, errmsg)) {
            return false;
        }
    } else if (has_suffix_ci(path, ".m7") || has_suffix_ci(path, ".rom")) {
        kind = "cartridge";
        if (!media_load_cart(s, path, errmsg)) {
            return false;
        }
    } else {
        *errmsg = g_strdup_printf("unsupported media format: '%s'",
                                  path);
        return false;
    }
    fprintf(stderr, "media: loaded %s (%s)\n", path, kind);
    return true;
}

/* HMP wrapper: media_change <path>. */
void hmp_media_change(Monitor *mon, const QDict *qdict)
{
    const char *path = qdict_get_str(qdict, "path");
    char *errmsg = NULL;

    if (!thomson_media_change(path, &errmsg)) {
        Error *err = NULL;

        error_setg(&err, "%s", errmsg ? errmsg : "cannot change media");
        hmp_handle_error(mon, err);
    }
    g_free(errmsg);
}

/* HMP: info media -- per-device access counters and current activity. */
void hmp_info_media(Monitor *mon, const QDict *qdict)
{
    static const char *const names[THOMSON_MEDIA_COUNT] = {
        "floppy", "sd", "cassette"
    };
    int i;

    for (i = 0; i < THOMSON_MEDIA_COUNT; i++) {
        uint64_t ops, bytes;
        int64_t idle_ms;
        int intensity;

        thomson_media_activity_get(i, &ops, &bytes, &idle_ms, &intensity);
        monitor_printf(mon, "%s: ops=%" PRIu64 " bytes=%" PRIu64 " last=",
                       names[i], ops, bytes);
        if (idle_ms < 0) {
            monitor_printf(mon, "never");
        } else {
            monitor_printf(mon, "%" PRId64 "ms%s", idle_ms,
                           intensity ? " [active]" : "");
        }
        monitor_printf(mon, "\n");
    }
}
