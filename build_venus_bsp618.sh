#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")" && pwd)
out=${OUT_DIR:-"${root}-out"}
mode=${SUKISU_LKM_MODE:-official}
case "$mode" in
    official|local) ;;
    *) echo "SUKISU_LKM_MODE must be official or local" >&2; exit 1 ;;
esac
mkdir -p "$out"
out=$(cd "$out" && pwd)
if [[ -n ${TOOLCHAIN_BIN:-} ]]; then
    export PATH="$TOOLCHAIN_BIN:$PATH"
fi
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

# First build uses the complete validated configuration, not a reduced
# board defconfig. Existing output configurations remain user-controlled.
# REUSE_CONFIG=0 explicitly regenerates the board defconfig.
if [[ ${REUSE_CONFIG:-1} == 1 ]]; then
    if [[ ! -f $out/.config ]]; then
        cp "$root/configs/venus_6.18.65_verified.config" "$out/.config"
    fi
    make "${args[@]}" olddefconfig
else
    make "${args[@]}" venus_bsp618_defconfig
fi

if [[ $mode == official ]]; then
    fragment="$root/arch/arm64/configs/venus_sukisu_official.config"
    if ! "$root/scripts/kconfig/merge_config.sh" -m -O "$out" \
        "$out/.config" "$fragment" > "$out/sukisu-official-config-merge.log" 2>&1; then
        cat "$out/sukisu-official-config-merge.log" >&2
        exit 1
    fi
    make "${args[@]}" olddefconfig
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
else
    make "${args[@]}" KBUILD_MODPOST_WARN= -j"$jobs" Image.gz modules
fi
if [[ $identity_profile != none ]]; then
    python3 -B "$root/scripts/venus_kernel_identity.py" \
        --profile "$identity_profile" --verify-out "$out"
fi
sha256sum "$out/arch/arm64/boot/Image.gz"
