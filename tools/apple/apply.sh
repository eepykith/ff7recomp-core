#!/usr/bin/env bash
# The Apple edits to the engine's dependencies (patches/apple/<name>.patch), applied after
# tools/setup_apple.sh has pinned, patched and transformed them. Safe to run again.
#   FFNx                Metal renderer choice, guest memory at a base address, surface resize,
#                       frame pacing and stats, save state file tracking, Darwin portability
#   FFNx-edr            HDR highlights on an EDR screen (enable_edr): a half-float drawable,
#                       the post shaders' highlight boost, the screen's headroom each frame
#   FFNx-1.26-fixes     fixes from FFNx 1.26: KAWAI light and field fades, uncropped fields' camera,
#                       see-through model colors, the external texture flag; battle: the Enemy
#                       Skill aura, Safer Sephiroth's face, tinted palettes, Shadow Flare and the
#                       menu's fade to the screen's edges; plus the music settings a mod asks for
#                       (mod.xml's <FFNxConfig>)
#   FFNx-field-shadow   Advanced lighting's field shadows: the depth offset (no strips cut out by
#                       background tiles) and the fade before lower floors, which FFNx builds for
#                       Direct3D 11 only, on Metal too
#   pcrecomp            Darwin's mmap flags, guest heap double frees, guest globals for the
#                       game's separate library
#   bx, openpsf, highly_experimental, soloud
#                       headers and includes for clang on Darwin; SoLoud's audio session,
#                       pause and resume on iOS
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)"
apply() {   # apply <patch name> <dependency dir>
  local p="$ROOT/patches/apple/$1.patch" d="$ROOT/external/$2"
  if git -C "$d" apply --reverse --check "$p" 2>/dev/null; then
    echo "apple/$1: already applied"
  else
    git -C "$d" apply --whitespace=nowarn "$p"
    echo "apple/$1: applied"
  fi
}
# The FFNx patches' lines sit next to each other: once a later one is in, an earlier one no longer
# checks as applied on its own
applied() { git -C "$ROOT/external/FFNx" apply --reverse --check "$ROOT/patches/apple/$1.patch" 2>/dev/null; }
# A tree set up before one of these patches (or tools/ffnx_edit_android.py) changed can't be patched further
fits() {
  git -C "$ROOT/external/FFNx" apply --check --whitespace=nowarn "$ROOT/patches/apple/$1.patch" 2>/dev/null && return
  echo "apple/$1: doesn't fit external/FFNx, which another version of the engine set up. Nothing was changed." >&2
  echo "Run tools/setup_apple.sh: it sets external/FFNx up again from the start (edits made there are lost)." >&2
  exit 1
}
if applied FFNx-1.26-fixes; then
  echo "apple/FFNx, apple/FFNx-edr, apple/FFNx-1.26-fixes: already applied"
elif applied FFNx-edr; then
  fits FFNx-1.26-fixes
  echo "apple/FFNx, apple/FFNx-edr: already applied"
  apply FFNx-1.26-fixes FFNx
else
  fits FFNx
  apply FFNx FFNx
  apply FFNx-edr FFNx
  apply FFNx-1.26-fixes FFNx
fi
apply FFNx-field-shadow FFNx
apply pcrecomp pcrecomp
apply bx bx
apply highly_experimental deps/highly_experimental
apply soloud deps/soloud
apply openpsf deps/openpsf
