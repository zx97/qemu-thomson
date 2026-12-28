#!/bin/sh
# Install the emulator and its launchers.
#
#   ./install.sh                 -> ~/.local (bin/, share/thomson-emu/)
#   ./install.sh --prefix /opt/thomson-emu
#
# The binary must be built first (qemu-thomson/scripts/build.sh).  ROMs and
# copyrighted images are never installed: copy your own files to
# $prefix/share/thomson-emu/<machine>/ (same layout as testdata/).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
prefix="${PREFIX:-$HOME/.local}"
while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) prefix=$2; shift 2 ;;
        --prefix=*) prefix=${1#--prefix=}; shift ;;
        -h|--help) sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "install: unknown option '$1'" >&2; exit 2 ;;
    esac
done

qemu="$here/qemu-thomson/upstream/build/qemu-system-6809"
[ -x "$qemu" ] || { echo "install: $qemu not built (run qemu-thomson/scripts/build.sh)" >&2; exit 1; }

datadir="$prefix/share/thomson-emu"
bindir="$prefix/bin"
docdir="$prefix/share/doc/thomson-emu"
install -d "$bindir" "$datadir/tools" "$docdir"

install -m 755 "$qemu" "$bindir/qemu-system-6809"
install -m 755 "$here/thomson" \
               "$here"/play-*.sh "$bindir/"
install -m 644 "$here/launcher-common.sh" "$bindir/"
install -m 755 "$here/tools/romcheck.py" "$here/tools/thomson_tui.py" \
    "$here/tools/thomson_config.py" "$here/tools/bench.py" "$datadir/tools/"
install -m 644 "$here/README.md" "$here/LICENSE" "$here/NOTICE" "$docdir/"
cp -a "$here/docs" "$docdir/"

if [ -d "$here/testdata" ]; then
    for d in "$here"/testdata/*/; do
        name=$(basename "$d")
        [ -d "$datadir/$name" ] && continue
        # Create the machine directories only; user files are copied by hand.
        install -d "$datadir/$name"
    done
fi

echo "installed to $bindir and $datadir"
echo "copy your ROMs and images to $datadir/<machine>/ (or set THOMSON_DATA)"
echo "check them with: $bindir/thomson check <machine>"
