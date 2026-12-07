#!/bin/sh
# Differential tests for all recompiled HP3 modules against Unicorn:
#   tests/difftest/run_all.sh [funcs] [seeds]
# Logs are written to build/difftest_<stem>.log, summary printed to stdout.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FUNCS=${1:-1500}
SEEDS=${2:-4}
SYSDIR="$ROOT/game/system"
[ -d "$SYSDIR" ] || SYSDIR="$ROOT/game/System"
export UC_IGNORE_REG_BREAK=1
fail=0
for stem in msvcr70 core engine window windrv d3ddrv fire ipdrv gui kwgame alaudio hppoa_exe; do
  h="$ROOT/build/mac/tests/difftest/difftest_$stem"
  [ -x "$h" ] || continue
  case $stem in
    hppoa_exe) mod=$(ls "$SYSDIR" | grep -i "^hppoa\.exe$" | head -1) ;;
    msvcr70) mod=$(ls "$SYSDIR" | grep -i "^msvcr70\.dll$" | head -1) ;;
    *) mod=$(ls "$SYSDIR" | grep -i "^$stem\.dll$" | head -1) ;;
  esac
  [ -n "$mod" ] || { echo "== $stem: MISSING in $SYSDIR"; fail=1; continue; }
  log="$ROOT/build/difftest_$stem.log"
  "$ROOT/tools/.venv/bin/python" -I "$ROOT/tests/difftest/difftest.py" --harness "$h" --game "$SYSDIR" \
      --module "$mod" --funcs "$FUNCS" --seeds "$SEEDS" > "$log" 2>&1
  rc=$?
  echo "== $mod: $(grep 'tests in' "$log" || tail -1 "$log")"
  grep '^FAIL' "$log"
  [ $rc -eq 0 ] || fail=1
done
exit $fail
