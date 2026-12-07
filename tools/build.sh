#!/bin/sh
# Build HP3NX: tools/build.sh mac|mac-san|mac-rus|switch|switch-rus|switch-pgo [cmake targets...]
# mac-san    — macOS ARM64 with ASan + UBSan (build/mac-san).
# -rus       — Russian variant (SNX_VARIANT=rus, build/gen-rus, build/<plat>-rus).
# switch     — Nintendo Switch NRO (SNX_PIN=ON; auto-uses build/gen-f32 if present, else build/gen;
#              auto-uses build/pgo if build/pgo/stamp exists — disable with SNX_PGO=).
# switch-pgo — Switch instrumented PGO build (build/switch-pgo, SNX_PGO=gen).
# Override generated C directory for any target with SNX_GEN_DIR=/path/to/gen.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PLAT=${1:-mac}
[ $# -gt 0 ] && shift
case "$PLAT" in
  *-rus) VARIANT=rus ;;
  *)     VARIANT= ;;
esac
PGO=${SNX_PGO-auto}
if [ "$PLAT" = switch-pgo ]; then
  PGO=gen
elif [ "$PGO" = auto ]; then
  PGO=
  case "$PLAT" in switch*) [ -f "$ROOT/build/pgo/stamp" ] && PGO=use ;; esac
fi

# Resolve generated C directory (explicit SNX_GEN_DIR env overrides auto-selection)
if [ -n "${SNX_GEN_DIR:-}" ]; then
  GEN_DIR=$SNX_GEN_DIR
elif [ -n "$VARIANT" ]; then
  GEN_DIR="$ROOT/build/gen-$VARIANT"
else
  case "$PLAT" in
    switch*)
      if [ -d "$ROOT/build/gen-f32" ]; then
        GEN_DIR="$ROOT/build/gen-f32"
      else
        GEN_DIR="$ROOT/build/gen"
      fi
      ;;
    *)
      GEN_DIR="$ROOT/build/gen"
      ;;
  esac
fi

CLEAN=
case "$PLAT" in
  mac|mac-rus)
    cmake -S "$ROOT" -B "$ROOT/build/$PLAT" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
          -DSNX_VARIANT="$VARIANT" -DSNX_GEN_DIR="$GEN_DIR" >/dev/null
    ;;
  mac-san)
    cmake -S "$ROOT" -B "$ROOT/build/$PLAT" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
          -DSNX_VARIANT="$VARIANT" -DSNX_GEN_DIR="$GEN_DIR" "-DSNX_SANITIZE=address;undefined" >/dev/null
    ;;
  switch|switch-rus|switch-pgo)
    : "${DEVKITPRO:=/opt/devkitpro}"
    export DEVKITPRO
    PATH="$DEVKITPRO/tools/bin:$PATH"
    export PATH
    cmake -S "$ROOT" -B "$ROOT/build/$PLAT" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
          -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" -DSNX_VARIANT="$VARIANT" \
          -DSNX_GEN_DIR="$GEN_DIR" -DSNX_PGO="$PGO" >/dev/null
    # Profile and gen-dir switches require a clean rebuild of object files
    STAMP="$ROOT/build/$PLAT/pgo.stamp"
    WANT="$PGO|$GEN_DIR"
    [ "$PGO" = use ] && WANT="use $(cat "$ROOT/build/pgo/stamp" 2>/dev/null || echo none)|$GEN_DIR"
    if [ "$(cat "$STAMP" 2>/dev/null || true)" != "$WANT" ]; then
      CLEAN=--clean-first
    fi
    ;;
  *)
    echo "usage: $0 mac|mac-san|mac-rus|switch|switch-rus|switch-pgo [targets...]" >&2
    exit 2
    ;;
esac
if [ $# -gt 0 ]; then
  cmake --build "$ROOT/build/$PLAT" $CLEAN --target "$@"
else
  cmake --build "$ROOT/build/$PLAT" $CLEAN
fi
case "$PLAT" in
  switch*) printf '%s\n' "$WANT" > "$STAMP" ;;
esac
