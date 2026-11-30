/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_SCHED_WALT_COMPAT_H
#define _LINUX_SCHED_WALT_COMPAT_H

#ifdef CONFIG_SCHED_WALT_LEGACY_SCHEDUTIL
/* Built-in linkage only: do not wait while holding a CPUFreq policy lock. */
int waltgov_wait_for_legacy_schedutil(void);
#endif

#endif /* _LINUX_SCHED_WALT_COMPAT_H */
