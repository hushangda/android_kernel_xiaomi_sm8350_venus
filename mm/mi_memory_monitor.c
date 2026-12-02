// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus ROM reclaim-monitor ABI, implemented using native 6.18 tracepoints.
 * Reclaim accounting only: this driver does not change reclaim or QoS policy.
 */
#include <linux/cgroup.h>
#include <linux/cpufreq.h>
#include <linux/hash.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/nodemask.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/xr_qos.h>
#include <trace/events/sched.h>
#include <trace/events/vmscan.h>

#define MI_MM_HASH_BITS 8
#define MI_MM_WAYS 4
#define MI_MM_SCENES 4
#define MI_MM_NAME 32
#define MI_MM_CPUS 32

enum mi_mm_class { MI_TOTAL, MI_QOS, MI_MAIN, MI_BG, MI_CLASSES };

struct mi_mm_count {
	u64 count, total_ns, max_ns, pages, bucket[5];
};

struct mi_mm_stats {
	struct mi_mm_count dr[MI_CLASSES];
	struct mi_mm_count kswapd;
	u64 cpu_ns[MI_MM_CPUS];
	u64 cpu_freq_sum[MI_MM_CPUS], cpu_freq_samples[MI_MM_CPUS];
	u32 cpu_last_khz[MI_MM_CPUS];
	u64 missed;
};

struct mi_mm_pending {
	struct task_struct *task;
	u64 identity, begin;
	unsigned int depth;
	bool main, qos;
};

struct mi_mm_kswapd {
	u64 begin;
	unsigned int cpu, khz;
	bool active;
};

struct mi_mm_scene {
	char name[MI_MM_NAME];
	struct mi_mm_stats stats;
};

static DEFINE_SPINLOCK(mi_mm_lock);
static struct mi_mm_pending pending[1 << MI_MM_HASH_BITS][MI_MM_WAYS];
static struct mi_mm_kswapd kswapd_pending[MAX_NUMNODES];
static struct mi_mm_stats live;
static struct mi_mm_scene history[MI_MM_SCENES];
static unsigned int history_count, history_next;
static bool master_enable = true;
static bool scene_active;
static char scene_name[MI_MM_NAME] = "default";

static unsigned int mi_mm_bucket(u64 ns, bool main)
{
	if (main) {
		if (ns < 10 * NSEC_PER_MSEC)
			return 0;
		if (ns < 30 * NSEC_PER_MSEC)
			return 1;
		if (ns <= 100 * NSEC_PER_MSEC)
			return 2;
	} else {
		if (ns < 100 * NSEC_PER_MSEC)
			return 0;
		if (ns < 300 * NSEC_PER_MSEC)
			return 1;
		if (ns <= 1000 * NSEC_PER_MSEC)
			return 2;
		if (ns <= 2000 * NSEC_PER_MSEC)
			return 3;
		return 4;
	}
	return 3;
}

static void mi_mm_add(struct mi_mm_count *c, u64 ns, unsigned long pages,
		      bool main)
{
	c->count++;
	c->total_ns += ns;
	c->max_ns = max(c->max_ns, ns);
	c->pages += pages;
	c->bucket[mi_mm_bucket(ns, main)]++;
}

/*
 * The donor's os_cpu_qi/is_qos_task is not present on Lahaina. Attribute
 * the QoS group to the existing foreground cpuset and actual RT/XR QoS
 * task state. Never manufacture a QoS event or change a task's policy.
 */
static bool mi_mm_qos_task(void)
{
	char name[MI_MM_NAME];
	bool qos = rt_task(current);

#ifdef CONFIG_XIAOMI_XR_QOS
	qos |= xr_qos_get(current) >= 6;
#endif
#ifdef CONFIG_CPUSETS
	rcu_read_lock();
	if (cgroup_name(task_cgroup(current, cpuset_cgrp_id), name,
			sizeof(name)) >= 0)
		qos |= !strcmp(name, "top-app") ||
		       !strcmp(name, "foreground_window");
	rcu_read_unlock();
#endif
	return qos;
}

static struct mi_mm_pending *mi_mm_find(struct task_struct *p, bool alloc)
{
	struct mi_mm_pending *row, *free = NULL;
	unsigned int i;

	row = pending[hash_ptr(p, MI_MM_HASH_BITS)];
	for (i = 0; i < MI_MM_WAYS; i++) {
		if (row[i].task == p &&
		    row[i].identity == p->start_boottime)
			return &row[i];
		if (!row[i].task && !free)
			free = &row[i];
	}
	return alloc ? free : NULL;
}

static void mi_mm_begin(void *unused, int order, gfp_t gfp_flags)
{
	struct mi_mm_pending *p;
	unsigned long flags;
	bool qos, main;
	u64 now;

	if (!READ_ONCE(scene_active))
		return;
	now = ktime_get_ns();
	main = current->pid == current->tgid;
	qos = mi_mm_qos_task();
	spin_lock_irqsave(&mi_mm_lock, flags);
	if (!scene_active)
		goto out;
	p = mi_mm_find(current, true);
	if (!p) {
		live.missed++;
		goto out;
	}
	if (p->task) {
		p->depth++;
		goto out;
	}
	p->task = current;
	p->identity = current->start_boottime;
	p->begin = now;
	p->depth = 1;
	p->main = main;
	p->qos = qos;
out:
	spin_unlock_irqrestore(&mi_mm_lock, flags);
}

static void mi_mm_end(void *unused, unsigned long pages)
{
	struct mi_mm_pending *p;
	unsigned long flags;
	u64 now, elapsed;

	if (!READ_ONCE(scene_active))
		return;
	now = ktime_get_ns();
	spin_lock_irqsave(&mi_mm_lock, flags);
	if (!scene_active)
		goto out;
	p = mi_mm_find(current, false);
	if (!p)
		goto out;
	if (--p->depth)
		goto out;
	elapsed = now >= p->begin ? now - p->begin : 0;
	mi_mm_add(&live.dr[MI_TOTAL], elapsed, pages, true);
	mi_mm_add(&live.dr[p->main ? MI_MAIN : MI_BG], elapsed, pages, p->main);
	if (p->qos)
		mi_mm_add(&live.dr[MI_QOS], elapsed, pages, true);
	memset(p, 0, sizeof(*p));
out:
	spin_unlock_irqrestore(&mi_mm_lock, flags);
}

static void mi_mm_exit_task(void *unused, struct task_struct *task,
			    bool group_dead)
{
	unsigned long flags;
	struct mi_mm_pending *p;

	if (!READ_ONCE(scene_active))
		return;
	spin_lock_irqsave(&mi_mm_lock, flags);
	p = mi_mm_find(task, false);
	if (p) {
		live.missed++;
		memset(p, 0, sizeof(*p));
	}
	spin_unlock_irqrestore(&mi_mm_lock, flags);
}

static void mi_mm_wake(void *unused, int nid, int zid, int order)
{
	struct mi_mm_kswapd *p;
	unsigned long flags;
	unsigned int cpu, khz;
	u64 now;

	if (!READ_ONCE(scene_active) || nid < 0 || nid >= MAX_NUMNODES)
		return;
	now = ktime_get_ns();
	cpu = raw_smp_processor_id();
	khz = cpufreq_quick_get(cpu);
	spin_lock_irqsave(&mi_mm_lock, flags);
	p = &kswapd_pending[nid];
	/* Repeated wake tracepoints in one active interval are not new runs. */
	if (scene_active && !p->active) {
		p->active = true;
		p->begin = now;
		p->cpu = cpu;
		p->khz = khz;
	}
	spin_unlock_irqrestore(&mi_mm_lock, flags);
}

static void mi_mm_finish_kswapd(struct mi_mm_kswapd *p, u64 now, unsigned int cpu, u32 khz)
{
	u64 ns;

	if (!p->active)
		return;
	ns = now >= p->begin ? now - p->begin : 0;
	mi_mm_add(&live.kswapd, ns, 0, false);
	/* Duration is the wake/sleep interval attributed to its starting CPU.
	 * Frequency statistics are arithmetic means of real endpoint samples,
	 * not reconstructed per-frequency residency.
	 */
	if (p->cpu < MI_MM_CPUS) {
		live.cpu_ns[p->cpu] += ns;
		if (p->khz) {
			live.cpu_freq_sum[p->cpu] += p->khz;
			live.cpu_freq_samples[p->cpu]++;
			live.cpu_last_khz[p->cpu] = p->khz;
		}
	}
	if (cpu < MI_MM_CPUS && khz) {
		live.cpu_freq_sum[cpu] += khz;
		live.cpu_freq_samples[cpu]++;
		live.cpu_last_khz[cpu] = khz;
	}
	memset(p, 0, sizeof(*p));
}

static void mi_mm_sleep(void *unused, int nid)
{
	unsigned long flags;
	u64 now;
	u32 khz;
	unsigned int cpu;

	if (!READ_ONCE(scene_active) || nid < 0 || nid >= MAX_NUMNODES)
		return;
	now = ktime_get_ns();
	cpu = raw_smp_processor_id();
	khz = cpufreq_quick_get(cpu);
	spin_lock_irqsave(&mi_mm_lock, flags);
	if (scene_active)
		mi_mm_finish_kswapd(&kswapd_pending[nid], now, cpu, khz);
	spin_unlock_irqrestore(&mi_mm_lock, flags);
}

static void mi_mm_clear_live(void)
{
	memset(&live, 0, sizeof(live));
	memset(pending, 0, sizeof(pending));
	memset(kswapd_pending, 0, sizeof(kswapd_pending));
}

static void mi_mm_save_scene(u64 now)
{
	unsigned int i, slot;

	for (i = 0; i < MAX_NUMNODES; i++)
		mi_mm_finish_kswapd(&kswapd_pending[i], now, MI_MM_CPUS, 0);
	for (i = 0; i < history_count; i++)
		if (!strcmp(scene_name, history[i].name))
			break;
	if (i == history_count) {
		if (history_count < MI_MM_SCENES)
			slot = history_count++;
		else
			slot = history_next++ % MI_MM_SCENES;
	} else {
		slot = i;
	}
	strscpy(history[slot].name, scene_name, MI_MM_NAME);
	history[slot].stats = live;
	WRITE_ONCE(scene_active, false);
	mi_mm_clear_live();
}

static ssize_t enable_show(struct kobject *kobj, struct kobj_attribute *attr,
			   char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(master_enable));
}

static ssize_t enable_store(struct kobject *kobj, struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	unsigned long flags;
	int val, ret = kstrtoint(buf, 10, &val);

	if (ret)
		return ret;
	if (val != 0 && val != 1)
		return -EINVAL;
	spin_lock_irqsave(&mi_mm_lock, flags);
	if (!val && scene_active)
		mi_mm_save_scene(ktime_get_ns());
	WRITE_ONCE(master_enable, !!val);
	spin_unlock_irqrestore(&mi_mm_lock, flags);
	return count;
}

static ssize_t enable_scene_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	char name[MI_MM_NAME];
	unsigned long flags;
	bool active;

	spin_lock_irqsave(&mi_mm_lock, flags);
	active = scene_active;
	strscpy(name, scene_name, sizeof(name));
	spin_unlock_irqrestore(&mi_mm_lock, flags);
	return active ? sysfs_emit(buf, "1 %s\n", name) : sysfs_emit(buf, "0\n");
}

static ssize_t enable_scene_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	char name[MI_MM_NAME] = "default", tail;
	unsigned long flags;
	int val, n, ret = 0;

	n = sscanf(buf, "%d %31s %c", &val, name, &tail);
	if (n < 1 || n > 2 || (val != 0 && val != 1) || (!val && n != 1))
		return -EINVAL;
	spin_lock_irqsave(&mi_mm_lock, flags);
	if (val) {
		if (!master_enable)
			ret = -EACCES;
		else if (scene_active && strcmp(name, scene_name))
			ret = -EBUSY;
		else if (!scene_active) {
			mi_mm_clear_live();
			strscpy(scene_name, name, sizeof(scene_name));
			WRITE_ONCE(scene_active, true);
		}
	} else if (scene_active) {
		mi_mm_save_scene(ktime_get_ns());
	}
	spin_unlock_irqrestore(&mi_mm_lock, flags);
	return ret ? ret : count;
}

static ssize_t reset_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	return sysfs_emit(buf, "Write 1 to reset all historical data\n");
}

static ssize_t reset_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	unsigned long flags;
	int val, ret = kstrtoint(buf, 10, &val);

	if (ret)
		return ret;
	if (val != 1)
		return -EINVAL;
	spin_lock_irqsave(&mi_mm_lock, flags);
	mi_mm_clear_live();
	memset(history, 0, sizeof(history));
	history_count = history_next = 0;
	spin_unlock_irqrestore(&mi_mm_lock, flags);
	return count;
}

static int mi_mm_emit_count(char *buf, int pos, const char *name,
			    const struct mi_mm_count *s, bool histogram,
			    bool main, bool hist)
{
	u64 avg = s->count ? div64_u64(s->total_ns, s->count) : 0;

	pos += sysfs_emit_at(buf, pos, "%s_DR_CNT: %llu\n", name, s->count);
	pos += sysfs_emit_at(buf, pos, "%s_Total: %llu ms\n", name,
			     div_u64(s->total_ns, NSEC_PER_MSEC));
	pos += sysfs_emit_at(buf, pos, "%s_max: %llu ms\n", name,
			     div_u64(s->max_ns, NSEC_PER_MSEC));
	if (hist)
		pos += sysfs_emit_at(buf, pos, "%s_DR_Avg: %llu\n", name,
				     div_u64(avg, NSEC_PER_MSEC));
	pos += sysfs_emit_at(buf, pos, "%s_avg: %llu ms\n", name,
			     div_u64(avg, NSEC_PER_MSEC));
	if (!histogram)
		return pos;
	pos += sysfs_emit_at(buf, pos, "%s_Time_Distribution:\n", name);
	if (main)
		pos += sysfs_emit_at(buf, pos,
			"  0-10ms: %llu\n  10-30ms: %llu\n  30-100ms: %llu\n  >100ms: %llu\n",
			s->bucket[0], s->bucket[1], s->bucket[2], s->bucket[3]);
	else
		pos += sysfs_emit_at(buf, pos,
			"  0-100ms: %llu\n  100-300ms: %llu\n  300-1000ms: %llu\n  1000-2000ms: %llu\n  >2001ms: %llu\n",
			s->bucket[0], s->bucket[1], s->bucket[2], s->bucket[3], s->bucket[4]);
	return pos;
}

static int mi_mm_emit_dr(char *buf, int pos, const struct mi_mm_stats *s, bool hist)
{
	if (!hist)
		pos += sysfs_emit_at(buf, pos, "=== 总直接内存回收统计 ===\n");
	pos = mi_mm_emit_count(buf, pos, "Total", &s->dr[MI_TOTAL], false, true, hist);
	if (!hist)
		pos += sysfs_emit_at(buf, pos, "\n=== QOS进程直接内存回收统计 ===\n");
	pos = mi_mm_emit_count(buf, pos, "QOS", &s->dr[MI_QOS], true, true, hist);
	if (!hist)
		pos += sysfs_emit_at(buf, pos, "\n=== 主线程直接内存回收统计 ===\n");
	pos = mi_mm_emit_count(buf, pos, "MainThread", &s->dr[MI_MAIN], true, true, hist);
	if (!hist)
		pos += sysfs_emit_at(buf, pos, "\n=== 后台线程直接内存回收统计 ===\n");
	pos = mi_mm_emit_count(buf, pos, "BGThread", &s->dr[MI_BG], true, false, hist);
	return pos;
}

static int mi_mm_emit_kswapd(char *buf, int pos, const struct mi_mm_stats *s,
			    bool hist)
{
	const struct mi_mm_count *ks = &s->kswapd;
	unsigned int cpu;
	u64 avg = ks->count ? div64_u64(ks->total_ns, ks->count) : 0;

	if (hist) {
		pos += sysfs_emit_at(buf, pos, "KSWAPD_Avg: %llu ms\n",
				     div_u64(avg, NSEC_PER_MSEC));
		pos += sysfs_emit_at(buf, pos,
			"KSWAPD_Time_Distribution:\n"
			"  0-100ms: %llu\n  100-300ms: %llu\n  300-1000ms: %llu\n"
			"  1000-2000ms: %llu\n  >2001ms: %llu\n",
			ks->bucket[0], ks->bucket[1], ks->bucket[2],
			ks->bucket[3], ks->bucket[4]);
		pos += sysfs_emit_at(buf, pos, "CPU_Avg_Freq:\n");
	} else {
		pos += sysfs_emit_at(buf, pos, "kswapd: %llu ms\n",
				     div_u64(ks->total_ns, NSEC_PER_MSEC));
	}
	for_each_possible_cpu(cpu) {
		u64 mhz;

		if (cpu >= MI_MM_CPUS)
			break;
		if (hist) {
			mhz = s->cpu_freq_samples[cpu] ?
				div64_u64(s->cpu_freq_sum[cpu],
					  s->cpu_freq_samples[cpu]) / 1000 : 0;
			pos += sysfs_emit_at(buf, pos, "  CPU%u: %llu MHz\n", cpu, mhz);
		} else {
			pos += sysfs_emit_at(buf, pos, "CPU%u: %llu ms | %u MHz\n",
				cpu, div_u64(s->cpu_ns[cpu], NSEC_PER_MSEC),
				s->cpu_last_khz[cpu] / 1000);
		}
	}
	return pos;
}

static ssize_t mi_mm_read_stats(char *buf, bool hist, bool kswapd)
{
	struct mi_mm_scene *copy;
	unsigned long flags;
	unsigned int n, i;
	int pos = 0;

	copy = kcalloc(MI_MM_SCENES, sizeof(*copy), GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	spin_lock_irqsave(&mi_mm_lock, flags);
	if (hist) {
		n = history_count;
		memcpy(copy, history, n * sizeof(*copy));
	} else {
		n = 1;
		copy[0].stats = live;
		strscpy(copy[0].name, scene_name, MI_MM_NAME);
	}
	spin_unlock_irqrestore(&mi_mm_lock, flags);
	if (!n)
		pos = sysfs_emit(buf, "No %s history data available\n",
				 kswapd ? "kswapd" : "direct reclaim");
	for (i = 0; i < n && pos < PAGE_SIZE - 1; i++) {
		if (hist)
			pos += sysfs_emit_at(buf, pos, "=== 场景: %s ===\n",
					     copy[i].name);
		if (kswapd)
			pos = mi_mm_emit_kswapd(buf, pos, &copy[i].stats, hist);
		else
			pos = mi_mm_emit_dr(buf, pos, &copy[i].stats, hist);
	}
	kfree(copy);
	return pos;
}

#define MI_MM_SHOW(name, hist, kswapd) \
static ssize_t name##_show(struct kobject *k, struct kobj_attribute *a, char *buf) \
{ return mi_mm_read_stats(buf, hist, kswapd); } \
static struct kobj_attribute name##_attr = __ATTR_RO(name)

MI_MM_SHOW(direct_reclaim_stat, false, false);
MI_MM_SHOW(history_direct_reclaim_stat, true, false);
MI_MM_SHOW(kswapd_stat, false, true);
MI_MM_SHOW(history_kswapd_stat, true, true);
static struct kobj_attribute enable_attr = __ATTR_RW(enable);
static struct kobj_attribute enable_scene_attr = __ATTR_RW(enable_scene);
static struct kobj_attribute reset_attr = __ATTR_RW(reset);

static struct attribute *mi_mm_attrs[] = {
	&enable_attr.attr, &enable_scene_attr.attr, &reset_attr.attr,
	&direct_reclaim_stat_attr.attr, &history_direct_reclaim_stat_attr.attr,
	&kswapd_stat_attr.attr, &history_kswapd_stat_attr.attr, NULL,
};
static const struct attribute_group mi_mm_group = { .attrs = mi_mm_attrs };

static int __init mi_memory_monitor_init(void)
{
	struct kobject *kobj;
	int ret;

	/* Native, typed callbacks: no private vendor-hook ABI assumptions. */
	ret = register_trace_mm_vmscan_direct_reclaim_begin(mi_mm_begin, NULL);
	if (ret)
		return ret;
	ret = register_trace_mm_vmscan_direct_reclaim_end(mi_mm_end, NULL);
	if (ret)
		goto direct_begin;
	ret = register_trace_mm_vmscan_memcg_reclaim_begin(mi_mm_begin, NULL);
	if (ret)
		goto direct_end;
	ret = register_trace_mm_vmscan_memcg_reclaim_end(mi_mm_end, NULL);
	if (ret)
		goto memcg_begin;
	ret = register_trace_mm_vmscan_kswapd_wake(mi_mm_wake, NULL);
	if (ret)
		goto memcg_end;
	ret = register_trace_mm_vmscan_kswapd_sleep(mi_mm_sleep, NULL);
	if (ret)
		goto wake;
	ret = register_trace_sched_process_exit(mi_mm_exit_task, NULL);
	if (ret)
		goto sleep;
	kobj = kobject_create_and_add("mi_memory_monitor", kernel_kobj);
	if (!kobj) {
		ret = -ENOMEM;
		goto exit_task;
	}
	ret = sysfs_create_group(kobj, &mi_mm_group);
	if (!ret) {
		pr_info("mi_memory_monitor: built-in native reclaim/kswapd monitor ready\n");
		return 0;
	}
	kobject_put(kobj);
exit_task:
	unregister_trace_sched_process_exit(mi_mm_exit_task, NULL);
sleep:
	unregister_trace_mm_vmscan_kswapd_sleep(mi_mm_sleep, NULL);
wake:
	unregister_trace_mm_vmscan_kswapd_wake(mi_mm_wake, NULL);
memcg_end:
	unregister_trace_mm_vmscan_memcg_reclaim_end(mi_mm_end, NULL);
memcg_begin:
	unregister_trace_mm_vmscan_memcg_reclaim_begin(mi_mm_begin, NULL);
direct_end:
	unregister_trace_mm_vmscan_direct_reclaim_end(mi_mm_end, NULL);
direct_begin:
	unregister_trace_mm_vmscan_direct_reclaim_begin(mi_mm_begin, NULL);
	tracepoint_synchronize_unregister();
	return ret;
}
device_initcall(mi_memory_monitor_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Venus built-in native reclaim latency monitor");
