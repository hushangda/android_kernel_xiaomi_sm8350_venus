// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus RSS_MONITOR ABI, based on the vendor interface and the GPL-2.0
 * reconstruction in klarnet2009/dada-closed-modules,
 * ported/rss_monitor/rss_monitor.c (3c6328d3485aa7a630fe39af99f5a7d3e6e4f58e).
 *
 * Native built-in 6.18 implementation: bounded storage, typed tracepoint
 * callbacks, no allocations on the RSS update path, serialized controls.
 */
#include <linux/cred.h>
#include <linux/hash.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>
#include <net/net_namespace.h>
#include <trace/events/kmem.h>
#include <trace/events/sched.h>

#define RSS_HASH_BITS 10
#define RSS_WAYS 4
#define RSS_QUEUE_MAX 256
#define RSS_QUEUE_RETRY_MS 20
#define RSS_EVENT_CODE 50004
#define RSS_ABI_COUNTERS 4

struct rss_entry {
	const struct mm_struct *mm;
	u64 identity;
	unsigned long last[RSS_ABI_COUNTERS];
	unsigned long seen, last_report, retry_after;
	pid_t tgid;
	bool reported, retry_pending;
};

struct rss_event {
	u32 tgid, ppid, uid;
	char comm[TASK_COMM_LEN];
	u64 new_rss[RSS_ABI_COUNTERS], old_rss[RSS_ABI_COUNTERS];
};

static DEFINE_SPINLOCK(rss_lock);
static DEFINE_MUTEX(rss_control_lock);
static struct rss_entry rss_table[1 << RSS_HASH_BITS][RSS_WAYS];
static struct rss_event rss_queue[RSS_QUEUE_MAX];
static unsigned int head, tail, queued, inflight, entries, events_this_sec;
static unsigned long window_start;
static unsigned long rss_threshold_kb = 3072;
static unsigned long time_threshold_ms = 2500;
static unsigned long event_threshold = 10;
static unsigned long max_pending_works = RSS_QUEUE_MAX;
static bool enabled, debug;
static u64 dropped, evicted, delivered, no_listener, probe_ns, probe_count;
static struct workqueue_struct *rss_wq;
static struct proc_dir_entry *rss_dir;

/* The ROM system_server has CAP_NET_ADMIN; do not disclose process
 * memory or identity information to arbitrary unprivileged listeners.
 */
static const struct genl_multicast_group rss_groups[] = {
	{ .name = "events", .flags = GENL_MCAST_CAP_NET_ADMIN },
};
static struct genl_family rss_family __ro_after_init = {
	.name = "RSS_MONITOR",
	.version = 1,
	.maxattr = 7,
	.mcgrps = rss_groups,
	.n_mcgrps = ARRAY_SIZE(rss_groups),
	.module = THIS_MODULE,
};

static u64 rss_pages_to_bytes(unsigned long pages)
{
	return (u64)pages << PAGE_SHIFT;
}

static bool rss_delta_exceeds(unsigned long a, unsigned long b,
			       unsigned long threshold)
{
	unsigned long delta = a > b ? a - b : b - a;

	return delta >= threshold;
}

/*
 * Rate-limited processes retain their previous reported RSS snapshot.
 * The next qualifying update after the deadline can report the full
 * accumulated delta. Treat jiffies wrap correctly.
 */
static bool rss_retry_due(bool pending, unsigned long now,
			  unsigned long retry_after)
{
	return !pending || time_after_eq(now, retry_after);
}

static void rss_send(struct rss_event *e)
{
	struct sk_buff *skb;
	void *hdr;
	unsigned long flags;
	int ret = -ENOMEM;

	skb = genlmsg_new(nla_total_size(sizeof(u32)) * 4 +
			  nla_total_size(sizeof(e->comm)) +
			  nla_total_size(sizeof(e->new_rss)) +
			  nla_total_size(sizeof(e->old_rss)), GFP_KERNEL);
	if (!skb)
		goto done;
	hdr = genlmsg_put(skb, 0, 0, &rss_family, 0, 0);
	if (!hdr ||
	    nla_put_u32(skb, 1, RSS_EVENT_CODE) ||
	    nla_put_u32(skb, 2, e->tgid) ||
	    nla_put_u32(skb, 3, e->ppid) ||
	    nla_put_u32(skb, 4, e->uid) ||
	    nla_put(skb, 5, sizeof(e->comm), e->comm) ||
	    nla_put(skb, 6, sizeof(e->new_rss), e->new_rss) ||
	    nla_put(skb, 7, sizeof(e->old_rss), e->old_rss)) {
		nlmsg_free(skb);
		ret = -EMSGSIZE;
		goto done;
	}
	genlmsg_end(skb, hdr);
	ret = genlmsg_multicast(&rss_family, skb, 0, 0, GFP_KERNEL);
done:
	spin_lock_irqsave(&rss_lock, flags);
	inflight--;
	if (!ret)
		delivered++;
	else if (ret == -ESRCH)
		no_listener++;
	else
		dropped++;
	spin_unlock_irqrestore(&rss_lock, flags);
}

static void rss_worker(struct work_struct *work)
{
	struct rss_event event;
	unsigned long flags;

	for (;;) {
		spin_lock_irqsave(&rss_lock, flags);
		if (!queued) {
			spin_unlock_irqrestore(&rss_lock, flags);
			break;
		}
		event = rss_queue[tail];
		tail = (tail + 1) % RSS_QUEUE_MAX;
		queued--;
		inflight++;
		spin_unlock_irqrestore(&rss_lock, flags);
		rss_send(&event);
		cond_resched();
	}
}
static DECLARE_WORK(rss_work, rss_worker);

static struct rss_entry *rss_find(struct mm_struct *mm, pid_t tgid,
				   u64 identity, unsigned long now)
{
	struct rss_entry *row, *free = NULL, *oldest;
	int i;

	row = rss_table[hash_32(tgid, RSS_HASH_BITS)];
	oldest = &row[0];
	for (i = 0; i < RSS_WAYS; i++) {
		if (row[i].mm == mm && row[i].tgid == tgid &&
		    row[i].identity == identity)
			return &row[i];
		if (!row[i].mm && !free)
			free = &row[i];
		if (time_before(row[i].seen, oldest->seen))
			oldest = &row[i];
	}
	if (free) {
		entries++;
		oldest = free;
	} else {
		evicted++;
	}
	memset(oldest, 0, sizeof(*oldest));
	oldest->mm = mm;
	oldest->tgid = tgid;
	oldest->identity = identity;
	oldest->seen = now;
	for (i = 0; i < RSS_ABI_COUNTERS; i++)
		oldest->last[i] = get_mm_counter(mm, i);
	return oldest;
}

static void rss_probe(void *data, struct mm_struct *mm, int member)
{
	struct rss_entry *entry;
	struct rss_event *e;
	struct task_struct *p, *parent;
	unsigned long flags, now, cur, threshold;
	u64 start = 0, identity;
	pid_t tgid;
	int i;

	if (!READ_ONCE(enabled) || (unsigned int)member >= RSS_ABI_COUNTERS)
		return;
	if (READ_ONCE(debug))
		start = ktime_get_ns();
	/* mm->owner and group leader are only dereferenced under RCU.
	 * Use the leader identity so a reused PID or exec cannot inherit RSS.
	 */
	rcu_read_lock();
	if (current->mm == mm && !(current->flags & PF_KTHREAD)) {
		p = READ_ONCE(current->group_leader);
	} else {
#ifdef CONFIG_MEMCG
		p = rcu_dereference(mm->owner);
		if (p)
			p = READ_ONCE(p->group_leader);
#else
		p = NULL;
#endif
	}
	if (!p || (READ_ONCE(p->flags) & PF_KTHREAD) ||
	    READ_ONCE(p->mm) != mm)
		goto out_rcu;
	tgid = task_tgid_nr(p);
	if (tgid <= 0 || !strcmp(p->comm, "sh") || !strcmp(p->comm, "dumpsys"))
		goto out_rcu;
	identity = READ_ONCE(p->start_boottime);
	now = jiffies;

	spin_lock_irqsave(&rss_lock, flags);
	if (!enabled)
		goto out;
	entry = rss_find(mm, tgid, identity, now);
	entry->seen = now;
	if (entry->reported &&
	    time_before(now, entry->last_report +
			msecs_to_jiffies(time_threshold_ms)))
		goto out;
	if (!rss_retry_due(entry->retry_pending, now, entry->retry_after))
		goto out;
	entry->retry_pending = false;
	cur = get_mm_counter(mm, member);
	threshold = DIV_ROUND_UP(rss_threshold_kb, PAGE_SIZE / 1024);
	if (!rss_delta_exceeds(cur, entry->last[member], threshold))
		goto out;
	if (time_after_eq(now, window_start + HZ)) {
		window_start = now;
		events_this_sec = 0;
	}
	if (events_this_sec >= event_threshold) {
		entry->retry_after = window_start + HZ;
		entry->retry_pending = true;
		dropped++;
		goto out;
	}
	if (queued + inflight >= max_pending_works) {
		entry->retry_after = now + max_t(unsigned long, 1,
				msecs_to_jiffies(RSS_QUEUE_RETRY_MS));
		entry->retry_pending = true;
		dropped++;
		goto out;
	}
	if (!genl_has_listeners(&rss_family, &init_net, 0)) {
		no_listener++;
		entry->last[member] = cur;
		entry->last_report = now;
		entry->reported = true;
		goto out;
	}
	e = &rss_queue[head];
	memset(e, 0, sizeof(*e));
	e->tgid = tgid;
	parent = rcu_dereference(p->real_parent);
	e->ppid = parent ? task_tgid_nr(parent) : 0;
	e->uid = from_kuid_munged(&init_user_ns, task_uid(p));
	/* comm is advisory, bounded and may change concurrently. No task_lock
	 * in an RSS tracepoint, which can already run under MM locks.
	 */
	memcpy(e->comm, p->comm, sizeof(e->comm) - 1);
	for (i = 0; i < RSS_ABI_COUNTERS; i++) {
		e->old_rss[i] = rss_pages_to_bytes(entry->last[i]);
		entry->last[i] = get_mm_counter(mm, i);
		e->new_rss[i] = rss_pages_to_bytes(entry->last[i]);
	}
	head = (head + 1) % RSS_QUEUE_MAX;
	queued++;
	events_this_sec++;
	entry->last_report = now;
	entry->reported = true;
	queue_work(rss_wq, &rss_work);
out:
	if (start) {
		probe_ns += ktime_get_ns() - start;
		probe_count++;
	}
	spin_unlock_irqrestore(&rss_lock, flags);
out_rcu:
	rcu_read_unlock();
}

static void rss_exit(void *data, struct task_struct *p, bool group_dead)
{
	struct rss_entry *row;
	unsigned long flags;
	pid_t tgid;
	u64 identity;
	int i;

	if (!group_dead || !READ_ONCE(enabled))
		return;
	tgid = task_tgid_nr(p);
	identity = READ_ONCE(p->group_leader->start_boottime);
	spin_lock_irqsave(&rss_lock, flags);
	row = rss_table[hash_32(tgid, RSS_HASH_BITS)];
	for (i = 0; i < RSS_WAYS; i++) {
		if (row[i].mm && row[i].tgid == tgid &&
		    row[i].identity == identity) {
			memset(&row[i], 0, sizeof(row[i]));
			entries--;
		}
	}
	spin_unlock_irqrestore(&rss_lock, flags);
}

enum rss_control {
	RSS_ENABLE, RSS_DEBUG, RSS_THRESHOLD, RSS_TIME, RSS_EVENTS, RSS_PENDING,
	RSS_STATS,
};

static int rss_show(struct seq_file *m, void *v)
{
	enum rss_control ctrl = (unsigned long)m->private;
	unsigned long flags, value = 0;
	u64 d, e, sent, absent, ns, count;
	unsigned int n, pending_count, rate;
	bool dbg;

	spin_lock_irqsave(&rss_lock, flags);
	switch (ctrl) {
	case RSS_ENABLE: value = enabled; break;
	case RSS_DEBUG: value = debug; break;
	case RSS_THRESHOLD: value = rss_threshold_kb; break;
	case RSS_TIME: value = time_threshold_ms; break;
	case RSS_EVENTS: value = event_threshold; break;
	case RSS_PENDING: value = max_pending_works; break;
	case RSS_STATS:
		n = entries;
		pending_count = queued + inflight;
		rate = time_after_eq(jiffies, window_start + HZ) ? 0 : events_this_sec;
		d = dropped;
		e = evicted;
		sent = delivered;
		absent = no_listener;
		ns = probe_ns;
		count = probe_count;
		dbg = debug;
		break;
	}
	spin_unlock_irqrestore(&rss_lock, flags);
	if (ctrl != RSS_STATS) {
		seq_printf(m, "%lu\n", value);
		return 0;
	}
	seq_printf(m, "entry_count: %u\nmemory_bytes: %zu\nevents_this_sec: %u\n"
		   "dropped_events: %llu\npending_works: %u\n",
		   n, sizeof(rss_table) + sizeof(rss_queue), rate, d, pending_count);
	if (dbg)
		seq_printf(m, "probe_avg_ns: %llu\n", count ? div64_u64(ns, count) : 0);
	seq_printf(m, "delivered_events: %llu\nno_listener: %llu\nevicted_entries: %llu\n",
		   sent, absent, e);
	return 0;
}

static int rss_open(struct inode *inode, struct file *file)
{
	return single_open(file, rss_show, pde_data(inode));
}

static ssize_t rss_write(struct file *file, const char __user *buf,
			 size_t len, loff_t *ppos)
{
	struct seq_file *m = file->private_data;
	enum rss_control ctrl = (unsigned long)m->private;
	unsigned long val, flags;
	int ret;

	ret = kstrtoul_from_user(buf, len, 10, &val);
	if (ret)
		return ret;
	switch (ctrl) {
	case RSS_ENABLE:
	case RSS_DEBUG:
		if (val > 1)
			return -EINVAL;
		break;
	case RSS_THRESHOLD:
		if (!val || val > 1024 * 1024)
			return -ERANGE;
		break;
	case RSS_TIME:
		if (val > 3600000)
			return -ERANGE;
		break;
	case RSS_EVENTS:
		if (!val || val > 1000)
			return -ERANGE;
		break;
	case RSS_PENDING:
		if (!val || val > RSS_QUEUE_MAX)
			return -ERANGE;
		break;
	case RSS_STATS:
		if (val != 1)
			return -EINVAL;
		break;
	default:
		return -EINVAL;
	}
	mutex_lock(&rss_control_lock);
	if (ctrl == RSS_ENABLE && !!val != enabled) {
		if (val) {
			ret = register_trace_rss_stat(rss_probe, NULL);
			if (ret)
				goto unlock;
			WRITE_ONCE(enabled, true);
		} else {
			WRITE_ONCE(enabled, false);
			unregister_trace_rss_stat(rss_probe, NULL);
			tracepoint_synchronize_unregister();
			flush_workqueue(rss_wq);
			spin_lock_irqsave(&rss_lock, flags);
			memset(rss_table, 0, sizeof(rss_table));
			entries = 0;
			spin_unlock_irqrestore(&rss_lock, flags);
		}
		goto unlock;
	}
	spin_lock_irqsave(&rss_lock, flags);
	switch (ctrl) {
	case RSS_DEBUG: WRITE_ONCE(debug, !!val); break;
	case RSS_THRESHOLD: rss_threshold_kb = val; break;
	case RSS_TIME: time_threshold_ms = val; break;
	case RSS_EVENTS: event_threshold = val; break;
	case RSS_PENDING: max_pending_works = val; break;
	case RSS_STATS:
		dropped = evicted = delivered = no_listener = 0;
		probe_ns = probe_count = 0;
		events_this_sec = 0;
		window_start = jiffies;
		break;
	default: break;
	}
	spin_unlock_irqrestore(&rss_lock, flags);
unlock:
	mutex_unlock(&rss_control_lock);
	return ret ? ret : len;
}

static const struct proc_ops rss_ops = {
	.proc_open = rss_open, .proc_read = seq_read, .proc_write = rss_write,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static const char *const rss_names[] = {
	[RSS_ENABLE] = "enable", [RSS_DEBUG] = "debug",
	[RSS_THRESHOLD] = "rss_threshold", [RSS_TIME] = "time_threshold",
	[RSS_EVENTS] = "event_threshold", [RSS_PENDING] = "max_pending_works",
	[RSS_STATS] = "stats",
};

static int __init rss_monitor_init(void)
{
	int ret, i;

	BUILD_BUG_ON(NR_MM_COUNTERS != RSS_ABI_COUNTERS);
	window_start = jiffies;
	rss_wq = alloc_ordered_workqueue("rss_mon_wq", WQ_MEM_RECLAIM);
	if (!rss_wq)
		return -ENOMEM;
	ret = genl_register_family(&rss_family);
	if (ret)
		goto wq;
	ret = register_trace_sched_process_exit(rss_exit, NULL);
	if (ret)
		goto genl;
	rss_dir = proc_mkdir("rss_monitor", NULL);
	if (!rss_dir) {
		ret = -ENOMEM;
		goto exit;
	}
	for (i = 0; i < ARRAY_SIZE(rss_names); i++)
		if (!proc_create_data(rss_names[i], 0644, rss_dir, &rss_ops,
				      (void *)(unsigned long)i)) {
			ret = -ENOMEM;
			goto proc;
		}
	pr_info("rss_monitor: built-in RSS_MONITOR/events ready\n");
	return 0;
proc:
	proc_remove(rss_dir);
exit:
	unregister_trace_sched_process_exit(rss_exit, NULL);
	tracepoint_synchronize_unregister();
genl:
	genl_unregister_family(&rss_family);
wq:
	destroy_workqueue(rss_wq);
	return ret;
}
device_initcall(rss_monitor_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Venus built-in bounded RSS_MONITOR event transport");
