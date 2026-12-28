#!/bin/sh
# Run every tests/6809/*.bin through run_test.sh.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
if [ ! -f "$root/tools/oracle/run_trace.py" ]; then
    echo "6809: SKIP (tools/oracle not present)"
    exit 0
fi
failed=0

for bin in "$here"/*.bin; do
    [ -e "$bin" ] || continue
    printf '%-12s ' "$(basename "$bin")"
    if "$here/run_test.sh" "$bin"; then
        :
    else
        failed=1
    fi
done

exit "$failed"
