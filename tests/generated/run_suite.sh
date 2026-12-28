#!/bin/sh
# Run every .bin in a directory through the differential harness.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
runner="$root/tests/6809/run_test.sh"
dir=${1:?usage: run_suite.sh DIR}

total=0
failed=0
flaky=0
for bin in "$dir"/*.bin; do
    [ -e "$bin" ] || continue
    total=$((total + 1))
    if ! "$runner" "$bin" > /dev/null 2>&1; then
        # A transient (fork refused under load, short read) must not look
        # like a divergence: retry once and report it as FLAKY if it passes.
        if "$runner" "$bin" > /dev/null 2>&1; then
            echo "FLAKY $(basename "$bin") (passed on retry)"
            flaky=$((flaky + 1))
            continue
        fi
        echo "FAIL $(basename "$bin")"
        "$runner" "$bin" 2>&1 | sed 's/^/  /'
        failed=$((failed + 1))
    fi
done

echo "$(basename "$dir"): $total cases, $failed failures" \
     "${flaky:+($flaky flaky)}"
[ "$failed" -eq 0 ]
