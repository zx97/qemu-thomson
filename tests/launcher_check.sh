#!/bin/sh
# Launcher preflight: every shell script is valid, the play-*.sh helpers are
# sourced where used, and the unified `thomson` CLI answers.  Does not start
# a guest, so it never conflicts with a running emulator window.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
count=0

for f in "$root"/play-*.sh "$root/thomson" "$root/install.sh" \
         "$root/launcher-common.sh"; do
    [ -e "$f" ] || { echo "launcher: missing $f" >&2; exit 1; }
    sh -n "$f" || { echo "launcher: syntax error in $(basename "$f")" >&2; exit 1; }
    count=$((count + 1))
done

for f in "$root"/play-*.sh "$root/thomson"; do
    [ -x "$f" ] || { echo "launcher: $(basename "$f") not executable" >&2; exit 1; }
done

# A launcher that calls a launcher-common.sh helper must source that file.
for f in "$root"/play-*.sh; do
    if grep -qE 'thomson_(find|icount_shift|state_drive)' "$f" &&
       ! grep -q 'launcher-common\.sh' "$f"; then
        echo "launcher: $(basename "$f") uses launcher-common.sh helpers" \
             "without sourcing it" >&2
        exit 1
    fi
done

if [ ! -x "$qemu" ]; then
    echo "launchers: SKIP (QEMU not built; static checks passed)"
    exit 0
fi

"$root/thomson" --version | grep -q 'QEMU emulator version' || {
    echo "launcher: thomson --version failed" >&2; exit 1; }
"$root/thomson" list | grep -q 'to8d' || {
    echo "launcher: thomson list incomplete" >&2; exit 1; }
if [ -e "$root/testdata/mo5/basic.rom" ]; then
    "$root/thomson" check mo5 >/dev/null || {
        echo "launcher: thomson check mo5 failed" >&2; exit 1; }
fi
printf 'launchers: PASS (%d scripts, helpers sourced, thomson CLI)\n' "$count"
