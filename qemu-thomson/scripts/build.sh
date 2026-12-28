#!/bin/sh
# Reproducible build of qemu-system-thomson.
#
# Run from the host or inside the distrobox/dev container:
#   qemu-thomson/scripts/build.sh           # incremental build
#   qemu-thomson/scripts/build.sh --clean   # wipe build/ and reconfigure
#
# The build uses only the Fedora development packages of the dev container;
# no Homebrew path is involved.  Required packages (install them in the
# container if missing):
#   gcc meson ninja-build pkgconf glib2-devel pixman-devel zlib-devel \
#   libpng-devel libjpeg-turbo-devel sdl2-compat-devel gtk3-devel \
#   libgcrypt-devel libgpg-error-devel libseccomp-devel
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)

# On the immutable host, run inside the rootful dev container.
if [ ! -f /run/.containerenv ] && [ ! -f /.containerenv ] &&
   command -v dev-run >/dev/null 2>&1 && [ -z "${QTHOMSON_IN_DEV:-}" ]; then
    exec env QTHOMSON_IN_DEV=1 dev-run /bin/sh "$here/build.sh" "$@"
fi

clean=0
case "${1:-}" in
    --clean) clean=1; shift ;;
esac

for tool in gcc pkg-config ninja meson git python3; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "build: missing tool '$tool' in the dev container" >&2
        exit 1
    }
done

missing=""
for pkg in glib-2.0 gobject-2.0 gio-2.0 pixman-1 zlib sdl2; do
    pkg-config --exists "$pkg" 2>/dev/null || missing="$missing $pkg"
done
if [ -n "$missing" ]; then
    echo "build: missing pkg-config modules:$missing" >&2
    echo "install in the dev container:" >&2
    echo "  dev-run sudo dnf install -y glib2-devel pixman-devel zlib-devel libpng-devel libjpeg-turbo-devel sdl2-compat-devel gtk3-devel libgcrypt-devel libgpg-error-devel libseccomp-devel" >&2
    exit 1
fi

if [ ! -d "$root/upstream/.git" ]; then
    "$here/fetch-qemu.sh"
fi
"$here/apply.sh"

cd "$root/upstream"
if [ "$clean" -eq 1 ]; then
    rm -rf build
fi
# Reproducible timestamps/build-id when building a tagged tree.
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git -C "$root" log -1 --format=%ct 2>/dev/null || echo 0)}
export SOURCE_DATE_EPOCH

if [ ! -f build/build.ninja ]; then
    env -i HOME="${HOME:-/tmp}" \
        PATH=/usr/local/bin:/usr/bin:/bin \
        SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" \
        ./configure --target-list=6809-softmmu --disable-docs \
        --disable-tools --disable-werror "$@"
fi
ninja -C build
test -x build/qemu-system-6809
echo "build: $root/upstream/build/qemu-system-6809"
