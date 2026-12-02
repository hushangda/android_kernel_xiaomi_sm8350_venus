/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_VENUS_CDSP_STATS_H
#define _UAPI_LINUX_VENUS_CDSP_STATS_H

#include <linux/types.h>

/* One blocking read returns a nonzero __u32 token. Reply once on that fd. */
#define VENUS_CDSP_STATS_VERSION 1
#define VENUS_CDSP_STATS_LEVELS 8

struct venus_cdsp_stats_reply {
	__u32 token;
	__s32 status;
	__u32 version;
	__u32 count;
	__u32 freq_khz[VENUS_CDSP_STATS_LEVELS];
	__aligned_u64 active_us[VENUS_CDSP_STATS_LEVELS];
};

#endif
