// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi CPU load diagnostic ABI on native CPU and process accounting.
 * The ROM's CpuLoadEventReceiver uses family xm_mimon, version 1,
 * REGISTER=1, EVENT=2, attributes MSG_TYPE=1, LEN=2, DATA=3 (s32 array).
 */
#include <linux/cred.h>
#include <linux/cpu.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel_stat.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/notifier.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/sched/cputime.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/sched/topology.h>
#include <linux/sysfs.h>
#include <linux/uidgid.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>
#include <net/net_namespace.h>

#define MIMON_TASKS 1024
#define MIMON_TOP 16
#define MIMON_HIGH_LOAD 1
#define MIMON_TASK_OVERUSE 2
#define MIMON_PROC_LOAD 5
#define MIMON_BIG_MASK 6

struct mimon_proc {
	struct pid *pid;
	u64 last_ns, last_cpu, long_ns, long_cpu;
	u64 last_short_report, last_long_report;
	u64 generation;
};
struct mimon_rank {
	u64 cpu;
	s32 pid;
};
static struct mimon_proc records[MIMON_TASKS];
static struct task_struct *task_refs[MIMON_TASKS];
static struct mimon_rank rank[MIMON_TOP];
static DEFINE_MUTEX(mimon_lock);
static u32 listener;
static bool mask_pending, cpu_load_enabled = true, cpu_stat_enabled, track_enabled;
static unsigned int threshold = 80, short_window_ms = 2000;
static unsigned int short_threshold = 90, long_multiplier = 5, long_threshold = 80;
static u32 mask_big, mask_bg, mask_root;
static u64 previous_total[NR_CPUS], previous_idle[NR_CPUS];
static cpumask_t previous_valid;
static unsigned int last_root, last_big, last_bg;
static bool high, have_load;
static u64 sample_count, messages, failures, generation, task_overflow;
static u64 last_sample_ns;
static struct genl_family mimon_family;
static void mimon_workfn(struct work_struct *work);
static DECLARE_DELAYED_WORK(mimon_work, mimon_workfn);

static int mimon_send(u32 type, const s32 *data, unsigned int len)
{
	struct sk_buff *skb;
	void *hdr;
	u32 portid = READ_ONCE(listener);
	int ret;

	if (!portid || !len || len > MIMON_TOP + 1)
		return -ENOTCONN;
	skb = genlmsg_new(NLMSG_GOODSIZE, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;
	hdr = genlmsg_put(skb, 0, 0, &mimon_family, 0, 2);
	if (!hdr)
		goto size;
	if (nla_put_u32(skb, 1, type) || nla_put_u32(skb, 2, len) ||
	    nla_put(skb, 3, len * sizeof(*data), data))
		goto size;
	genlmsg_end(skb, hdr);
	ret = genlmsg_unicast(&init_net, skb, portid);
	if (!ret)
		messages++;
	else {
		failures++;
		if (ret == -ESRCH || ret == -ECONNREFUSED)
			cmpxchg(&listener, portid, 0);
	}
	return ret;
size:
	nlmsg_free(skb);
	failures++;
	return -EMSGSIZE;
}

static int mimon_register(struct sk_buff *skb, struct genl_info *info)
{
	kuid_t uid = NETLINK_CB(skb).creds.uid;

	if (genl_info_net(info) != &init_net ||
	    (!uid_eq(uid, GLOBAL_ROOT_UID) && !uid_eq(uid, KUIDT_INIT(1000))))
		return -EPERM;
	if (!info->snd_portid)
		return -EINVAL;
	mutex_lock(&mimon_lock);
	/* Never let a test or second client displace the active ROM listener. */
	if (listener && listener != info->snd_portid) {
		mutex_unlock(&mimon_lock);
		return -EBUSY;
	}
	WRITE_ONCE(listener, info->snd_portid);
	mask_pending = true;
	have_load = false;
	mod_delayed_work(system_wq, &mimon_work, 0);
	mutex_unlock(&mimon_lock);
	return 0;
}

static int mimon_release(struct notifier_block *nb, unsigned long event, void *ptr)
{
	struct netlink_notify *n = ptr;

	if (event == NETLINK_URELEASE && n->protocol == NETLINK_GENERIC &&
	    n->net == &init_net)
		cmpxchg(&listener, n->portid, 0);
	return NOTIFY_DONE;
}
static struct notifier_block mimon_nb = { .notifier_call = mimon_release };
static const struct genl_ops mimon_ops[] = {
	{ .cmd = 1, .doit = mimon_register },
};
static struct genl_family mimon_family __ro_after_init = {
	.name = "xm_mimon",
	.version = 1,
	.maxattr = 3,
	.ops = mimon_ops,
	.n_ops = ARRAY_SIZE(mimon_ops),
	.module = THIS_MODULE,
};

static unsigned int load_pct(u64 total, u64 idle)
{
	return total ? div64_u64((total - min(total, idle)) * 100, total) : 0;
}

static bool cpu_sample(void)
{
	u64 total_delta[3] = {}, idle_delta[3] = {};
	u32 masks[] = { mask_root, mask_big, mask_bg };
	int cpu, i;

	cpus_read_lock();
	for_each_possible_cpu(cpu) {
		struct kernel_cpustat s;
		u64 total, idle;

		if (!cpu_online(cpu)) {
			cpumask_clear_cpu(cpu, &previous_valid);
			continue;
		}
		kcpustat_cpu_fetch(&s, cpu);
		idle = s.cpustat[CPUTIME_IDLE] + s.cpustat[CPUTIME_IOWAIT];
		total = idle + s.cpustat[CPUTIME_USER] + s.cpustat[CPUTIME_NICE] +
			s.cpustat[CPUTIME_SYSTEM] + s.cpustat[CPUTIME_IRQ] +
			s.cpustat[CPUTIME_SOFTIRQ] + s.cpustat[CPUTIME_STEAL];
		if (cpumask_test_cpu(cpu, &previous_valid) &&
		    total > previous_total[cpu] && idle >= previous_idle[cpu])
			for (i = 0; i < ARRAY_SIZE(masks); i++)
				if (masks[i] & BIT(cpu)) {
					total_delta[i] += total - previous_total[cpu];
					idle_delta[i] += idle - previous_idle[cpu];
				}
		previous_total[cpu] = total;
		previous_idle[cpu] = idle;
		cpumask_set_cpu(cpu, &previous_valid);
	}
	cpus_read_unlock();
	if (!total_delta[0])
		return false;
	last_root = load_pct(total_delta[0], idle_delta[0]);
	last_big = load_pct(total_delta[1], idle_delta[1]);
	last_bg = load_pct(total_delta[2], idle_delta[2]);
	sample_count++;
	return true;
}

static struct mimon_proc *find_proc(struct pid *pid)
{
	struct mimon_proc *empty = NULL;
	unsigned int i;

	for (i = 0; i < MIMON_TASKS; i++) {
		if (records[i].pid == pid)
			return &records[i];
		if (!records[i].pid && !empty)
			empty = &records[i];
	}
	if (empty)
		empty->pid = get_pid(pid);
	return empty;
}

static void rank_add(s32 pid, u64 delta)
{
	struct mimon_rank item = { delta, pid };
	unsigned int i;

	if (!delta)
		return;
	for (i = 0; i < MIMON_TOP; i++)
		if (item.cpu > rank[i].cpu)
			swap(item, rank[i]);
}

static bool report_overuse(struct task_struct *p, u64 elapsed, u64 delta,
			   unsigned int limit, unsigned int kind)
{
	u64 pct;
	s32 data[6];

	if (!elapsed)
		return false;
	pct = div64_u64(delta * 100, elapsed);
	if (pct < limit)
		return false;
	data[0] = task_tgid_nr(p);
	data[1] = from_kuid_munged(&init_user_ns, task_uid(p));
	data[2] = min_t(u64, div_u64(elapsed, NSEC_PER_MSEC), INT_MAX);
	data[3] = limit;
	data[4] = min_t(u64, pct, INT_MAX);
	data[5] = kind; /* ROM process types 2=short, 3=long. */
	return !mimon_send(MIMON_TASK_OVERUSE, data, ARRAY_SIZE(data));
}

static void proc_sample(void)
{
	struct task_struct *p;
	unsigned int n = 0, i;
	u64 now = ktime_get_ns();
	u64 window = (u64)short_window_ms * NSEC_PER_MSEC;
	u64 long_window = window * long_multiplier;

	generation++;
	memset(rank, 0, sizeof(rank));
	rcu_read_lock();
	for_each_process(p) {
		if (p->flags & PF_KTHREAD)
			continue;
		if (n == MIMON_TASKS) {
			task_overflow++;
			break;
		}
		get_task_struct(p);
		task_refs[n++] = p;
	}
	rcu_read_unlock();
	for (i = 0; i < n; i++) {
		struct mimon_proc *r;
		struct pid *pid;
		u64 utime, stime, runtime, elapsed, delta;

		p = task_refs[i];
		pid = get_task_pid(p, PIDTYPE_TGID);
		if (!pid)
			goto put;
		r = find_proc(pid);
		put_pid(pid);
		if (!r) {
			task_overflow++;
			goto put;
		}
		r->generation = generation;
		thread_group_cputime_adjusted(p, &utime, &stime);
		runtime = utime + stime;
		if (!r->last_ns || runtime < r->last_cpu) {
			r->last_ns = r->long_ns = now;
			r->last_cpu = r->long_cpu = runtime;
			goto put;
		}
		elapsed = now - r->last_ns;
		delta = runtime - r->last_cpu;
		rank_add(task_tgid_nr(p), delta);
		/* Do not ask the ROM to act on system or kernel processes.
		 * The process-overuse reporter is opt-in, and the ROM handles
		 * screen-off / freeze policy separately. */
		if (track_enabled && from_kuid_munged(&init_user_ns, task_uid(p)) >= 10000) {
			if (elapsed >= window && now - r->last_short_report >= long_window) {
				if (report_overuse(p, elapsed, delta, short_threshold, 2))
					r->last_short_report = now;
			}
			if (now - r->long_ns >= long_window) {
				report_overuse(p, now - r->long_ns, runtime - r->long_cpu,
					       long_threshold, 3);
				r->long_ns = now;
				r->long_cpu = runtime;
			}
		}
		r->last_ns = now;
		r->last_cpu = runtime;
put:
		put_task_struct(p);
		cond_resched();
	}
	for (i = 0; i < MIMON_TASKS; i++) {
		if (records[i].pid && records[i].generation != generation) {
			put_pid(records[i].pid);
			memset(&records[i], 0, sizeof(records[i]));
		}
	}
}

static void mimon_workfn(struct work_struct *work)
{
	s32 data[MIMON_TOP + 1] = {};
	bool state, measured;
	u64 now = ktime_get_ns();
	unsigned int i;

	mutex_lock(&mimon_lock);
	if (!READ_ONCE(listener))
		goto clear;
	if (mask_pending) {
		data[0] = mask_big;
		if (!mimon_send(MIMON_BIG_MASK, data, 1))
			mask_pending = false;
	}
		if (last_sample_ns && now - last_sample_ns <
	    (u64)short_window_ms * NSEC_PER_MSEC)
		goto later;
	last_sample_ns = now;
	measured = cpu_sample();
	if (cpu_stat_enabled || track_enabled) {
		proc_sample();
	} else {
		for (i = 0; i < MIMON_TASKS; i++) {
			put_pid(records[i].pid);
			memset(&records[i], 0, sizeof(records[i]));
		}
	}
	if (cpu_load_enabled && measured) {
		state = have_load && high ? last_root >= max(threshold, 5U) - 5 :
					   last_root >= threshold;
		if (!have_load || state != high) {
			data[0] = state ? 2 : 1;
			if (!mimon_send(MIMON_HIGH_LOAD, data, 1)) {
				high = state;
				have_load = true;
			}
			if (cpu_stat_enabled) {
				/* Root scope (cmd 1/2): actual top measured TGIDs.
				 * No invented per-cluster attribution. */
				data[0] = state ? 1 : 2;
				for (i = 0; i < MIMON_TOP; i++)
					data[i + 1] = state ? rank[i].pid : 0;
				mimon_send(MIMON_PROC_LOAD, data, ARRAY_SIZE(data));
			}
		}
	}
later:
	schedule_delayed_work(&mimon_work, msecs_to_jiffies(short_window_ms));
	goto out;
clear:
	for (i = 0; i < MIMON_TASKS; i++) {
		put_pid(records[i].pid);
		memset(&records[i], 0, sizeof(records[i]));
	}
	cpumask_clear(&previous_valid);
	last_sample_ns = 0;
out:
	mutex_unlock(&mimon_lock);
}

#define CONTROL(name, var, minval, maxval) \
static ssize_t name##_show(struct kobject *k, struct kobj_attribute *a, char *b) \
{ return sysfs_emit(b, "%u\n", READ_ONCE(var)); } \
static ssize_t name##_store(struct kobject *k, struct kobj_attribute *a, \
			    const char *b, size_t n) \
{ \
	unsigned int v; int ret = kstrtouint(b, 0, &v); \
	if (ret) return ret; \
	if (v - (unsigned int)(minval) > (unsigned int)(maxval) - (unsigned int)(minval)) return -ERANGE; \
	mutex_lock(&mimon_lock); \
	WRITE_ONCE(var, v); \
	mask_pending = true; \
	if (listener) mod_delayed_work(system_wq, &mimon_work, 0); \
	mutex_unlock(&mimon_lock); \
	return n; \
} \
static struct kobj_attribute name##_attr = __ATTR_RW(name)

CONTROL(enable, cpu_load_enabled, 0, 1);
CONTROL(threshold, threshold, 1, 100);
CONTROL(cpumask_big, mask_big, 1, U32_MAX);
CONTROL(cpumask_bg, mask_bg, 1, U32_MAX);
CONTROL(cpumask_root, mask_root, 1, U32_MAX);
CONTROL(proc_short_window_ms, short_window_ms, 250, 30000);
CONTROL(proc_short_thresh_pct, short_threshold, 1, 3200);
CONTROL(proc_long_window_multiplier, long_multiplier, 2, 60);
CONTROL(proc_long_thresh_pct, long_threshold, 1, 3200);

/* Independent enable attributes share the same userspace filename. */
CONTROL(stat_enable, cpu_stat_enabled, 0, 1);
CONTROL(track_enable, track_enabled, 0, 1);

static ssize_t status_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	ssize_t n;

	mutex_lock(&mimon_lock);
	n = sysfs_emit(buf, "listener=%u samples=%llu root=%u big=%u bg=%u messages=%llu "
		"failures=%llu task_overflow=%llu\n",
		listener, sample_count, last_root, last_big, last_bg,
		messages, failures, task_overflow);
	mutex_unlock(&mimon_lock);
	return n;
}
static struct kobj_attribute status_attr = __ATTR_RO(status);
static struct attribute *load_attrs[] = {
	&enable_attr.attr, &threshold_attr.attr, &cpumask_big_attr.attr,
	&cpumask_bg_attr.attr, &cpumask_root_attr.attr, &status_attr.attr, NULL,
};
static struct attribute *stat_attrs[] = { &stat_enable_attr.attr, NULL };
static struct attribute *track_attrs[] = {
	&track_enable_attr.attr, &proc_short_window_ms_attr.attr,
	&proc_short_thresh_pct_attr.attr, &proc_long_window_multiplier_attr.attr,
	&proc_long_thresh_pct_attr.attr, NULL,
};
static const struct attribute_group load_group = {
	.name = "cpu_load_monitor", .attrs = load_attrs,
};
static const struct attribute_group stat_group = {
	.name = "cpu_stat", .attrs = stat_attrs,
};
static const struct attribute_group track_group = {
	.name = "task_track", .attrs = track_attrs,
};
static const struct attribute_group *mimon_groups[] = {
	&load_group, &stat_group, &track_group, NULL,
};

static int __init mi_mimon_init(void)
{
	struct kobject *k;
	unsigned long min_capacity = ULONG_MAX;
	int cpu, ret;

	BUILD_BUG_ON(NR_CPUS > 32);
	for_each_possible_cpu(cpu)
		min_capacity = min(min_capacity, arch_scale_cpu_capacity(cpu));
	for_each_possible_cpu(cpu) {
		mask_root |= BIT(cpu);
		if (arch_scale_cpu_capacity(cpu) > min_capacity)
			mask_big |= BIT(cpu);
		else
			mask_bg |= BIT(cpu);
	}
	if (!mask_big)
		mask_big = mask_root;
	stat_enable_attr.attr.name = "enable";
	track_enable_attr.attr.name = "enable";
	ret = genl_register_family(&mimon_family);
	if (ret)
		return ret;
	ret = netlink_register_notifier(&mimon_nb);
	if (ret)
		goto unregister;
	k = kobject_create_and_add("mimon", kernel_kobj);
	if (!k) {
		ret = -ENOMEM;
		goto notifier;
	}
	ret = sysfs_create_groups(k, mimon_groups);
	if (ret) {
		kobject_put(k);
		goto notifier;
	}
	return 0;
notifier:
	netlink_unregister_notifier(&mimon_nb);
unregister:
	genl_unregister_family(&mimon_family);
	return ret;
}
late_initcall(mi_mimon_init);
