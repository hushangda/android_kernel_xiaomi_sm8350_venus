# Venus 6.18.65：官方 SukiSU Nova LKM

默认构建模式使用 SukiSU Nova v3.0.0 官方签名管理器 APK 内嵌的
android17-6.18 模块，运行版本为 35000，与 APK versionCode 35000 对齐。
SukiSU Ultra 已由同一项目更名为 Nova。

- 发布页：https://github.com/SukiSU-Nova/SukiSU-Nova/releases/tag/v3.0.0
- APK：SukiSU_Nova_v3.0.0_35000-arm64-v8a-release.apk
- APK SHA-256：1202adb835a64d8b3df703da7884a2966f8728c131cffb29fb5f48d31d81ac85
- 默认 KO：prebuilts/sukisu/v3.0.0/apk-arm64-v8a/kernelsu.ko
- 默认 KO SHA-256：e92f5a00724cece49b859687c0148c328d630734b0522f8be2174bb0453c4f3e
- 默认 KO 完整版本：v3.0.0-a900f6d8@release。
- 官方模块的编译基准：6.18.32-4k-g47cc22554442-dirty。
- 运行目标：本源码树的 Venus Linux 6.18.65。

同一 Release 单独下载的 lkm-aarch64-android17-6.18_kernelsu.ko 也保留，
其版本为 30000、完整版本为 v3.0.0-c60f21b9@release，SHA-256 为
823a82a7a40c46ef3ff19fa3ec58356af794a149399cece09c93ab0ae97d48a2。
两份官方产物来自不同构建，不能把 APK 模块的 a900f6d8 版本字符串写成
Release 标签提交 c60f21b9。每份 KO 均保持其原始字节和真实版本。

原始文件放在 prebuilts/sukisu/v3.0.0/，发布信息在同目录 release.json。
APK 内嵌产物的独立来源记录为 apk-arm64-v8a/provenance.json；其中包含
直接从已验签 APK 原生 daemon 的 raw-DEFLATE 资源解压并逐字节核对的证据。
构建和打包流程均核验其原始字节。以后更换发布版本，需要重新生成并验证
对应 ABI profile，不能仅凭文件名中的 6.18 判断兼容。

## 构建

在已验证的设备配置基础上运行：

~~~bash
OUT_DIR=/home/abc/sm8350-ack-port/venus-6.18.65/out-official-sukisu-validated \
TOOLCHAIN_BIN=/home/abc/Android/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin \
PAHOLE=/home/abc/sm8350-ack-port/venus-6.18.65/toolchains/pahole-v1.30/bin/pahole \
SUKISU_OFFICIAL_VARIANT=manager JOBS=24 ./build_venus_bsp618.sh
~~~

BTF 生成需要 pahole v1.27 或更新版本。v1.25 的 per-CPU 变量表固定上限为
4096，无法处理本配置；v1.27 上游已改为动态分配。本次使用独立目录中构建的
上游 v1.30，不替换系统 pahole。可通过 PAHOLE 指定其他满足要求的工具。
构建脚本在 official 模式预检版本，避免到最终链接才发现此依赖不满足。

SUKISU_LKM_MODE 默认是 official，SUKISU_OFFICIAL_VARIANT 默认是 manager。
manager 使用 scripts/venus_sukisu_official_apk_abi.json 和 APK 内嵌 KO；
显式设置 SUKISU_OFFICIAL_VARIANT=release 可选择原来的独立 Release KO
及 scripts/venus_sukisu_official_abi.json。SUKISU_OFFICIAL_KO 可以覆盖文件路径，
但仍须匹配所选固定 profile 的 SHA-256。脚本会：

1. 校验内置原版 KO 与固定 ABI profile 的 SHA-256 绑定。
2. 保留已有 .config，合入 venus_sukisu_official.config，再运行 olddefconfig。
3. 验证配置片段的每一项都实际生效。
4. 编译 Image.gz 和普通模块，保留正常的严格 MODPOST。
5. 使用本树的 libbpf 执行真实 split-BTF relocation，并验证符号和 ABI。
6. 验证通过后把原版模块复制为输出目录中的 kernelsu.ko。

CONFIG_KSU=m 保存在配置与生成头文件中。official 模式编译时通过
Kbuild 的 CONFIG_KSU=n 跳过本地 KernelSU 源码目录，使用预编译的官方 KO。
官方模块通过早期 ksuinit 加载，因此不加入普通 modules.order 安装列表。

主要输出：

- arch/arm64/boot/Image.gz
- vmlinux
- kernelsu.ko
- sukisu-official-verification.json
- verify-venus-sukisu-btf

REUSE_CONFIG=0 会显式从板级 defconfig 重新生成配置。当前设备的已验证
配置还包含固件和早期 BSP 修复设置；日常增量构建应保留该配置。
两个 Venus defconfig 已同步官方 ABI 所需的显式配置。

SUKISU_LKM_MODE=local 可选择本地源码编译的 LKM。该模式的私有符号
MODPOST 放宽只作用于 SukiSU 独立模块构建，并继续使用原有严格符号验证器。

## ABI 适配内容

官方模块需要的符号由真实内核功能提供：

- MODULE_UNLOAD：module_put、try_module_get。
- FORTIFY_SOURCE：__fortify_panic。
- MEM_ALLOC_PROFILING：mem_alloc_profiling_key；默认运行开关关闭。
- SLAB_BUCKETS：匹配官方 __kvmalloc_node_noprof 的真实参数列表，防止直接调用时参数寄存器错位。
- KASAN_HW_TAGS：kasan_flag_enabled；运行时受 CPU MTE 能力和内核参数控制。
- CFI、CFI_ICALL_NORMALIZE_INTEGERS 和 SHADOW_CALL_STACK：匹配回调类型与线程结构。
- BTF、KVM、KUnit 模块支持、build ID 和动态调试：匹配模块布局。
- 相关 ARM64、调度和内存配置：匹配线程、任务和文件系统结构。

保留 WALT 调度功能。其每任务数据迁至 GKI 动态 vendor 分配区：
默认分配至少 sizeof(struct walt_task_struct)，启动参数无法将其缩小。
init_task 使用其专用 vendor_data_pad；普通任务使用 task_struct 后的真实分配区。
fork 初始化会清零这部分数据。

官方 KO 的内联 ARM64 指令使用 SP_EL0 保存当前 task_struct。本树原有的
TPIDRRO_EL0/current 与 SP_EL0/overflow-stack 方案会让官方 KO 从错误基址读取
current->pid：真机曾在 PID 1 被误判为 late load 后，于 ksu_dup_sepolicy 中访问
尚未加载的 SELinux policy，产生 NULL+0x68 异常。

适配统一恢复官方 SP_EL0/current 契约，覆盖 C/汇编 helper、编译器 per-task
stack protector、主从 CPU 启动、上下文切换、EL0 入口、显式溢出栈、SDEI、
32 位 TLS、CPU resume PAC、per-CPU setter 和 BPF JIT。保留现有 SCS/PAC、
SSBD、KVM 寄存器成对保存恢复、板级和 LSE 修复。所有受影响 C 对象与普通
模块必须重新编译；替换单个入口对象不能更新已经内联到其他对象中的指令。

CONFIG_SCHED_PROXY_EXEC=y 保留官方 ABI 布局，但默认命令行通过内核原生
sched_proxy_exec=0 关闭该运行路径。当前 WALT 对 picked/prev/on_cpu 的断言
与 proxy donor 语义不兼容。该参数已加入两个 defconfig 和官方配置片段，
并保留 CMDLINE_EXTEND，使实际构建和临时启动包采用同一设置。

ROM 使用的 MEMCG_V1 保留，其额外任务字段放入正式 KABI 保留槽。
ui_frame_info 和 kstack_offset 同样通过 KABI_USE 存放。
sched_entity 恢复官方 vlag/vprot 联合体，同时配套调整两个重权重函数，
用局部变量保存临时 vlag，保留独立计算值和现有调度修复。

固定 vendor 槽和文件表布局按官方参考对齐，保留当前 PTSHARE 字段。
内核的模块大小、BTF 和 CFI 检查继续生效。

CONFIG_MODVERSIONS=n 时，模块核心在启用 DEBUG_INFO_BTF_MODULES 的条件下，
使用标准 BTF_TYPE_EMIT 保留头文件中真实的 struct modversion_info。
该类型用于官方 split BTF 的重定位；不修改结构声明或模块加载检查。

## 静态验证范围

默认 scripts/venus_sukisu_official_apk_abi.json 与独立 Release 使用的
scripts/venus_sukisu_official_abi.json 分别绑定各自 KO 的 SHA-256。
二者的 .BTF、.BTF.base 和已复核的函数入口 KCFI 前缀一致，参考布局和函数
签名约束来源于同一个精确 DDK 镜像：

ghcr.io/ylarod/ddk-min:android17-6.18-20260828

源码提交为 47cc22554442。参考层的来源与 SHA-256 保存在 profile 中。
正式约束包含 183 个结构/联合体和 1891 个必要成员，包含位域偏移和成员大小。
允许正式 KABI_USE 别名复用保留槽，不把保留槽的名字当作必须保留的业务字段。

验证器还检查：

- 原始 KO 的 259 个未定义符号可从目标 vmlinux 唯一解析。
- CONFIG_KSU 与生成配置一致，vmlinux 和 modules.builtin 没有内建 KSU。
- 官方合法的空符号版本表；vermagic 差异被明确记录。
- 原始 split BTF 可由本内核 libbpf 向目标 vmlinux BTF 重定位。
- struct module 的真实大小与 init/exit relocation 偏移。
- 221 个导入函数的实际 KCFI 入口指纹，与官方精确 vmlinux 的定义签名一致；
  通过 ARM64 映射符号证明前缀位置，缺失、歧义或不同都拒绝。
  官方参考没有可证明前缀的 13 个汇编函数单独列为未覆盖，旧式声明 ABS ID
  不被错误地当作函数定义 hash。
- 真实 ELF 指令中的 ARM64 current 寄存器契约：官方 init_module 和目标
  __arm64_sys_getpid 使用 MRS SP_EL0，目标 cpu_switch_to 使用 MSR SP_EL0,x1。
  按可执行范围和 ARM64 映射符号检查，拒绝对应函数中的 TPIDRRO_EL0/current。
  本门禁已通过真实官方 DDK，且能拒绝发生过上述真机异常的旧目标内核。
  异常入口、TLS 和 overflow 的配套关系还由源码复核和真机启动覆盖。
- 严格 CONFIG_CFI、整数类型规范化、SCS、per-task guard 均实际开启，
  CONFIG_CFI_PERMISSIVE 和 CONFIG_MODULE_ALLOW_BTF_MISMATCH 均关闭。
- static_calls_table、lsm_active_cnt、kallsyms_lookup_size_offset 唯一且非零，
  确保官方 LSM 路径使用运行时表大小。

官方 ksuinit 会按其正常流程解析私有符号；需要时在内存中调整 vermagic
后重试加载。磁盘和 ramdisk 中的官方 KO 文件保持原始发布字节。

静态验证不能替代真机验证。CFI 实际入口类型、早期加载时序和运行日志仍需检查。

## 官方启动包

默认 manager 变体使用上述官方签名 APK 内的原生 daemon：

- APK 内路径：lib/arm64-v8a/liblaapkjdiji.so。
- daemon SHA-256：726f2b42d4c092c3e0222ca9c484e91c0ba71f03690f2ffe5a2041d8f230e187
- ksuinit 路径：prebuilts/sukisu/v3.0.0/apk-arm64-v8a/ksuinit。
- ksuinit SHA-256：e4233a7191565bf2c109107771317aaead8503f7d2eeb2a34badcebef8c0274d

APK 内嵌 KO/loader 与单独发布文件是两套不同的官方原始产物。
默认流程使用同一 APK daemon 自带的 KO 和 loader，保持配套来源；
不改 KO 版本立即数，也不修改管理器的更新判断或显示字段。

先把新 Image.gz 原字节写入已验证、未打补丁的 boot-v3 基底：

~~~bash
python3 scripts/replace_venus_boot_kernel.py \
  --base /path/to/verified-unpatched-boot.img \
  --kernel /path/to/out/arch/arm64/boot/Image.gz \
  --output /path/to/boot-with-new-kernel.img
~~~

然后在能运行官方 ARM64 Android daemon 的环境中，用从已验签 APK 原字节
提取的可执行文件打包：

~~~bash
/path/to/official-apk/lib/arm64-v8a/liblaapkjdiji.so boot-patch \
  --boot /path/to/boot-with-new-kernel.img \
  --kmi android17-6.18 \
  --out /path/to/output \
  --out-name boot-venus-official.img
~~~

这个流程从该官方 daemon 内嵌资源取 KO 和 loader，由官方安装逻辑写入
bundled=1。预先替换内核可保持 Image.gz 原始字节，避开 --kernel 参数路径的
再次压缩处理。显式 --boot 和 --out 的打包命令不含 --flash/-f。

也可以先由同一 APK daemon 给原基底生成 ramdisk，再用同一替换工具写入新内核。
替换工具仅改内核块与 kernel_size，不重压 ramdisk，也不操作手机。

最终执行独立验证：

~~~bash
python3 scripts/verify_venus_official_sukisu_boot.py \
  --base /path/to/verified-unpatched-boot.img \
  --kernel /path/to/out/arch/arm64/boot/Image.gz \
  --module prebuilts/sukisu/v3.0.0/apk-arm64-v8a/kernelsu.ko \
  --init prebuilts/sukisu/v3.0.0/apk-arm64-v8a/ksuinit \
  --image /path/to/boot-venus-official.img
~~~

该检查逐字节核对内核、KO 和 loader，核对实际 bundled=1，并比较原有
ramdisk 内容、权限、属主和设备号。官方 CPIO 序列化会标准化 inode、时间等
元数据并省略根目录 "." 条目；这些变化会单独记录。

若选择 release 变体，打包必须使用单独发布的 ksud-aarch64-linux-android
（SHA-256：61e81ce1d1508e2edbf9bcd2ec7bb5535bd4856f009509194f808631ae2e908f），
验证参数相应选择独立 KO 和 ksuinit-aarch64
（loader SHA-256：8ccf81d30ba553aae9c66e617e0440fbad3d1ad48c5f046c636566a448ea1763）。
旧的已验证独立 Release 启动包保留用于回退。

## 管理器与用户空间

官方管理器包名为 com.sukisu.nova，v3.0.0 / versionCode 35000。
默认 manager KO 的 GET_INFO 和旧版 GET_INFO 实际机器指令均返回 35000，
完整版本字符串为 v3.0.0-a900f6d8@release；独立 release KO 返回 30000，
完整版本字符串为 v3.0.0-c60f21b9@release。UAPI 均为 6。

管理器源码 HomeUiState.showLkmUpdate 在 manager、LKM、bundled 和 UAPI
兼容等条件满足后，比较内核版本代码是否“不等于”APK versionCode。
因此独立 KO 的 30000 != APK 的 35000 会显示“内嵌 LKM 有可用更新”，
这一提示本身没有联网核验一个适配当前内核的新模块。改用官方 APK 自带的
35000 原版 KO，使真实版本与管理器一致。“自定义”是另一条件：LKM 且
bundled=false；不能用它解释上述更新提示。

点击更新横幅只进入安装页；之后执行“直接安装”会调用 boot-patch -f，
修改实际启动分区。临时 fastboot boot 测试应使用明确候选镜像和临时启动，
不可把管理器直接安装当成仅替换当前 RAM 中的模块。

正常 bundled 早期加载必须设置 LKM/bundled 位、清除 late_load 位；preinit 位
通常也会设置，管理器身份位取决于调用者，不能将 flags 整数固定为 0x11。

APK 的签名证书 SHA-256：

947ae944f3de4ed4c21a7e4f7953ecf351bfa2b36239da37a34111ad29993eef

管理器首次成功启动会通过自身 install 更新用户空间 daemon。
本次已核验 /data/adb/ksud 与签名 APK 的 liblaapkjdiji.so 原字节一致，SHA-256 为
726f2b42d4c092c3e0222ca9c484e91c0ba71f03690f2ffe5a2041d8f230e187。
该正常安装不替换已加载 KO，不调用 boot-patch/flash，不改 allowlist。
安装过程保持 /data/adb/ksu/.allowlist 和已有模块数据，迁移无需 uninstall。

APK 的原生 daemon 文件经过重命名，不能假定一定叫 libksud.so。
应从实际 APK 内容、安装路径、ELF 类型和 --version 输出确认可执行文件。

## 真机验收

以临时 fastboot boot 启动，保留旧的已验证启动包用于恢复。验收项目包括：

- 精确内核 build 与 Android sys.boot_completed=1。
- SELinux Enforcing。
- ksud debug info：默认 manager 的 version 35000；选择 release 时为 30000；
  两者均须 uapi_version 6、lkm true、bundled true、late_load false、runtime_mode lkm。
- /proc/modules 中实际存在 kernelsu，早期 ksuinit 加载日志完整。
- 稳定观察期间 boot_id 不变，无 panic、CFI failure 等致命内核日志。
- boot、vendor_boot、dtbo、vbmeta 分区哈希与基线一致。
- 新 Nova 管理器实际显示工作中、LKM、无自定义和越狱模式；
  默认 manager 变体还须显示模块 35000-6 且没有内嵌 LKM 更新提示。

观察器按 manifest 的 module_sha256 与 expected_runtime_version 做固定映射
校验：独立官方 823a... 对应 30000，APK 官方 e92f... 对应 35000；
未知 SHA 或不匹配的版本组合在任何设备操作前直接拒绝。
仅编译或打包成功不代表已完成真机验收；实际结果由各次验证记录确认。

## 真机结果：#173 / 独立 release 30000

此版本已通过正常 Android 启动与管理器页面验收，启动包保留在：

~~~text
/home/abc/sm8350-ack-port/venus-6.18.65/device-test/official-sukisu-lkm-20261129-223945/official-final-173/boot-venus-official-sukisu-173.img
~~~

- 启动包 SHA-256：51c7b556f3220cbeecb8622a3dc2f7f7e479f3807f3785c4ab92ce0499e4668c
- 内核 Image.gz SHA-256：75dfd6c69c59a4c7062bbd144dc4268e0144b33ba1209b713f9216918fde9b65
- Android boot_completed=1，约53秒完成启动；完成后稳定观察120秒。
- 实际官方模块 kernelsu 为 Live；version=30000、UAPI=6、flags=0x31，
  lkm=true、bundled=true、late_load=false、pr_build=false。
- SELinux Enforcing；观察中 boot_id 保持不变，无匹配的 panic/Oops/CFI 等致命日志。
- boot_a、vendor_boot_a、dtbo_a、vbmeta_a 四分区哈希与任务前一致。
- 官方 APK 原始字节安装核验通过；现有 allowlist 哈希保持不变。
- 用户解锁后的管理器首页已实际截图核对：工作中、LKM，无自定义和越狱模式。
  模块显示 30000-6，管理器显示 v3.0.0 (35000-6)，存在内嵌 LKM 更新提示。

验证详情：

~~~text
/home/abc/sm8350-ack-port/venus-6.18.65/device-test/official-sukisu-lkm-20261129-223945/official-final-173/verification-summary.json
/home/abc/sm8350-ack-port/venus-6.18.65/device-test/official-sukisu-lkm-20261129-223945/official-final-173/boot-observe-official-20261129T185117-1214591/validation.json
/home/abc/sm8350-ack-port/venus-6.18.65/device-test/official-sukisu-lkm-20261129-223945/official-final-173/manager-ui/acceptance.json
~~~

## 真机结果：#173 / 默认 manager 35000

同一 #173 Image.gz 保持原始字节，使用官方 APK 内嵌的 35000 KO 和配套
loader 重新打包，完整静态门禁及 13 项启动包检查已通过。候选镜像：

~~~text
/home/abc/sm8350-ack-port/venus-6.18.65/device-test/official-sukisu-lkm-20261129-223945/official-manager35000-173/boot-venus-official-manager35000-173.img
~~~

- 启动包 SHA-256：c41f1ad8fbc0769b62c6a020afc0a14139731fd4e0028460fe574bd8bf673792
- 已正常启动 Android，官方模块 version=35000、UAPI=6、flags=0x31，
  lkm=true、bundled=true、late_load=false，SELinux Enforcing。
- 本次 boot_id：bfdee477-44b4-4c29-839e-569ceb3664cc。
- 解锁后已实际查看首页截图：工作中、LKM，模块 35000-6 与管理器
  v3.0.0 (35000-6) 对应；无内嵌 LKM 更新提示、无自定义和越狱模式。
- 首页内核完整版本为 v3.0.0-a900f6d8@release。
- 用户空间 daemon SHA 与官方 APK 一致；allowlist SHA 与原基线一致。
- 稳定性验收状态：pending，等待本次观察器完成启动后连续120秒观察及最终分区检查。

首页截图：

~~~text
/home/abc/sm8350-ack-port/venus-6.18.65/device-test/official-sukisu-lkm-20261129-223945/official-manager35000-173/manager-ui/home-35000.png
~~~

两次验证均使用临时 fastboot boot，未永久刷写。普通重启会回到原已刷入的
5.4.274 内核；当前临时启动状态以本次观察器的最终结果为准。


## 18P boot 构建信息同步（2026-11-30）

默认构建读取 `scripts/venus_18p_build_identity.json`，信息直接提取自
`/home/abc/WORK/18P/boot.img`（原文件 SHA-256 已记录在 profile）。
发布字符串为 `6.18.21-android17-5-g805aa6adea19-abogki576585092-4k`，
构建者 `kleaf@build-host`，`#1 SMP PREEMPT Wed Sep 23 09:23:45 UTC 2026`。
完整 Clang/LLD 显示文本也与原 boot 的 Linux banner 一致。

这是明确的构建显示信息配置：真实 Makefile/LINUX_VERSION_CODE 仍为
6.18.65，实际 NDK r29 Clang/LLD 21.0.0、CONFIG_CC_VERSION_TEXT、ELF 工具链
记录及 Venus 硬件配置保持真实。参考 boot 的 AVB `hongkong`、Android 17、
2026-09-01 安全补丁只记录为来源证据，不改变实际 ROM 属性、设备树或 boot-v3
启动结构，也不复制参考 boot 的签名/回滚索引。

构建脚本通过 KERNELRELEASE 命令参数及 KBUILD_BUILD_* 变量持续应用 profile，
并重新构建普通模块。内核标准模块检查和原版官方 SukiSU KO 保持不变。
每次成功构建会逐字比对 Image.gz 内的完整 banner 和生成头，保存
`venus-build-identity-verification.json`，同时记录真实工具链与源码版本。
`VENUS_BUILD_IDENTITY=none ./build_venus_bsp618.sh` 可显式恢复原生构建信息；
直接调用 make 时不自动载入 profile，应使用上述入口或显式传入相同参数。
