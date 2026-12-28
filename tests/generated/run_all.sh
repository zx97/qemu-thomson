#!/bin/sh
# Generate and run every differential suite: opcodes, control flow, indexing.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
if [ ! -f "$root/tools/oracle/gen_tests.py" ]; then
    echo "generated: SKIP (tools/oracle not present)"
    exit 0
fi
suite="$here/run_suite.sh"
rc=0

rm -rf "$here/cases" "$here/control" "$here/index"
mkdir -p "$here/cases" "$here/control" "$here/index"

python3 "$root/tools/oracle/gen_tests.py" "$here/cases" > "$here/manifest.txt"
python3 "$root/tools/oracle/gen_control.py" "$here/control"
python3 "$root/tools/oracle/gen_index.py" "$here/index"

"$suite" "$here/cases" || rc=1
"$suite" "$here/control" || rc=1
"$suite" "$here/index" || rc=1

exit "$rc"
