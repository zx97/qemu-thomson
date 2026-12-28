#!/bin/sh
# Copy the overlay into the QEMU tree and apply the patch series.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
up="$here/upstream"

if [ ! -d "$up/.git" ]; then
    echo "error: run scripts/fetch-qemu.sh first" >&2
    exit 1
fi

# Copy overlay files whose content changed and bump their mtime, so ninja
# rebuilds exactly the files that were edited (cp -a could leave an older
# timestamp on a restored file and keep a stale object).
copy_if_changed() {
    src=$1
    dst=$2
    if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
        return 0
    fi
    mkdir -p "$(dirname "$dst")"
    cp "$src" "$dst"
}

if [ -d "$here/overlay" ]; then
    (cd "$here/overlay" && find . -type f) | while IFS= read -r rel; do
        rel=${rel#./}
        [ "$rel" = README.md ] && continue
        copy_if_changed "$here/overlay/$rel" "$up/$rel"
    done
    echo "overlay copied"
fi

for p in "$here"/patches/*.patch; do
    [ -e "$p" ] || continue
    if git -C "$up" apply --check "$p" 2>/dev/null; then
        echo "applying $(basename "$p")"
        git -C "$up" apply "$p"
    elif git -C "$up" apply --reverse --check "$p" 2>/dev/null; then
        echo "already applied: $(basename "$p")"
    else
        echo "error: cannot apply $(basename "$p")" >&2
        exit 1
    fi
done

echo "done; build with: $here/scripts/build.sh"
