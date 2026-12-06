/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022-2023, Qualcomm Innovation Center, Inc. All rights reserved.
 */

#ifndef _LINUX_SCHED_WALT_H
#define _LINUX_SCHED_WALT_H

#include <linux/types.h>
#include <linux/spinlock_types.h>
#include <linux/cpumask.h>
#include <linux/sched/task.h>

struct task_struct;

enum pause_client {
	PAUSE_CORE_CTL	= 0x01,
	PAUSE_THERMAL	= 0x02,
	PAUSE_HYP	= 0x04,
	PAUSE_SBT	= 0x08,
};

#define NO_BOOST 0
#define FULL_THROTTLE_BOOST 1
#define CONSERVATIVE_BOOST 2
#define RESTRAINED_BOOST 3
#define STORAGE_BOOST 4
#define FULL_THROTTLE_BOOST_DISABLE -1
#define CONSERVATIVE_BOOST_DISABLE -2
#define RESTRAINED_BOOST_DISABLE -3
#define STORAGE_BOOST_DISABLE -4
#define MAX_NUM_BOOST_TYPE (STORAGE_BOOST+1)

#if IS_ENABLED(CONFIG_SCHED_WALT)

struct rq;
void walt_cfs_refresh_mvp_locked(struct rq *rq, struct task_struct *p);
void sched_update_cpu_freq_min_max(const cpumask_t *cpus, u32 fmin, u32 fmax);

#define MAX_CPUS_PER_CLUSTER 6
#define MAX_CLUSTERS 4

struct core_ctl_notif_data {
	unsigned int nr_big;
	unsigned int coloc_load_pct;
	unsigned int ta_util_pct[MAX_CLUSTERS];
	unsigned int cur_cap_pct[MAX_CLUSTERS];
};

enum task_boost_type {
	TASK_BOOST_NONE = 0,
	TASK_BOOST_ON_MID,
	TASK_BOOST_ON_MAX,
	TASK_BOOST_STRICT_MAX,
	TASK_BOOST_END,
};

#include <linux/sched/walt_types.h>

struct walt_related_thread_group {
	int			id;
	raw_spinlock_t		lock;
	struct list_head	tasks;
	struct list_head	list;
	bool			skip_min;
	struct rcu_head		rcu;
	u64			last_update;
	u64			downmigrate_ts;
	u64			start_ktime_ts;
};

/*
 * enumeration to set the flags variable
 * each index below represents an offset into
 * wts->flags
 */
enum walt_flags {
	WALT_INIT,
	WALT_METIS_PERSIST_VIP,
	MAX_WALT_FLAGS
};

static_assert(sizeof(struct walt_task_struct) <=
	      CONFIG_GKI_TASK_STRUCT_VENDOR_SIZE_MAX);

static inline struct walt_task_struct *task_walt(struct task_struct *p)
{
	return android_task_vendor_data(p);
}

static inline struct task_struct *wts_to_ts(const struct walt_task_struct *wts)
{
	/* init_task uses its separately allocated, zero-initialized vendor area. */
	if (wts == (const void *)vendor_data_pad)
		return &init_task;
	return (struct task_struct *)wts - 1;
}

static inline bool sched_get_wake_up_idle(struct task_struct *p)
{
	struct walt_task_struct *wts = task_walt(p);

	return wts->wake_up_idle;
}

static inline int sched_set_wake_up_idle(struct task_struct *p, bool wake_up_idle)
{
	struct walt_task_struct *wts = task_walt(p);

	wts->wake_up_idle = wake_up_idle;
	return 0;
}

static inline void set_wake_up_idle(bool wake_up_idle)
{
	struct walt_task_struct *wts = task_walt(current);

	wts->wake_up_idle = wake_up_idle;
}

extern int sched_lpm_disallowed_time(int cpu, u64 *timeout);
extern int set_task_boost(int boost, u64 period);

struct notifier_block;
extern void core_ctl_notifier_register(struct notifier_block *n);
extern void core_ctl_notifier_unregister(struct notifier_block *n);
extern int core_ctl_set_boost(bool boost);
extern int walt_set_cpus_taken(struct cpumask *set);
extern int walt_unset_cpus_taken(struct cpumask *unset);
extern cpumask_t walt_get_cpus_taken(void);
extern int walt_get_cpus_in_state1(struct cpumask *cpus);

extern int walt_pause_cpus(struct cpumask *cpus, enum pause_client client);
extern int walt_resume_cpus(struct cpumask *cpus, enum pause_client client);
extern void walt_get_halt_mask(struct cpumask *mask);
#ifdef CONFIG_HOTPLUG_CPU
extern bool walt_cpu_is_halted(int cpu);
#else
static inline bool walt_cpu_is_halted(int cpu) { return false; }
#endif
extern void walt_binder_set_low_latency(struct task_struct *task);
extern void walt_binder_clear_low_latency(struct task_struct *task);
extern bool walt_binder_is_low_latency(struct task_struct *task);
extern int walt_partial_pause_cpus(struct cpumask *cpus, enum pause_client client);
extern int walt_partial_resume_cpus(struct cpumask *cpus, enum pause_client client);
extern int sched_set_boost(int type);
#else
static inline int sched_lpm_disallowed_time(int cpu, u64 *timeout)
{
	return INT_MAX;
}
static inline int set_task_boost(int boost, u64 period)
{
	return 0;
}

static inline bool sched_get_wake_up_idle(struct task_struct *p)
{
	return false;
}

static inline int sched_set_wake_up_idle(struct task_struct *p, bool wake_up_idle)
{
	return 0;
}

static inline void set_wake_up_idle(bool wake_up_idle)
{
}

static inline int core_ctl_set_boost(bool boost)
{
	return 0;
}

static inline void core_ctl_notifier_register(struct notifier_block *n)
{
}

static inline void core_ctl_notifier_unregister(struct notifier_block *n)
{
}

static inline int walt_pause_cpus(struct cpumask *cpus, enum pause_client client)
{
	return 0;
}
static inline int walt_resume_cpus(struct cpumask *cpus, enum pause_client client)
{
	return 0;
}
static inline void walt_get_halt_mask(struct cpumask *mask)
{
	cpumask_clear(mask);
}
static inline bool walt_cpu_is_halted(int cpu) { return false; }
static inline void walt_binder_set_low_latency(struct task_struct *task) { }
static inline void walt_binder_clear_low_latency(struct task_struct *task) { }
static inline bool walt_binder_is_low_latency(struct task_struct *task) { return false; }

inline int walt_partial_pause_cpus(struct cpumask *cpus, enum pause_client client)
{
	return 0;
}
inline int walt_partial_resume_cpus(struct cpumask *cpus, enum pause_client client)
{
	return 0;
}

static inline void walt_set_cpus_taken(struct cpumask *set)
{
}

static inline void walt_unset_cpus_taken(struct cpumask *unset)
{
}

static inline cpumask_t walt_get_cpus_taken(void)
{
	cpumask_t t = { CPU_BITS_NONE };
	return t;
}

static inline int sched_set_boost(int type)
{
	return -EINVAL;
}
#endif

#endif /* _LINUX_SCHED_WALT_H */
