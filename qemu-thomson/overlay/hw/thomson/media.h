/*
 * Thomson runtime media changes (GTK menu, HMP and tests).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#ifndef HW_THOMSON_MEDIA_H
#define HW_THOMSON_MEDIA_H

#include <stdbool.h>
#include <stdint.h>

/* Activity indicators exposed by the GTK status bar and `info media`. */
typedef enum ThomsonMediaKind {
    THOMSON_MEDIA_FLOPPY = 0,
    THOMSON_MEDIA_SD,
    THOMSON_MEDIA_CASSETTE,
    THOMSON_MEDIA_COUNT
} ThomsonMediaKind;

#define THOMSON_MEDIA_ACTIVITY_MS 400

/* Record one guest access to a media device (bytes transferred). */
void thomson_media_activity(ThomsonMediaKind kind, unsigned bytes);

/* 0..100 fading intensity, matching the QEMU LED intensity convention. */
int thomson_media_activity_intensity(ThomsonMediaKind kind);

/* Counters for `info media`; idle_ms is -1 when the device never ran. */
void thomson_media_activity_get(ThomsonMediaKind kind, uint64_t *ops,
                                uint64_t *bytes, int64_t *idle_ms,
                                int *intensity);

/*
 * Change the current machine's medium from @path.  The container is chosen
 * from the file extension: .fd/.sap floppy, .k7/.wav cassette, .sd SD card,
 * .m7/.rom cartridge.  Returns true on success; on failure returns false and
 * stores a newly allocated message in *errmsg (caller frees it with g_free).
 */
bool thomson_media_change(const char *path, char **errmsg);

/*
 * Resolve a data file relative to the standard Thomson data directories
 * (THOMSON_DATA, XDG data, testdata/).  Returns a newly allocated path, or
 * NULL when the file does not exist.
 */
char *thomson_find_data(const char *relpath);

#endif
