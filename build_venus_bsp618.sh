#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")" && pwd)
# The ROM-compatible profile is the default output. Keep experimental builds
# separate by setting OUT_DIR explicitly.
out=${OUT_DIR:-"${root}-rom-compat-out"}
mode=${SUKISU_LKM_MODE:-official}
case "$mode" in
    official|local) ;;
    *) echo "SUKISU_LKM_MODE must be official or local" >&2; exit 1 ;;
esac

# Reuse the toolchain that produced the verified Venus Android 17 kernel:
# NDK r29 / Clang 21. Honor explicit paths first, then discover local SDKs.
if [[ -z ${TOOLCHAIN_BIN:-} ]]; then
    ndk_candidates=()
    [[ -z ${ANDROID_NDK_BIN:-} ]] || ndk_candidates+=("$ANDROID_NDK_BIN")
    for sdk_root in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}"; do
        [[ -n "$sdk_root" ]] || continue
        ndk_candidates+=("$sdk_root/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin")
    done
    for ndk_root in "${ANDROID_NDK_HOME:-}" "$HOME/Android/Sdk/ndk/29.0.14206865" \
                    "$HOME/android_kernel_xiaomi_sm8350_venus/Sdk/ndk/29.0.14206865"; do
        [[ -n "$ndk_root" ]] || continue
        ndk_candidates+=("$ndk_root/toolchains/llvm/prebuilt/linux-x86_64/bin" "$ndk_root/bin" "$ndk_root")
    done
    for candidate in "${ndk_candidates[@]}"; do
        if [[ -x "$candidate/clang" && -x "$candidate/ld.lld" ]]; then
            TOOLCHAIN_BIN=$candidate
            break
        fi
    done
fi
if [[ -n ${TOOLCHAIN_BIN:-} ]]; then
    export PATH="$TOOLCHAIN_BIN:$PATH"
fi
# Kconfig records the Rust toolchain version when it is available.
[[ ! -d "$HOME/.cargo/bin" ]] || export PATH="$HOME/.cargo/bin:$PATH"
if ! command -v clang >/dev/null 2>&1; then
    echo "clang not found; install Android NDK r29 or set TOOLCHAIN_BIN" >&2
    exit 1
fi
clang_version=$(clang --version 2>&1 | head -1)
if [[ "$clang_version" != *"clang version 21.0.0"* ]]; then
    echo "Expected the verified Android NDK Clang 21.0.0, found: $clang_version" >&2
    echo "Set TOOLCHAIN_BIN to NDK r29's toolchains/llvm/prebuilt/linux-x86_64/bin" >&2
    exit 1
fi

# Official SukiSU ABI validation requires pahole >= 1.27. Prefer the pinned
# local v1.30 build and load its private shared libraries automatically.
if [[ -z ${PAHOLE:-} ]]; then
    bundled_pahole="$root/../venus-6.18.65-toolchains/pahole-v1.30/bin/pahole"
    [[ ! -x "$bundled_pahole" ]] || PAHOLE=$bundled_pahole
fi
if [[ -n ${PAHOLE:-} ]]; then
    pahole_path=$(command -v "$PAHOLE" 2>/dev/null || true)
    if [[ "$pahole_path" == */bin/pahole ]]; then
        pahole_root=${pahole_path%/bin/pahole}
        if [[ -d "$pahole_root/lib" ]]; then
            export LD_LIBRARY_PATH="$pahole_root/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        fi
    fi
fi

mkdir -p "$out"
out=$(cd "$out" && pwd)
# Keep the active output directory self-describing; never leave an old success
# summary beside a failed or interrupted build.
rm -f "$out/build-final.log"
build_log="$out/build.log"
exec > >(tee "$build_log") 2>&1
echo "Build started: $(date --iso-8601=seconds)"
echo "Source root: $root"
echo "Output directory: $out"
args=(-C "$root" O="$out" ARCH=arm64 LLVM=1 LLVM_IAS=1)
jobs=${JOBS:-$(nproc)}
version=$(make -s --no-print-directory "${args[@]}" kernelversion)
if [[ $version != 6.18.65 ]]; then
    echo "Expected Linux 6.18.65, found $version" >&2
    exit 1
fi

# Reproduce the requested boot identity without changing the source version,
# compiler selection or board configuration. Use "none" for native metadata.
identity_profile=${VENUS_BUILD_IDENTITY:-"$root/scripts/venus_18p_build_identity.json"}
if [[ $identity_profile != none ]]; then
    identity_env=$(python3 -B "$root/scripts/venus_kernel_identity.py" \
        --profile "$identity_profile" --emit-shell)
    eval "$identity_env"
    args+=(KERNELRELEASE="$VENUS_KERNEL_RELEASE")
    echo "Kernel display identity: $VENUS_KERNEL_RELEASE"
    echo "Actual source version: $version"
fi

sukisu_result="not run"
if [[ $mode == official ]]; then
    official_variant=${SUKISU_OFFICIAL_VARIANT:-manager}
    case "$official_variant" in
        manager)
            profile="$root/scripts/venus_sukisu_official_apk_abi.json"
            default_official_module="$root/prebuilts/sukisu/v3.0.0/apk-arm64-v8a/kernelsu.ko"
            ;;
        release)
            profile="$root/scripts/venus_sukisu_official_abi.json"
            default_official_module="$root/prebuilts/sukisu/v3.0.0/lkm-aarch64-android17-6.18_kernelsu.ko"
            ;;
        *) echo "SUKISU_OFFICIAL_VARIANT must be manager or release" >&2; exit 1 ;;
    esac
    pahole_cmd=${PAHOLE:-pahole}
    pahole_version=$("$root/scripts/pahole-version.sh" "$pahole_cmd") || {
        echo "Set PAHOLE to an executable pahole >= v1.27" >&2
        exit 1
    }
    if [[ ! $pahole_version =~ ^[0-9]+$ ]] || (( pahole_version < 127 )); then
        echo "Official ABI build needs pahole >= v1.27 (dynamic per-CPU variable table). Set PAHOLE to the newer tool." >&2
        exit 1
    fi
    export PAHOLE="$pahole_cmd"
    echo "Clang: $(command -v clang) ($clang_version)"
    echo "pahole: $pahole_cmd (v${pahole_version:0:1}.${pahole_version:1})"
    args+=(PAHOLE="$pahole_cmd")
    official_module=${SUKISU_OFFICIAL_KO:-"$default_official_module"}
    official_sha=$(python3 - "$profile" "$official_module" <<'PY'
import hashlib, json, pathlib, sys
profile = json.loads(pathlib.Path(sys.argv[1]).read_text())
expected = profile['module_sha256']
actual = hashlib.sha256(pathlib.Path(sys.argv[2]).read_bytes()).hexdigest()
if actual != expected:
    raise SystemExit('Official KO SHA-256 differs from the pinned ABI profile: ' + actual)
print(expected)
PY
    )
fi

# First build uses the complete ROM configuration. Older output directories
# may still have the Venus /metadata logger enabled.
# REUSE_CONFIG=0 explicitly regenerates the board defconfig.
if [[ ${REUSE_CONFIG:-1} == 1 ]]; then
    if [[ ! -f $out/.config ]]; then
        cp "$root/configs/venus_6.18.65_verified.config" "$out/.config"
    elif grep -Fxq 'CONFIG_VENUS_BOOTTRACE=y' "$out/.config"; then
        "$root/scripts/config" --file "$out/.config" --disable VENUS_BOOTTRACE
    fi
    make "${args[@]}" olddefconfig
else
    make "${args[@]}" venus_bsp618_defconfig
fi

check_venus_profile_config() {
    python3 - "$out/.config" <<'PYCONFIG'
import pathlib, sys
values = {}
for line in pathlib.Path(sys.argv[1]).read_text().splitlines():
    if line.startswith('CONFIG_') and '=' in line:
        key, value = line.split('=', 1)
        values[key] = value
    elif line.startswith('# CONFIG_') and line.endswith(' is not set'):
        values[line[2:-11]] = 'n'
expected = {
    'CONFIG_VENUS_BOOTTRACE': 'n',
    'CONFIG_LOCALVERSION': '"-venus-bsp618"',
    'CONFIG_LOCALVERSION_AUTO': 'y',
    'CONFIG_MODULES': 'y',
    'CONFIG_KSU': 'm',
    'CONFIG_XIAOMI_METIS_PERSIST_VIP': 'y',
    'CONFIG_XIAOMI_MINET': 'y',
    'CONFIG_VENUS_POWERINSIGHT_GPU': 'y',
    'CONFIG_VENUS_POWERINSIGHT_MODEM': 'y',
}
bad = {key: (want, values.get(key, 'n')) for key, want in expected.items()
       if values.get(key, 'n') != want}
if bad:
    raise SystemExit('Not the verified Venus ROM-compatible config: ' + repr(bad))
print('Venus ROM profile config: PASS')
PYCONFIG
}
check_venus_profile_config

if [[ $mode == official ]]; then
    fragment="$root/arch/arm64/configs/venus_sukisu_official.config"
    if ! "$root/scripts/kconfig/merge_config.sh" -m -O "$out" \
        "$out/.config" "$fragment" > "$out/sukisu-official-config-merge.log" 2>&1; then
        cat "$out/sukisu-official-config-merge.log" >&2
        exit 1
    fi
    make "${args[@]}" olddefconfig
    check_venus_profile_config
    python3 - "$fragment" "$out/.config" <<'PY'
import pathlib, sys
def values(path):
    result = {}
    for line in pathlib.Path(path).read_text().splitlines():
        if line.startswith('CONFIG_') and '=' in line:
            key, value = line.split('=', 1)
            result[key] = value
        elif line.startswith('# CONFIG_') and line.endswith(' is not set'):
            result[line[2:-11]] = 'n'
    return result
expected, actual = map(values, sys.argv[1:])
bad = {k: (v, actual.get(k, 'n')) for k, v in expected.items()
       if actual.get(k, 'n') != v}
if bad:
    raise SystemExit('Official ABI configuration requirements not satisfied: ' + repr(bad))
PY

    # Skip the local SukiSU source only in Kbuild. Saved config remains KSU=m.
    # All ordinary kernel/modules MODPOST checks stay strict.
    make "${args[@]}" CONFIG_KSU=n KBUILD_MODPOST_WARN= -j"$jobs" Image.gz modules
    host_cc=${HOSTCC:-cc}
    "$host_cc" -O2 -Wall -Wextra -Werror \
        -I"$root/tools/lib/bpf" -I"$root/tools/include" -I"$root/tools/include/uapi" \
        "$root/scripts/verify_venus_sukisu_btf.c" \
        "$out/tools/bpf/resolve_btfids/libbpf/libbpf.a" -lelf -lz \
        -o "$out/verify-venus-sukisu-btf"
    report="$out/sukisu-official-verification.json"
    verify_status=0
    python3 -B "$root/scripts/verify_venus_official_sukisu.py" \
        --out "$out" --module "$official_module" \
        --expected-sha256 "$official_sha" \
        --btf-check "$out/verify-venus-sukisu-btf" --abi-profile "$profile" \
        > "$report" || verify_status=$?
    python3 - "$report" <<'PY'
import json, pathlib, sys
p = pathlib.Path(sys.argv[1])
r = json.loads(p.read_text())
print('Official SukiSU verification:', 'PASS' if r.get('ok') else 'FAIL')
print('Full report:', p)
for error in r.get('errors', []):
    print(error)
for name, result in r.get('checks', {}).items():
    if isinstance(result, dict) and not result.get('ok', False):
        print('Failed check:', name)
PY
    if [[ $verify_status != 0 ]]; then
        exit "$verify_status"
    fi
    install -m 0644 "$official_module" "$out/kernelsu.ko"
    printf '%s  %s\n' "$official_sha" "$out/kernelsu.ko" | sha256sum --check --status
    echo "Original official $official_variant KO (early ksuinit loading required):"
    sha256sum "$out/kernelsu.ko"
    sukisu_result="PASS"
elif grep -qx 'CONFIG_KSU=m' "$out/.config"; then
    # Optional locally compiled LKM; private-symbol MODPOST is scoped to KSU.
    make "${args[@]}" CONFIG_KSU=n KBUILD_MODPOST_WARN= -j"$jobs" Image.gz modules
    make "${args[@]}" M="$root/KernelSU/kernel" \
        MO="$out/drivers/kernelsu" KBUILD_MODPOST_WARN=1 -j"$jobs" modules
    python3 "$root/scripts/verify_venus_sukisu_lkm.py" --out "$out" \
        > "$out/sukisu-lkm-verification.json"
    cat "$out/sukisu-lkm-verification.json"
    if ! grep -qx 'drivers/kernelsu/kernelsu.o' "$out/modules.order"; then
        printf '%s\n' 'drivers/kernelsu/kernelsu.o' >> "$out/modules.order"
    fi
    install -m 0644 "$out/drivers/kernelsu/kernelsu.ko" "$out/kernelsu.ko"
    sha256sum "$out/kernelsu.ko"
    sukisu_result="PASS"
else
    make "${args[@]}" KBUILD_MODPOST_WARN= -j"$jobs" Image.gz modules
fi
identity_result="SKIPPED"
if [[ $identity_profile != none ]]; then
    python3 -B "$root/scripts/venus_kernel_identity.py" \
        --profile "$identity_profile" --verify-out "$out"
    identity_result="PASS"
fi
image_sha=$(sha256sum "$out/arch/arm64/boot/Image.gz" | awk '{print $1}')
config_sha=$(sha256sum "$out/.config" | awk '{print $1}')
source_branch=$(git -C "$root" branch --show-current 2>/dev/null || echo unknown)
source_commit=$(git -C "$root" rev-parse HEAD 2>/dev/null || echo unknown)
if [[ -z $(git -C "$root" status --porcelain 2>/dev/null) ]]; then
    source_state=clean
else
    source_state=dirty
fi
{
    echo "Build completed: $(date --iso-8601=seconds)"
    echo "Source root: $root"
    echo "Source branch: $source_branch"
    echo "Source commit: $source_commit"
    echo "Source worktree: $source_state"
    echo "Source kernelversion: $version"
    echo "Runtime kernel release: $(cat "$out/include/config/kernel.release")"
    echo "Clang: $(command -v clang) ($clang_version)"
    echo "pahole: ${PAHOLE:-not used}"
    echo "SukiSU mode: $mode"
    echo "SukiSU verification: $sukisu_result"
    echo "Kernel identity verification: $identity_result"
    echo "Config SHA-256: $config_sha"
    echo "Image.gz: $out/arch/arm64/boot/Image.gz"
    echo "Image.gz SHA-256: $image_sha"
    echo "modules.order entries: $(wc -l < "$out/modules.order")"
} | tee "$out/build-final.log"
