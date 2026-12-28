#!/bin/sh
# Run one raw 6809 binary on QEMU and compare with both oracles:
#   - Pulsar II m6809.py: semantics
#   - Coulom dc6809emul.c: semantics and cycles
set -u

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"

if [ $# -ne 1 ]; then
    echo "usage: $0 BINARY" >&2
    exit 2
fi
if [ ! -f "$root/tools/oracle/run_trace.py" ]; then
    echo "SKIP (tools/oracle not present): $(basename -- "$1")"
    exit 0
fi
bin=$(CDPATH= cd -- "$(dirname -- "$1")" && pwd)/$(basename -- "$1")

if [ ! -x "$qemu" ]; then
    echo "error: $qemu not built; see qemu-thomson/README.md" >&2
    exit 1
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

"$qemu" -M thomson-6809 -kernel "$bin" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -d cpu -D "$tmp/qemu.log" 2>"$tmp/qemu.err"
qemu_rc=$?
if [ "$qemu_rc" -ne 0 ]; then
    echo "QEMU failed ($qemu_rc) on $(basename "$bin")" >&2
    sed -n '1,5p' "$tmp/qemu.err" >&2
    exit 1
fi

rc=0

python3 "$root/tools/oracle/run_trace.py" "$bin" > "$tmp/pulsar.jsonl"
if ! python3 "$root/tools/oracle/compare_trace.py" \
        "$tmp/qemu.log" "$tmp/pulsar.jsonl" > "$tmp/pulsar.out" 2>&1; then
    echo "Pulsar mismatch on $(basename "$bin")"
    sed 's/^/  /' "$tmp/pulsar.out"
    rc=1
fi

coulom="$root/tests/oracle_coulom/coulom_trace"
if [ ! -x "$coulom" ] &&
   [ -x "$root/tests/oracle_coulom/build.sh" ] &&
   [ -f "$root/reference/emulators/emulateur_to8d/source/dc6809emul.c" ]; then
    "$root/tests/oracle_coulom/build.sh" >/dev/null
fi
if [ -x "$coulom" ]; then
    "$coulom" "$bin" > "$tmp/coulom.jsonl"
    if ! python3 "$root/tools/oracle/compare_trace.py" --cycles-only \
            "$tmp/qemu.log" "$tmp/coulom.jsonl" > "$tmp/coulom.out" 2>&1; then
        echo "Coulom mismatch on $(basename "$bin")"
        sed 's/^/  /' "$tmp/coulom.out"
        rc=1
    fi
fi

if [ "$rc" -eq 0 ]; then
    echo "OK: $(basename "$bin")"
fi
exit "$rc"
