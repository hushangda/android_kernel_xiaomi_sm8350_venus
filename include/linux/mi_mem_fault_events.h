/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_MI_MEM_FAULT_EVENTS_H
#define _LINUX_MI_MEM_FAULT_EVENTS_H
#include <linux/types.h>
#include <linux/errno.h>

/* The stock allocation fault notification code. */
#define MI_MEM_ALLOC_FAULT_CODE 902006701

/* A measured allocation latency, not a synthetic telemetry event. */
struct mi_mem_fault_sample {
	u64 elapsed_ns;
	u64 pages;
	u32 kind;
	u32 scene;
	u32 tgid;
};

#ifdef CONFIG_XIAOMI_MEM_FAULT_EVENTS
int mi_mem_fault_submit(const struct mi_mem_fault_sample *sample);
#else
static inline int mi_mem_fault_submit(const struct mi_mem_fault_sample *sample)
{
	return -EOPNOTSUPP;
}
#endif
#endif
