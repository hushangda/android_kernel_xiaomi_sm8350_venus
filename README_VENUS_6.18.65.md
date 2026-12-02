# 小米 11（venus / SM8350）Linux 6.18.65 内核

源码版本由顶层 Makefile 定为 `6.18.65`。默认构建沿用 Android 17 的兼容标识，设备上 `uname -r` 显示 `6.18.21-android17-5-g805aa6adea19-abogki576585092-4k`。显示标识和实际编译器分别记录在构建报告中。[Makefile](Makefile) · [构建标识配置](configs/venus_18p_build_identity.json)

## 源码入口

本轮整理以 `3506aae3b` 的音频和 ADSP 修订为起点，将后续工作区改动按子系统提交。可用 `git log --reverse --oneline 3506aae3b..HEAD` 查看。

| 范围 | 入口及用途 |
| --- | --- |
| 构建与配置 | [6.18 构建脚本](build_venus_bsp618.sh)、[板级 defconfig](arch/arm64/configs/venus_bsp618_defconfig)、[完整构建配置](configs/venus_6.18.65_verified.config)。复现本次配置使用完整配置。 |
| 内存与存储 | [内存管理](mm/) 包含 SmartCache、MTMR、mTHP、内存池及监控。[MI 回收](drivers/staging/mi-reclaim/)、[ZRAM](drivers/block/zram/)、[F2FS I/O 延迟统计](fs/f2fs/mi_iostat_enhance.c) 是相关入口。 |
| 调度与系统监控 | [XR QoS](kernel/sched/xr_qos_device.c)、[WALT](kernel/sched/walt/)、[启动阶段记录](kernel/mi_bootmonitor.c)、[CPU 负载事件](kernel/mi_mimon.c)。 |
| DMA 与相机 | [ION 内存堆](drivers/staging/android/ion/heaps/) 包含 extent pool 和大页分配。[相机缓冲区管理](techpack/camera_venus/drivers/cam_req_mgr/cam_mem_mgr.c) 和 [相机 SMMU](techpack/camera_venus/drivers/cam_smmu/cam_smmu_api.c) 处理映射长度及失败回收。 |
| 板级接口 | [NFC/eSE](drivers/nfc/qti/)、[SMEM 平台信息](drivers/soc/qcom/socinfo.c)、[电池](drivers/power/supply/qti_battery_charger_venus.c)、[温控](drivers/thermal/mi_thermal_message.c)、[音频与 ADSP](techpack/audio/)。 |
| SukiSU | [KernelSU 源码快照](KernelSU/)、[固定版本的预编译模块](prebuilts/sukisu/v3.0.0/)、[manager 模块 ABI 配置](scripts/venus_sukisu_official_apk_abi.json)。 |

## 从源码根目录构建

下例适用于 Linux x86_64 主机，使用 Android NDK r29 的 Clang 21.0.0 和 pahole v1.30。源码内置构建所需的五个原机固件（`prebuilts/firmware/venus/`）。NDK 与 pahole 是外部工具依赖；`OUT_DIR` 使用源码之外的目录，避免污染源码。

源码内的固件目录包含这五个经 SHA-256 核验的 Venus 文件。构建会将其嵌入内核。

- `st_fts_k2.ftb`
- `aw8697_haptic.bin`
- `cs35l41-dsp1-spk-prot-revb2.wmfw`
- `cs35l41-dsp1-spk-prot-revb2.bin`
- `cs35l41-dsp1-spk-prot-RCV-revb2.bin`

```bash
work=$(cd .. && pwd)
ndk=${ANDROID_NDK_HOME:-"$HOME/Android/Sdk/ndk/29.0.14206865"}
export TOOLCHAIN_BIN=${TOOLCHAIN_BIN:-"$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin"}
export PAHOLE=${PAHOLE:-"$work/venus-6.18.65-toolchains/pahole-v1.30/bin/pahole"}
export LD_LIBRARY_PATH="$(dirname "$PAHOLE")/../lib:$(dirname "$PAHOLE")/../lib64:${LD_LIBRARY_PATH:-}"
export OUT_DIR=${OUT_DIR:-"$PWD-out"}
mkdir -p "$OUT_DIR"
test -f "$OUT_DIR/.config" || cp configs/venus_6.18.65_verified.config "$OUT_DIR/.config"

# 固件放在其他位置时，先将 VENUS_FIRMWARE_DIR 设为该目录。
if [[ -n ${VENUS_FIRMWARE_DIR:-} ]]; then
    scripts/config --file "$OUT_DIR/.config" --set-str EXTRA_FIRMWARE_DIR "$(realpath -e "$VENUS_FIRMWARE_DIR")"
fi

REUSE_CONFIG=1 SUKISU_LKM_MODE=official SUKISU_OFFICIAL_VARIANT=manager \
    VENUS_BUILD_IDENTITY="$PWD/configs/venus_18p_build_identity.json" \
    bash ./build_venus_bsp618.sh
```

脚本从输出目录读取 `.config`，构建 `arch/arm64/boot/Image.gz` 和 `modules`，并写入 `sukisu-official-verification.json`、`venus-build-identity-verification.json`。可用 `JOBS` 设置并行数。

## 主机回归

以下四个用例对应本轮新增的内置监控、内存故障诊断、F2FS 统计和 NFC/eSE 冷复位。它们在主机上编译并运行源码中的相关函数。[Venus 测试目录](tools/testing/selftests/venus/)

```bash
(
    set -e
    for test in builtin_monitor mem_fault_dfx iostat_enhance nfc_ese_reset; do
        python3 -B "tools/testing/selftests/venus/${test}_test.py"
    done
)
```

## Historical source snapshot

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

## Historical memory and audio compatibility update

This update includes OCTVM memsw state and MFZ multi-device fixes, ADM/AFE
calibration selection, RTAC stream bookkeeping, Bluetooth DPCM backend sample
rates, AVCS reply lifetime validation, and ADSP GLINK/SMEM compatibility
adapted from the local Venus Linux 5.4.302 implementation.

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

## 当前整理版本

本目录从经过 2026-12-02 15:16 全量干净构建验证的
`7fb1942b9ef98a5fe174e510af4e5c8dcdda210a` 创建。保留所有驱动、内核
功能实现、KernelSU 源码及原始官方 LKM 构建输入。历史构建日志和二进制构建
产物存于源码之外。

清理后的唯一构建语义调整是固件目录移入源码、首次构建默认使用完整验证配置；
没有撤销此前的内核功能、驱动或相机修复。

本轮 16 项原生内置实现保留；原厂供体专有算法并非全部等价复现。
该快照延后的五项在下文记录后续适配情况。
ARM32 的历史 vendor DTS 符号链接未改动；不影响 ARM64 Venus 的 Image.gz 构建。
原机 DTB/DTBO、vendor、ROM 等并非此源码快照的一部分。

既有验证资料：
`/home/abc/WORK/venus-6.18.65-source-20261202/`
。真机验证以此前临时启动的对应镜像为准，不把新编译成功等同于新真机测试。

## Venus 新 ROM 的 GPU、网络和调度接口

- `CONFIG_VENUS_POWERINSIGHT_GPU` 通过 `/dev/powerinsight` 向小米 GPU ioctl 提供 Adreno 660 各频率的忙时和空闲时间。内核从 KGSL 取得 Hz、µs 累计计数，按 PowerInsight 的读取周期返回差值。ROM 侧的 V2 AIDL 服务与依赖由 [MiPowerHAL 提取脚本](tools/venus/mipowerhal/stage.sh) 从供体生成。[小米 17 GPU 接口参考](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/45705be1220b4cfa8100516ad86711656c0b634e/drivers/powerinsight)
- `CONFIG_XIAOMI_MINET` 提供 `minet_genl` 以及按 UID 的网络统计和 WLAN 活动通知。配套 `minetd`、Binder 服务与 init 文件见 [MiNet](tools/venus/minet/)。
- `CONFIG_XIAOMI_METIS_PERSIST_VIP` 提供持久 VIP TID 的登记和清除，通过 Venus WALT 的 MVP 队列调度。该选项只覆盖这个接口，完整 Metis 版本、`/dev/metis` 和其余 TurboSched 策略仍待适配。[SurfaceFlinger 配套](tools/venus/metis/)
- Venus 真机 WLAN 是 QCA6490，PCI ID 为 `17cb:1103`。已查的 18P Wonder 物理后端面向其他 PCI ID 或 IPCI。当前 Venus 的设备树和驱动缺少匹配的 WonderTap 提供方。板级配置保留现有 WLAN 路径。
