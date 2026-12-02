# 小米 11（venus / SM8350）Linux 6.18.65 内核

## 1. 唯一权威源码

本项目唯一维护源码目录：

```text
/home/abc/WORK/android_kernel_xiaomi_sm8350_venus-6.18.65
```

- GitHub：<https://github.com/hushangda/android_kernel_xiaomi_sm8350_venus-6.18.65>
- 分支：`venus-6.18.65`
- 设备：Xiaomi Mi 11 / `venus` / SM8350
- 源码版本：顶层 `Makefile` 的 `VERSION/PATCHLEVEL/SUBLEVEL` = `6.18.65`
- 目标运行标识：`6.18.21-android17-5-g805aa6adea19-abogki576585092-4k`

注意：`6.18.65` 是源码版本；`6.18.21-android17-...` 是为当前 Android 17 ROM 保留的 UTS/kernel release 标识。两者不是同一个版本字段。

## 2. 手机当前运行内核的证据

2026-12-03 通过 ADB 从设备只读采集：

- 设备：`venus` / `M2011K2C`
- Android：17，ROM：`OS4.0.7.0.XPACNXM`
- Vendor：`OS2.0.2.0.UKBCNXM`
- 当前槽位：`_a`，读取分区：`boot_a`
- `uname -r`：`6.18.21-android17-5-g805aa6adea19-abogki576585092-4k`
- `/proc/config.gz` 中包含 `CONFIG_XIAOMI_METIS_PERSIST_VIP=y`、`CONFIG_XIAOMI_MINET=y`、`CONFIG_VENUS_POWERINSIGHT_GPU=y`、`CONFIG_VENUS_POWERINSIGHT_MODEM=y`

从 `boot_a` 提取的 kernel payload 与以下历史构建产物逐字节一致：

```text
历史输出：/home/abc/WORK/venus-node-repair/round2/kernel-out/arch/arm64/boot/Image.gz
SHA-256：be77cacaea831b77dbb6ee6be180e61f5483dd9f8f3a19603bc8d16c96bb504f
```

该历史输出的 `.config` 与手机 `/proc/config.gz` 解压后的配置完全一致，SHA-256 为 `b0ec39bc111dea031b66c20ae2981956d57357ba374e10f5641c5159722150ba`。其生成 Makefile、Kbuild 命令和构建日志均指向本 README 第 1 节的源码目录。

历史 `round2/kernel-out` 是“当前手机镜像的精确匹配证据”，不是今后默认构建目录。该次构建早于后续电池与 UFS 源码修改，因此不要继续拿那份旧 `Image.gz` 代表当前最新源码。

## 3. 三个编译输出目录的职责

| 目录 | 用途 | 是否作为默认构建 |
|---|---|---|
| `android_kernel_xiaomi_sm8350_venus-6.18.65-out/` | 早期普通输出，配置不含当前全部 ROM 功能 | 否，旧输出/实验用途 |
| `android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/` | 当前 ROM 兼容配置的正式输出，配置已与手机当前运行配置同步 | **是，唯一默认输出** |
| `venus-node-repair/round2/kernel-out/` | 历史构建输出，Image.gz 与手机当前 `boot_a` 内核 payload 完全一致 | 否，仅留作历史追溯 |

不要把 `*-out` 目录当作源码；它们只保存 `.config`、`.o`、`vmlinux`、`Image.gz`、`.ko` 和构建报告。

## 4. 默认构建方式

在源码根目录直接执行，不需要手动设置环境变量：

```bash
cd /home/abc/WORK/android_kernel_xiaomi_sm8350_venus-6.18.65
./build_venus_bsp618.sh
```

默认行为已经固定为：

- 输出目录：`/home/abc/WORK/android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out`
- 完整配置：`configs/venus_6.18.65_verified.config`
- 设备兼容标识：`scripts/venus_18p_build_identity.json`
- SukiSU：官方 v3.0.0 manager ABI，使用仓库内固定 SHA-256 的官方 `kernelsu.ko`
- 工具链：Android NDK r29 / Clang 21.0.0、LLD 21.0.0、Rust 1.99.1、pahole v1.30
- `pahole` 私有动态库路径由脚本自动加入 `LD_LIBRARY_PATH`
- 脚本会检查关键 Venus ROM 配置；缺少 Metis、MiNet、PowerInsight GPU 或 Modem Wake 时直接停止，不会静默构建错误配置

关键配置必须保持：

```text
CONFIG_LOCALVERSION="-venus-bsp618"
CONFIG_LOCALVERSION_AUTO=y
CONFIG_MODULES=y
CONFIG_KSU=m
CONFIG_XIAOMI_METIS_PERSIST_VIP=y
CONFIG_XIAOMI_MINET=y
CONFIG_VENUS_POWERINSIGHT_GPU=y
CONFIG_VENUS_POWERINSIGHT_MODEM=y
```

默认输出：

```text
android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/arch/arm64/boot/Image.gz
android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/vmlinux
android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/modules.order
android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/kernelsu.ko
android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/build.log
android_kernel_xiaomi_sm8350_venus-6.18.65-rom-compat-out/build-final.log
```

每次构建都会覆盖更新 `build.log` 和 `build-final.log`；摘要日志记录源码分支/提交、源码是否干净、工具链、配置哈希、镜像哈希和验证结果。可以通过 `JOBS`、`OUT_DIR`、`TOOLCHAIN_BIN`、`PAHOLE` 覆盖并行数、输出目录和工具路径。普通复现不要设置 `REUSE_CONFIG=0`；它会切换到板级 defconfig，而不是默认使用完整的已验证 ROM 配置。

## 5. 最新一次默认构建结果

2026-12-03 从源码根目录直接运行 `./build_venus_bsp618.sh`，无额外参数，完整构建成功：

| 检查 | 结果 |
|---|---|
| 源码版本 | `6.18.65` |
| 输出 kernel release | `6.18.21-android17-5-g805aa6adea19-abogki576585092-4k` |
| `.config` SHA-256 | `b0ec39bc111dea031b66c20ae2981956d57357ba374e10f5641c5159722150ba` |
| `Image.gz` 大小 | 31,036,962 bytes |
| `Image.gz` SHA-256 | `ee406bc3b4151ae916ffee4a60056dc0dfe64bc24e6e2f1bc3f0f6735dcdbcb5` |
| 官方 SukiSU ABI 验证 | PASS |
| Venus kernel identity 验证 | PASS |

实际编译器是 Clang 21.0.0 / LLD 21.0.0。`/proc/version` 中显示的 Clang 22.0.1 是 identity profile 为匹配 ROM 而设置的显示字符串，不代表本次实际使用 Clang 22 编译。构建报告会分别记录真实工具链与显示身份。

新镜像尚未刷入手机。编译成功和 ABI/身份验证通过不等同于真机启动验收；刷机前仍需单独备份并进行启动测试。

## 6. 主要源码入口

| 子系统 | 主要路径 | 内容 |
|---|---|---|
| GPU / KGSL | `drivers/gpu/msm/` | PowerInsight GPU ioctl、Adreno Work Period、KGSL 统计 |
| Modem / QRTR | `drivers/rpmsg/`、`net/qrtr/` | GLINK 唤醒事件和 Modem Wake 统计 |
| MiNet | `net/minet/`、`tools/venus/minet/` | 小米网络统计接口及 ROM 服务配套 |
| Metis | `kernel/sched/walt/metis.c` | WALT MVP 队列上的持久 VIP TID 控制；不是完整 Metis/TurboSched 全量移植 |
| 内存 | `mm/` | Dynamic Readahead UID 控制及既有内存管理扩展 |
| 电池 | `drivers/power/supply/qti_battery_charger_venus.c` | Venus 电池属性和时间单位兼容 |
| UFS | `drivers/ufs/core/` | UFS sysfs、维护与 BKOPS 兼容 |
| ROM 配套 | `tools/venus/` | HAL、init、SELinux 和 ROM 集成辅助文件 |
| 测试 | `tools/testing/selftests/venus/` | Venus 专项主机/设备回归用例 |

其他既有内核实现仍保留在源码树中，包括 WALT/XR QoS、MEMLAT/PMU、KGSL/SMMU、相机 DMA/映射、NFC/eSE、音频/ADSP、温控、电池和存储兼容修复。

## 7. 维护规则与边界

1. 唯一修改源码：本目录；不要在 `round2/kernel-out` 或 `*-out` 目录里修改源文件。
2. 普通构建只用 `./build_venus_bsp618.sh`；默认产物统一落到 `-rom-compat-out`。
3. 每次重要源码修改后重新构建，并检查 `.config`、SukiSU ABI 报告、kernel identity 报告和 `Image.gz` 哈希。
4. 构建过程不刷写 `boot`、`vendor_boot`、`dtbo`、`vbmeta`，也不修改手机分区。
5. 当前 Venus WLAN 硬件为 QCA6490（PCI ID `17cb:1103`）；现有 18P Wonder 物理后端不匹配该硬件，不应将 Wonder 功能标记为已支持。
6. 本源码中的 Metis 实现目前聚焦 `CONFIG_XIAOMI_METIS_PERSIST_VIP` 接口，不等于完整 `/dev/metis` 和全部 TurboSched 策略。
