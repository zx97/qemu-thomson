#!/bin/sh
# Unified test runner: every suite of the repository, from the synthetic 6809
# programs to the machine acceptance tests.
#
#   tests/run_all.sh              run everything
#   tests/run_all.sh mo5 to770    run only the named groups (generated, 6809,
#                                 to770, mo5, mo6, pro128, to8, to9p, snapshot)
#
# Missing user ROMs or demo images make a test print SKIP; a SKIP is not a
# failure.  Audio is always muted (THOMSON_MUTE=1).  Exit status is non-zero
# when at least one test fails.
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)

# Tests never play sound, day or night.
THOMSON_MUTE=1
export THOMSON_MUTE

selected="$*"
want() {
    [ -z "$selected" ] && return 0
    for g in $selected; do
        [ "$g" = "$1" ] && return 0
    done
    return 1
}

# run <group> <label> <command...>
# The output of each test is kept in a log; PASS/SKIP/FAIL lines are printed
# live and a failure prints the tail of its log.
tmp=$(mktemp -d -p /dev/shm "${USER:-user}-tests.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
passed=0
skipped=0
failed=0
failed_names=""
n=0

run() {
    group=$1
    label=$2
    shift 2
    want "$group" || return 0
    n=$((n + 1))
    log="$tmp/$n-$(printf '%s' "$label" | tr ' /' '__').log"
    timeout 600 "$@" > "$log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ] && grep -q 'SKIP' "$log" && ! grep -q 'PASS' "$log"; then
        skipped=$((skipped + 1))
        printf '%-30s SKIP\n' "$label"
        sed -n 's/^\(.*SKIP.*\)$/    \1/p' "$log" | head -2
    elif [ "$rc" -eq 0 ]; then
        passed=$((passed + 1))
        printf '%-30s PASS\n' "$label"
        tail -1 "$log" | sed 's/^/    /'
    else
        failed=$((failed + 1))
        failed_names="$failed_names $label"
        printf '%-30s FAIL (%d)\n' "$label" "$rc"
        tail -5 "$log" | sed 's/^/    /'
    fi
}

printf '== Launchers ==\n'
run launchers "launcher scripts" "$here/launcher_check.sh"

printf '== M0/M1 CPU ==\n'
run generated "6809 differential" "$here/generated/run_all.sh"
run 6809      "6809 hand-written" "$here/6809/run_all.sh"
run to770     "to770 smoke" "$here/to770/run_smoke.sh"
run to770     "to770 boot" "$here/to770/run_boottest.sh"
run to770     "to770 timer" "$here/to770/run_timertest.sh"
run to770     "to770 timer cycles" "$here/to770/run_timercycles.sh"
run to770     "to770 cartridge" "$here/to770/run_carttest.sh"
run to770     "to770 cart boot" "$here/to770/run_cartboot.sh"
run to770     "to770 keyboard" python3 "$here/to770/run_keytest.py"
run to770     "to770 game port" python3 "$here/to770/run_joytest.py"
run to770     "to770 pulsar play" "$here/to770/run_pulsar_play.sh"
run to770     "to770 audio" python3 "$here/to770/run_audiotest.py"
run to770     "to770 cassette" "$here/to770/run_cassette.sh"
run to770     "to770 pulsar terrain 1" "$here/to770/run_pulsar_terrain.sh" 1

printf '== M3 machines ==\n'
for m in mo5 mo6 pro128; do
    run "$m" "$m boot" "$here/$m/run_boot.sh"
    run "$m" "$m cassette" "$here/$m/run_cassette.sh"
    run "$m" "$m sd" "$here/$m/run_sd.sh"
    run "$m" "$m fd" "$here/$m/run_fd.sh"
done
run to8  "to8d boot" "$here/to8/run_boot.sh"
run to8  "to8d cart RAM" "$here/to8/run_cartram.sh"
run to8  "to8d keyboard" "$here/to8/run_keyboard.sh"
run to8  "to8d demo" "$here/to8/run_demo.sh"
run to8  "to8d sonic 2" "$here/to8/run_sonic.sh"
run to8  "to8d sap" "$here/to8/run_sap.sh"
run to8  "to8d sddrive" "$here/to8/run_sddrive.sh"
run to8  "to8d clipboard" python3 "$here/clipboard/run_clipboard.py"
run to9p "to9p boot" "$here/to9p/run_boot.sh"
run to9p "to9p sddrive" "$here/to9p/run_sddrive.sh"
run media "media change" python3 "$here/media/run_media_change.py"
run snapshot "to8d snapshot" python3 "$here/snapshot/run_snapshot.py"
run snapshot "to8d state hotkey" python3 "$here/snapshot/run_statekey.py"

printf '\nsummary: %d passed, %d skipped, %d failed\n' \
    "$passed" "$skipped" "$failed"
if [ "$failed" -ne 0 ]; then
    printf 'failed:%s\n' "$failed_names" >&2
    exit 1
fi
exit 0
