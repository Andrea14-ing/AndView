#!/bin/sh
# Runs every GUI suite in the isolated Xephyr display :7, each on a fresh copy of its fixtures.
# Usage: tests/gui/run_all.sh [work folder] [suite ...]   (default: a temporary folder, all suites)
set -u
cd "$(dirname "$0")/../.."
WORK=${1:-$(mktemp -d)}
[ $# -gt 0 ] && shift
SUITES=${*:-viewer tools rotate save modes color video shadows lab measure batch profiles colorspaces retouch single quality qr}
python3 tests/gui/fixtures.py "$WORK" || exit 1
fail=0
for t in $SUITES; do
    rm -rf "$WORK/gt" "$WORK/rtest" "$WORK/ca" "$WORK/sh" "$WORK/lab" "$WORK/msr" "$WORK/bt" "$WORK/pf" "$WORK/cs" "$WORK/rt" "$WORK/si" "$WORK/cfg"
    for f in gt rtest ca; do cp -rp "$WORK/fixtures/$f" "$WORK/$f"; done
    python3 tests/gui/stop_apps.py; sleep 0.5
    timeout 600 python3 -u tests/gui/test_$t.py "$WORK" > "$WORK/result_$t.txt" 2>&1 || fail=1
    printf '%-8s %s\n' "$t" "$(tail -1 "$WORK/result_$t.txt")"
    grep '^FAIL\|Traceback\|Error' "$WORK/result_$t.txt"
done
python3 tests/gui/stop_apps.py; pkill -f "^Xephyr :7"
echo "results and screenshots: $WORK"
exit $fail
