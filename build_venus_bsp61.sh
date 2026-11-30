#!/usr/bin/env bash
# Build-only 5.4 Venus BSP -> ACK 6.1 core development image.
# EXPERIMENTAL: not validated on hardware, never packages boot.img.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")" && pwd)
TC_BIN=${TOOLCHAIN_BIN:-/home/abc/android_kernel_xiaomi_sm8350_venus/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin}
OUT=${OUT_DIR:-/home/abc/sm8350-ack-port/out-6.1-bsp-first-venus}
JOBS=${JOBS:-4}
[[ -x "$TC_BIN/clang" && -x "$TC_BIN/ld.lld" ]] || { echo 'Missing Clang/LLD toolchain' >&2; exit 2; }
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo 'JOBS must be positive integer' >&2; exit 2; }
export PATH="$TC_BIN:$PATH" ARCH=arm64 LLVM=1 LLVM_IAS=1
mkdir -p "$OUT"
ARGS=( -C "$ROOT" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 )
make "${ARGS[@]}" venus_bsp61_defconfig
if ! grep -Fxq 'CONFIG_VENUS_BOOTTRACE=y' "$OUT/.config"; then
  echo 'Debug boottrace was not selected. Do not build.' >&2
  exit 3
fi
make "${ARGS[@]}" -j"$JOBS" Image.gz
printf 'EXPERIMENTAL Image.gz only, NOT bootable/validated: %s\n' "$OUT/arch/arm64/boot/Image.gz"
sha256sum "$OUT/arch/arm64/boot/Image.gz"
