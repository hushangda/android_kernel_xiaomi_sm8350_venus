/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_XR_QOS_NATIVE_H
#define _LINUX_XR_QOS_NATIVE_H
#include <linux/types.h>
struct task_struct;
#ifdef CONFIG_XIAOMI_XR_QOS_NATIVE
int xr_qos_native_set(struct task_struct *p, u32 qos, bool unprivileged);
u32 xr_qos_native_get(struct task_struct *p);
#endif
#endif
