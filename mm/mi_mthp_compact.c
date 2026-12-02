// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus native mTHP compaction policy. The donor control module was not
 * present in vendor_dlkm. Use real CPU time, available RAM and external
 * fragmentation; request the existing kcompactd, never force compaction
 * from a sysfs writer. Thresholds are explicitly percentages.
 */
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/compaction.h>
#include <linux/huge_mm.h>
#include <linux/bitops.h>
#include <linux/cpu.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel_stat.h>
#include <linux/kobject.h>
#include <linux/math64.h>
#include <linux/mutex.h>
#include <linux/sysfs.h>
#include <linux/vmstat.h>
#include <linux/workqueue.h>

#define MTHP_PERIOD_MS 5000
static DEFINE_MUTEX(mthp_lock);
static bool enabled;
static unsigned int busy_threshold = 35, low_threshold = 10, ratio = 75;
static u64 prev_total[NR_CPUS], prev_idle[NR_CPUS];
static cpumask_t prev_valid;
static unsigned int last_busy, last_available, last_frag, last_order;
static u64 samples, requests, skips_busy, skips_low, skips_order, skips_frag;

static void mthp_workfn(struct work_struct *work);
static DECLARE_DELAYED_WORK(mthp_work, mthp_workfn);

/* CPU accounting excludes guest time, already included in user/nice. */
static bool sample_busy(unsigned int *percent)
{
	u64 elapsed = 0, idle = 0;
	int cpu;

	cpus_read_lock();
	for_each_possible_cpu(cpu) {
		struct kernel_cpustat s;
		u64 total, idle_time;

		if (!cpu_online(cpu)) {
			cpumask_clear_cpu(cpu, &prev_valid);
			continue;
		}
		kcpustat_cpu_fetch(&s, cpu);
		idle_time = s.cpustat[CPUTIME_IDLE] + s.cpustat[CPUTIME_IOWAIT];
		total = idle_time + s.cpustat[CPUTIME_USER] + s.cpustat[CPUTIME_NICE] +
			s.cpustat[CPUTIME_SYSTEM] + s.cpustat[CPUTIME_IRQ] +
			s.cpustat[CPUTIME_SOFTIRQ] + s.cpustat[CPUTIME_STEAL];
		if (cpumask_test_cpu(cpu, &prev_valid) &&
		    total > prev_total[cpu] && idle_time >= prev_idle[cpu]) {
			u64 delta = total - prev_total[cpu];

			elapsed += delta;
			idle += min(delta, idle_time - prev_idle[cpu]);
		}
		prev_total[cpu] = total;
		prev_idle[cpu] = idle_time;
		cpumask_set_cpu(cpu, &prev_valid);
	}
	cpus_read_unlock();
	if (!elapsed)
		return false;
	*percent = div64_u64((elapsed - idle) * 100, elapsed);
	return true;
}

static unsigned int target_order(void)
{
	unsigned long mask = READ_ONCE(huge_anon_orders_always) |
			     READ_ONCE(huge_anon_orders_madvise);

	if (hugepage_global_enabled())
		mask |= READ_ONCE(huge_anon_orders_inherit);
	/* mTHP is below PMD order; the regular policy already handles PMD. */
	mask &= THP_ORDERS_ALL_ANON & (BIT(PMD_ORDER) - 1);
	return mask ? __fls(mask) : 0;
}

static void mthp_workfn(struct work_struct *work)
{
	unsigned long total = totalram_pages();
	long avail = si_mem_available();
	unsigned int busy, available, order, frag;
	struct zone *zone;
	bool candidate = false;

	mutex_lock(&mthp_lock);
	if (!enabled)
		goto out;
	if (!sample_busy(&busy))
		goto again;
	available = total ? div64_u64((u64)max(avail, 0L) * 100, total) : 0;
	order = target_order();
	last_busy = busy;
	last_available = min(available, 100U);
	last_order = order;
	last_frag = 0;
	samples++;
	if (busy > busy_threshold) {
		skips_busy++;
		goto again;
	}
	if (available < low_threshold) {
		skips_low++;
		goto again;
	}
	if (!order) {
		skips_order++;
		goto again;
	}
	for_each_populated_zone(zone) {
		if (zone_idx(zone) != ZONE_NORMAL && zone_idx(zone) != ZONE_MOVABLE)
			continue;
		frag = extfrag_for_order(zone, order);
		last_frag = max(last_frag, frag);
		if (frag < ratio ||
		    !compaction_suitable(zone, order, low_wmark_pages(zone), zone_idx(zone)))
			continue;
		wakeup_kcompactd(zone->zone_pgdat, order, zone_idx(zone));
		requests++;
		candidate = true;
	}
	if (!candidate)
		skips_frag++;
again:
	schedule_delayed_work(&mthp_work, msecs_to_jiffies(MTHP_PERIOD_MS));
out:
	mutex_unlock(&mthp_lock);
}

static ssize_t enabled_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(enabled));
}

static ssize_t enabled_store(struct kobject *k, struct kobj_attribute *a,
			     const char *buf, size_t n)
{
	bool val;
	int ret = kstrtobool(buf, &val);

	if (ret)
		return ret;
	mutex_lock(&mthp_lock);
	if (enabled != val) {
		WRITE_ONCE(enabled, val);
		cpumask_clear(&prev_valid);
		if (val)
			mod_delayed_work(system_wq, &mthp_work, 0);
		else
			cancel_delayed_work(&mthp_work);
	}
	mutex_unlock(&mthp_lock);
	return n;
}

#define PERCENT_ATTR(name) \
static ssize_t name##_show(struct kobject *k, struct kobj_attribute *a, char *b) \
{ return sysfs_emit(b, "%u\n", READ_ONCE(name)); } \
static ssize_t name##_store(struct kobject *k, struct kobj_attribute *a, \
			    const char *b, size_t n) \
{ \
	unsigned int v; \
	int ret = kstrtouint(b, 0, &v); \
	if (ret) return ret; \
	if (v > 100) return -ERANGE; \
	mutex_lock(&mthp_lock); \
	WRITE_ONCE(name, v); \
	mutex_unlock(&mthp_lock); \
	return n; \
} \
static struct kobj_attribute name##_attr = __ATTR_RW(name)

PERCENT_ATTR(busy_threshold);
PERCENT_ATTR(low_threshold);
PERCENT_ATTR(ratio);

static ssize_t status_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	ssize_t n;

	mutex_lock(&mthp_lock);
	n = sysfs_emit(buf, "samples=%llu requests=%llu busy_pct=%u available_pct=%u "
		"fragmentation_pct=%u order=%u skip_busy=%llu skip_low=%llu "
		"skip_no_order=%llu skip_fragmentation=%llu\n",
		samples, requests, last_busy, last_available, last_frag, last_order,
		skips_busy, skips_low, skips_order, skips_frag);
	mutex_unlock(&mthp_lock);
	return n;
}
static struct kobj_attribute enabled_attr = __ATTR_RW(enabled);
static struct kobj_attribute status_attr = __ATTR_RO(status);
static struct attribute *mthp_attrs[] = {
	&enabled_attr.attr, &busy_threshold_attr.attr,
	&low_threshold_attr.attr, &ratio_attr.attr, &status_attr.attr, NULL,
};
static const struct attribute_group mthp_group = {
	.name = "mthp_compact", .attrs = mthp_attrs,
};

static int __init mi_mthp_compact_init(void)
{
	if (!mm_kobj)
		return -ENODEV;
	return sysfs_create_group(mm_kobj, &mthp_group);
}
late_initcall(mi_mthp_compact_init);
