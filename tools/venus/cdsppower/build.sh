#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
if [ "$#" -ne 1 ]; then
    echo "Usage: ANDROID_NDK_HOME=<ndk> $0 <vendor-overlay-directory>" >&2
    exit 2
fi
: "${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME to an Android NDK}"
src=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
kernel=$(CDPATH= cd -- "$src/../../.." && pwd)
out=$1/vendor
cc=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang

mkdir -p "$out/bin" "$out/etc/init"
"$cc" -std=gnu11 -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Wall -Wextra -Werror \
    -fPIE -pie -Wl,-z,relro,-z,now -idirafter "$kernel/include/uapi" \
    "$src/venus_cdsp_power.c" -ldl -o "$out/bin/venus_cdsp_power"
chmod 0755 "$out/bin/venus_cdsp_power"
install -m 0644 "$src/venus_cdsp_power.rc" "$out/etc/init"
