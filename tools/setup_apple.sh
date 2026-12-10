#!/usr/bin/env bash
# Set up the engine for Apple builds (macOS and iOS): the Mac/Unix counterpart of tools/setup.ps1.
# Dependencies go under external/ (gitignored), then tools/apple/apply.sh adds the Apple edits.
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)"
CORE="$ROOT"
EXT="$CORE/external"

pin_repo() {
  local name=$1 url=$2 rev=$3 patch_dir=${4:-}
  local dir="$EXT/$name"
  if [ ! -d "$dir/.git" ]; then
    git clone -q "$url" "$dir"
  fi
  git -C "$dir" fetch -q origin
  # a pin no longer on a branch (bx rewrote its history) is fetched by its hash
  git -C "$dir" cat-file -e "$rev^{commit}" 2>/dev/null || git -C "$dir" fetch -q origin "$rev"
  git -C "$dir" reset -q --hard
  git -C "$dir" clean -qfd
  git -C "$dir" checkout -q "$rev"
  if [ -n "$patch_dir" ] && [ -d "$CORE/$patch_dir" ]; then
    local p
    for p in "$CORE/$patch_dir"/*.patch; do
      [ -f "$p" ] || continue
      # FFNx sources are CRLF; ignore-whitespace keeps git-apply happy on macOS.
      git -C "$dir" apply --ignore-whitespace "$p"
      echo "  applied $name/$(basename "$p")"
    done
  fi
  echo "$name @ $(git -C "$dir" rev-parse --short HEAD)"
}

mkdir -p "$EXT"
pin_repo pcrecomp https://github.com/sp00nznet/pcrecomp.git 35548b8d0fd8aa853da67edcf7cd6134f6b9cdc7 patches/pcrecomp
pin_repo FFNx https://github.com/julianxhokaxhiu/FFNx.git 0adf0b32 patches/ffnx
pin_repo nfsu2-recompiled https://github.com/codepdbh/nfsu2-recompiled.git main
pin_repo bx https://github.com/julianxhokaxhiu/bx.git c99974204c15405b69647d5097af1102e6210c91
pin_repo bimg https://github.com/julianxhokaxhiu/bimg.git 671fe06dd7012a1ab85aa931019ed16112909756
pin_repo bgfx https://github.com/julianxhokaxhiu/bgfx.git 1f93b90898dcc492587b617b397e2d2285dcd0ec patches/bgfx

python3 -I "$CORE/tools/ffnx_port.py" gptr
python3 -I "$CORE/tools/ffnx_port.py" casts
python3 -I "$CORE/tools/ffnx_port.py" calls
python3 -I "$CORE/tools/ffnx_port.py" overrides
python3 -I "$CORE/tools/ffnx_edit_android.py"
bash "$CORE/tools/fetch_deps.sh"
bash "$CORE/tools/apple/apply.sh"
bash "$CORE/tools/apple/build_librashader.sh"   # RetroArch shader presets (#114): needs rustup
echo "Engine ready for Apple builds under $EXT"
