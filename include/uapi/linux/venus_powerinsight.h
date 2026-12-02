/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_VENUS_POWERINSIGHT_H
#define _UAPI_LINUX_VENUS_POWERINSIGHT_H

#include <linux/ioctl.h>
#include <linux/types.h>

/* Layout shared with Xiaomi PowerInsight on arm64 and compat tasks. */
struct powerinsight_gpu_freq_info {
	__s64 freq;		/* Hz */
	__s64 run_time;		/* microseconds */
	__s64 idle_time;	/* microseconds at this OPP with GPU powered */
} __attribute__((packed));

#define POWERINSIGHT_GPU_FREQ_MAX_SIZE	20

struct powerinsight_gpu_stats {
	__s32 num;
	struct powerinsight_gpu_freq_info array[POWERINSIGHT_GPU_FREQ_MAX_SIZE];
} __attribute__((packed));

/* Xiaomi ModemWakeupCollector reads a packed 36-byte QRTR wake record. */
struct powerinsight_modem_event {
	__u32 src_node;
	__u32 src_port;
	__u32 dst_node;
	__u32 dst_port;
	__u32 payload_low;
	__u32 payload_high;
	__s32 service_id;
	__u64 timestamp_ns;	/* CLOCK_BOOTTIME */
} __attribute__((packed));

#define POWERINSIGHT_MODEM_MAX_EVENTS	1000

struct powerinsight_modem_stats {
	__u32 capacity;
	__u32 count;
	__aligned_u64 events;	/* userspace buffer */
};

struct powerinsight_modem_stats32 {
	__u32 capacity;
	__u32 count;
	__u32 events;
};

#define IOC_MODEM_INFO_GET	_IOR(3, 1, struct powerinsight_modem_stats)
#define IOC_MODEM_INFO_GET32	_IOR(3, 1, struct powerinsight_modem_stats32)

#define IOC_GPU_ENABLE		_IOW(0, 1, int)
#define IOC_GPU_INFO_GET	_IOR(0, 2, struct powerinsight_gpu_stats)

#endif
