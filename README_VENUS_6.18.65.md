# Xiaomi Mi 11 (venus / SM8350) Linux 6.18.65 kernel source

This directory is a full filesystem snapshot of the verified Venus 6.18.65 working tree. It includes the complete kernel source, vendor/BSP adaptation files, build scripts, pinned SukiSU prebuilts, and the KernelSU source snapshot.

## Source identity

- Device: Xiaomi Mi 11, codename `venus`, Qualcomm SM8350
- Linux source version: `6.18.65`
- Source worktree branch at snapshot time: `codex/venus-6.18.65`
- Source worktree commit at snapshot time: `3d3248045d37bc2f982140906716924aa0970774`
- KernelSU submodule snapshot: `b34a3c98b027c21e1e12aee21122b9115657296e`
- Target boot identity is intentionally separate from the source version. The verified build displays the selected Android 17 / 6.18.21 vendor-compatible UTS identity while the actual source version remains 6.18.65.

## Important implementation notes

- MEMLAT supports real hardware PMU events. The load/cpufreq fallback remains in source as a fail-safe only; the verified runtime with the companion KSU SELinux policy produced real non-zero instruction and memory counters and did not enter fallback mode.
- The KGSL/SMMU power vote is scoped to the KGSL map/unmap transaction. Do not reintroduce the experimental global 20 ms / 1 ms delayed SMMU power-off experiments; they caused GPU CX power-off timing issues.
- The companion KernelSU module `venus_memlat_pmu_policy-v1.0.0.zip` contains the narrow SELinux rule `allow kernel kernel perf_event cpu` and is archived separately with the device-test records.
- This source snapshot does not contain the external build output directory. The verified `.config` and build identity / SukiSU ABI profiles are copied into `configs/`.

## Toolchain

Use Android NDK r29 LLVM toolchain (Clang 21.0.0) and pahole v1.30:

```bash
export TOOLCHAIN_BIN=/home/abc/Android/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin
export PAHOLE=/home/abc/sm8350-ack-port/venus-6.18.65/toolchains/pahole-v1.30/bin/pahole
```

The exact host paths above describe the original build machine. Adjust them if this tree is moved.

## Build using the verified configuration

```bash
cd /home/abc/venus-6.18.65-clean
mkdir -p /home/abc/venus-6.18.65-clean-out
cp configs/venus_6.18.65_verified.config /home/abc/venus-6.18.65-clean-out/.config
TOOLCHAIN_BIN="$TOOLCHAIN_BIN" OUT_DIR=/home/abc/venus-6.18.65-clean-out \
PAHOLE="$PAHOLE" SUKISU_LKM_MODE=official SUKISU_OFFICIAL_VARIANT=manager \
VENUS_BUILD_IDENTITY="$PWD/configs/venus_18p_build_identity.json" \
REUSE_CONFIG=1 JOBS=24 bash ./build_venus_bsp618.sh
```

`build_venus_bsp618.sh` requires the source version to be exactly `6.18.65`. The pinned official SukiSU module is verified against the ABI profile during the build.

## Subsequent memory and audio compatibility update

This update includes OCTVM memsw state and MFZ multi-device fixes, ADM/AFE
calibration selection, RTAC stream bookkeeping, Bluetooth DPCM backend sample
rates, AVCS reply lifetime validation, and ADSP GLINK/SMEM compatibility
adapted from the local Venus Linux 5.4.302 implementation.

The checked-in verified configuration is synchronized with the latest tested
6.18.65 build. For that configuration, provide the following device-matched
firmware in the directory specified by `CONFIG_EXTRA_FIRMWARE_DIR` (adjust the
path for another build machine):

- `st_fts_k2.ftb`
- `aw8697_haptic.bin`
- `cs35l41-dsp1-spk-prot-revb2.wmfw`
- `cs35l41-dsp1-spk-prot-revb2.bin`
- `cs35l41-dsp1-spk-prot-RCV-revb2.bin`

Use the original device/vendor firmware; the additional vendor binaries and
device logs are not part of this source update. Do not substitute another
device's speaker calibration.

All seven new source-level regression tests under
`tools/testing/selftests/venus/` passed, as did the complete build and official
SukiSU ABI checks. The latest GLINK compatibility build completed a temporary
boot and a 242-second idle/PCM smoke test. LDAC playback and long-duration
stability remain unverified for this build; do not treat it as a stable release.
The preceding Bluetooth test builds exhibited unexpected reboots.

## Verified build artifact provenance

The final tested kernel artifacts and logs remain in:

`/home/abc/sm8350-ack-port/venus-6.18.65/device-test/cpu-gpu-fix-20261130/memlat-fallback/`

The final kernel Image.gz SHA-256 is recorded in `FINAL_BUILD_PROVENANCE.json` in this directory.

## Safety

This is a source snapshot, not a flash script. No boot/vendor_boot/dtbo/vbmeta partitions are modified by copying or building this source.

## Independent clean-copy full build result

A full build was completed from this clean source directory on 2026-12-01:

- `Image.gz modules`: exit code 0
- Official SukiSU ABI verification: PASS
- Venus build identity verification: PASS
- Archived `.config` and generated `.config`: byte-identical (SHA-256 recorded)
- Build log: `docs/clean-copy-full-build.log`
- Machine-readable result: `docs/CLEAN_COPY_BUILD_VERIFICATION.json`
- Artifact checksums: `docs/clean-copy-build-artifacts.sha256`
- Build output directory: `/home/abc/venus-6.18.65-clean-out`

The newly rebuilt `Image.gz` is a fresh clean-copy build artifact. It was not separately boot-tested on the phone; the earlier boot-tested image and its manifest are retained in the provenance path above. Do not treat a successful compile as a new device boot test.
