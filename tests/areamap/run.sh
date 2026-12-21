#!/usr/bin/env bash
# The area map's items, tested on this Mac with your own game's fields (game/data/field/flevel.lgp).
#   bash tests/areamap/run.sh          the checks
#   bash tests/areamap/run.sh dump     every item, find and thing to look at, to diff two versions
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/build/tests"; mkdir -p "$OUT"
cc -O1 -c "$ROOT/src/mods/lzs.c" -I"$ROOT/src/mods" -o "$OUT/lzs.o"
c++ -std=c++20 -O1 -Wall -Wno-unused-function -I"$ROOT/tests/areamap/stubs" -I"$ROOT/src/ffnx_port" \
  "$ROOT/tests/areamap/areamap_test.cpp" "$OUT/lzs.o" -o "$OUT/areamap_test"
exec "$OUT/areamap_test" "$ROOT/game" "$@"
