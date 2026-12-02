# Venus 的小米电源 HAL

在主机上从 18P 的 vendor 分区提取 GPU 采集所需的原厂 ARM64 服务和共享库。脚本核验固定输入的 SHA-256，将文件放进新的 ROM 暂存目录。

```sh
bash tools/venus/mipowerhal/stage.sh /path/to/extracted/18P/vendor /path/to/new-output
```

PowerInsight 应用通过 `vendor.xiaomi.aidl.mipowerhal.IMiPowerHalAIDLService/default` 的 `getGpuStats()` 读取数据。供体 V2 实现先向 `/dev/powerinsight` 发送 `0x40040001`，再发送 `0x81e40002` 读取至多 20 行，每行包含频率、忙时和空闲时间。内核端见 [GPU ioctl 实现](../../../drivers/gpu/msm/kgsl_powerinsight.c)。

供体服务使用的 libc++ 比 Venus 的 VNDK 30 更新。init 切换到 HAL 的 SELinux 域后，动态链接器进入安全执行模式并忽略 `LD_LIBRARY_PATH`。提取脚本把供体运行库的 SONAME 改为 `libv++.so`，安装到 `/vendor/lib64/libv++.so`，并把两个移植 HAL 及其配套共享库的 `DT_NEEDED` 指向这个名字。脚本核验供体和产物的 SHA-256，并用 `llvm-readelf` 核对动态符号、版本和重定位。实机上两个服务均以 `AT_SECURE=1` 加载了私有运行库，普通系统及 VNDK 库仍按各自的依赖加载。

在 Venus 上，PowerInsight 已通过 Binder 成功获取 Adreno 660 的 GPU 统计。供体的 SoC 电源插件和通用 netlink 是另外的接口，GPU 统计使用 `/dev/powerinsight`。

构建 ROM 时合入此目录下的 vendor 文件、同版 VINTF 声明和 SELinux 文件标签、服务标签及策略。此机型的 ODM 保存预编译策略，须与 vendor 的 CIL 同步更新。验收时先检查对应 Binder 实例和节点，再通过 ROM 客户端跨两次查询观察各频点随负载变化的增量。GPU 断电期间 devfreq 在最后频点的驻留时间仍可能增加，不能把这个数当作 GPU 忙时。
