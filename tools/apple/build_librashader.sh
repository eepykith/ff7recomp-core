#!/usr/bin/env bash
# Build librashader (RetroArch slang shader presets, GitHub #114) for iOS: the Metal runtime only,
# as a static library (src/apple/slang_metal.mm links it).
# Needs rustup with the aarch64-apple-ios and aarch64-apple-ios-sim targets.
# Source: external/librashader at librashader-capi-v0.12.1 (MPL-2.0 OR GPL-3.0), with
# patches/apple/librashader.patch (0.12.1 gates its Metal import to macOS only).
# Output: build/librashader/<target>/liblibrashader.a and build/librashader/include/librashader.h
#   usage: build_librashader.sh [aarch64-apple-ios | aarch64-apple-ios-sim]...   (default: both)
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)"
SRC="$ROOT/external/librashader"
TAG=librashader-capi-v0.12.1
export PATH="/opt/homebrew/opt/rustup/bin:$HOME/.cargo/bin:$PATH"
export IPHONEOS_DEPLOYMENT_TARGET="${IPHONEOS_DEPLOYMENT_TARGET:-17.0}"
export CARGO_PROFILE_RELEASE_STRIP=debuginfo
# No paths of this Mac in the library (Rust keeps source paths for its panic messages): the
# crates' sources as /cargo, librashader's own as /librashader.
CARGO_HOME_DIR="${CARGO_HOME:-$HOME/.cargo}"
export RUSTFLAGS="${RUSTFLAGS:-} --remap-path-prefix=$CARGO_HOME_DIR=/cargo --remap-path-prefix=$SRC=/librashader --remap-path-prefix=$HOME=/home"

if [ ! -d "$SRC/.git" ]; then
  git clone -q --depth 1 --branch "$TAG" https://github.com/SnowflakePowered/librashader.git "$SRC"
fi
P="$ROOT/patches/apple/librashader.patch"
if ! git -C "$SRC" apply --reverse --check "$P" 2>/dev/null; then
  git -C "$SRC" apply "$P"
  echo "apple/librashader: applied"
fi

targets=("$@")
[ ${#targets[@]} -gt 0 ] || targets=(aarch64-apple-ios aarch64-apple-ios-sim)
for t in "${targets[@]}"; do
  (cd "$SRC" && cargo build -q -p librashader-capi --release --target "$t" \
     --no-default-features --features runtime-metal --lib)
  mkdir -p "$ROOT/build/librashader/$t"
  cp "$SRC/target/$t/release/liblibrashader_capi.a" "$ROOT/build/librashader/$t/liblibrashader.a"
  echo "librashader $t: $(du -h "$ROOT/build/librashader/$t/liblibrashader.a" | cut -f1)"
done
mkdir -p "$ROOT/build/librashader/include"
cp "$SRC/include/librashader.h" "$ROOT/build/librashader/include/"
