# Shared runtime setup for the Thomson launchers.
#
# Sets $qemu (QTHOMSON_QEMU, in-tree build, then installed copy) and defines
# thomson_find for locating data files (ROMs, demo images, controller
# firmware) in a checkout or an installed tree.

qemu="${QTHOMSON_QEMU:-}"
if [ -z "$qemu" ]; then
    for candidate in \
        "$here/qemu-thomson/upstream/build/qemu-system-6809" \
        "$here/qemu-system-6809" \
        "$here/build/qemu-system-6809"; do
        if [ -x "$candidate" ]; then
            qemu=$candidate
            break
        fi
    done
fi
qemu="${qemu:-$here/qemu-thomson/upstream/build/qemu-system-6809}"

# Data directory of an installed tree (install.sh puts testdata there).
thomson_data="${THOMSON_DATA:-${XDG_DATA_HOME:-$HOME/.local/share}/thomson-emu}"

# thomson_find <relative path>: print the first matching data file.
# Search order: the checkout's testdata/, the installed data directory, the
# launcher directory.  Always prints a path; callers check -e.
thomson_find() {
    for p in "$here/testdata/$1" "$thomson_data/$1" \
             "$here/../share/thomson-emu/$1" "$here/$1"; do
        if [ -e "$p" ]; then
            printf '%s\n' "$p"
            return 0
        fi
    done
    printf '%s\n' "$here/testdata/$1"
}

# Audio selection.  Silent by default at night (22:00-08:00), and forced
# silent with THOMSON_MUTE=1 (used by tests/run_all.sh).  THOMSON_AUDIO=sdl
# or THOMSON_AUDIO=none overrides the choice explicitly.
thomson_audio="${THOMSON_AUDIO:-sdl}"
if [ "${THOMSON_MUTE:-0}" = 1 ]; then
    thomson_audio=none
elif [ -z "${THOMSON_AUDIO:-}" ]; then
    hour=$(date +%H)
    hour=${hour#0}
    [ -z "$hour" ] && hour=0
    if [ "$hour" -ge 22 ] || [ "$hour" -lt 8 ]; then
        thomson_audio=none
    fi
fi

# True when an .sd file is a 2560 KB disk image (four faces, each 256-byte
# sector followed by 256 bytes of $FF).  Sequential SDVideo streams have a
# variable length and fail the fixed-size test.
thomson_sd_disk_image() {
    [ -f "$1" ] || return 1
    [ "$(wc -c < "$1" 2>/dev/null || echo 0)" -eq 2621440 ] || return 1
    for _off in 256 1310976 2621184; do
        [ "$(dd if="$1" bs=256 skip=$((_off / 256)) count=1 2>/dev/null |
             tr -d '\377' | wc -c)" -eq 0 ] || return 1
    done
    return 0
}

# True when a .sd disk image contains AUTO.BAT and SD_AUTO is not 0.  Such
# images are launched by BASIC (RUN"AUTO.BAT") instead of the $E007 boot
# entry.
thomson_sd_auto_bat() {
    [ "${SD_AUTO:-1}" != 0 ] || return 1
    thomson_sd_disk_image "$1" || return 1
    LC_ALL=C grep -a -q 'AUTO    BAT' "$1"
}

# State file for the F11 (save) / Shift+F11 (load) hotkeys.  Prints a qcow2
# path, creating the file on first use; prints nothing when qemu-img is
# missing or THOMSON_NO_STATE=1 (tests).
thomson_state_drive() {    if [ "${THOMSON_NO_STATE:-0}" = 1 ]; then
        return 0
    fi
    command -v qemu-img >/dev/null 2>&1 || return 0
    sdir="${THOMSON_STATE_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/thomson-emu/states}"
    mkdir -p "$sdir" 2>/dev/null || return 0
    f="$sdir/$1.qcow2"
    if [ ! -f "$f" ]; then
        qemu-img create -f qcow2 "$f" 8M >/dev/null 2>&1 || return 0
    fi
    printf '%s\n' "$f"
}

# icount shift for TO770_SPEED (percent, 100 = real time): the 6809 averages
# 4.06 cycles per instruction at 1 MHz, so one instruction needs
# 4.06 * 1000 * 100 / speed ns; QEMU icount uses a power of two, capped at 15.
thomson_icount_shift() {
    _speed=${TO770_SPEED:-100}
    _shift=$(awk -v s="$_speed" 'BEGIN { printf "%d", int(log(4.06 * 1000 * 100 / s) / log(2) + 0.5) }')
    [ "$_shift" -lt 0 ] && _shift=0
    [ "$_shift" -gt 15 ] && _shift=15
    printf '%s\n' "$_shift"
}
