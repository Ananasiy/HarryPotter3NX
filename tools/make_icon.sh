#!/bin/sh
# Иконка NRO 256x256 из локальных файлов игры (в git не идёт): заставка game/help/hppoalogo.bmp (640x480).
# macOS (sips).  tools/make_icon.sh <out.jpg>
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
out=$1
logo=
for cand in "$ROOT/game/help/hppoalogo.bmp" "$ROOT/game/Help/hppoalogo.bmp"; do
  if [ -f "$cand" ]; then
    logo=$cand
    break
  fi
done
if [ -z "$logo" ]; then
  echo "make_icon: no hppoalogo.bmp in game/help" >&2
  exit 1
fi
tmp="$out.tmp.jpg"
mkdir -p "$(dirname "$out")"
sips -s format jpeg -c 480 480 --cropOffset 0 80 "$logo" --out "$tmp" >/dev/null
sips -z 256 256 -s formatOptions 90 "$tmp" --out "$out" >/dev/null
rm -f "$tmp"
