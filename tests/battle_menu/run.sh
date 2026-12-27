#!/usr/bin/env bash
# The touch battle menu's steering and auto battle (src/ffnx_port/battle_menu.cpp) against a small
# stand-in for the game's battle menu. Needs no game files.
#   bash tests/battle_menu/run.sh
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/build/tests"; mkdir -p "$OUT"
c++ -std=c++20 -O1 -Wall -Wno-unused-function -I"$ROOT/tests/battle_menu/stubs" -I"$ROOT/src/ffnx_port" -I"$ROOT/src/host" \
  "$ROOT/tests/battle_menu/battle_menu_test.cpp" -o "$OUT/battle_menu_test"
exec "$OUT/battle_menu_test"
