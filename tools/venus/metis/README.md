# SurfaceFlinger 持久 VIP

适用于 Venus 的内置 WALT 和 `CONFIG_XIAOMI_METIS_PERSIST_VIP=y`。将原 ROM 的 `system/etc/init/surfaceflinger.rc` 作为输入，在离线目录生成同一路径的配置。

```sh
python3 tools/venus/metis/prepare_surfaceflinger_rc.py path/to/surfaceflinger.rc path/to/staging-root
```

原文件 SHA-256 为 `85a5df7858ec15ce135a30e15909313af44de32de040771cb23c7f80fdf27905`，生成文件为 `30bed7487de79fa88e5ca5dce84f43ecf5b9e8c3cd62b0dc9da096240271f267`。制作 ROM 时沿用原文件路径、属主、权限与 SELinux 标签。

当前 ROM 先向 `/proc/mi_mem_engine/sf_pid` 写入 PID。该节点在已检查的 Venus 真机上缺失。Android init 按顺序写入列表，并在一次写入失败时返回。配套配置将 Metis 节点移到第一位，以便内核先登记 SurfaceFlinger 主线程。两个节点均可写时都会收到 PID。内存节点仍缺失时，init 会报告第二次写入失败，第一次登记已经完成。如果换回缺少 Metis 节点的内核，应恢复原配置，使内存节点仍可独立接收 PID。[Android init 的 writepid 实现](https://android.googlesource.com/platform/system/core/+/refs/heads/main/init/service_utils.cpp)

内核为每个登记线程持有任务对象引用并在该线程退出时释放，最多八个。它使用 Venus 的 WALT MVP 公平调度队列，沿用预算和 cgroup 限制。清除操作会保留其他 WALT 来源贡献的优先级。此处实现 `common_persist_vip_task` 和 `clear_persist_vip_task` 两个参数。完整 TurboSched 的设备 ioctl、版本识别和其余调度策略仍待适配。[Metis 持久任务参数参考](https://github.com/Content-Creation-Club/android_kernel_device_modules_xiaomi_dash/blob/main/drivers/misc/xiaomi/metis/metis-final-control-persist.c)

这版 Venus 运行策略将 `/module/metis/parameters` 标成 `sysfs_migt`，允许 `init` 写入并对自身执行 `setsched`。init 在降低服务进程身份前写入自身 TID。配套内核对跨任务登记额外要求 `CAP_SYS_NICE`。[Android init 子进程启动顺序](https://android.googlesource.com/platform/system/core/+/refs/heads/main/init/service.cpp)

在同时使用配套内核和 ROM 配置的启动中，读取以下两项，核对 SurfaceFlinger 主线程是否实际登记。调度效果还需要启动后观察 WALT MVP 的运行记录。

```sh
adb shell 'pidof surfaceflinger; cat /sys/module/metis/parameters/common_persist_vip_task'
```
