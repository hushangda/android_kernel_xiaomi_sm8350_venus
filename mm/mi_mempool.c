// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus memory reserve, native page allocator lifecycle.
 *
 * Reserved pages remain normally allocated and referenced. To assist a
 * slowpath allocation, release one matching-order block through the normal
 * buddy free path and let the original allocation context retry. No insertion of
 * already prepared pages into frozen-page allocations, no CMA/zone/NUMA or
 * memcg constraint bypass, and no duplicate page-owner/KASAN setup.
 */
#include <linux/cred.h>
#include <linux/gfp.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/mi_mempool.h>
#include <linux/mm.h>
#include <linux/math64.h>
#include <linux/sizes.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/shrinker.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/vmstat.h>
#include <linux/workqueue.h>

#define MI_POOL_CLASSES 4
#define MI_POOL_PIDS 5
#define MI_POOL_BATCH 64
#define MI_POOL_BASE_PAGES (SZ_1M >> PAGE_SHIFT)
#define MI_POOL_MAX_THRESHOLD 2048
#define MI_POOL_DELAY_MS 1000
#define MI_POOL_PRESSURE_MS 5000

struct mi_pool_class {
	struct list_head pages;
	unsigned int order;
	unsigned int count;
	u64 refills, releases, reclaimed, retry_ok, retry_fail;
};

static struct mi_pool_class pools[MI_POOL_CLASSES] = {
	{ .order = 0 }, { .order = 1 }, { .order = 4 }, { .order = 5 },
};
static DEFINE_SPINLOCK(pool_lock);
static DEFINE_MUTEX(pool_config_lock);
static bool pool_ready, pool_enabled = true;
static unsigned int pool_scene;
static unsigned int threshold_mb = 64;
static unsigned long refill_after;
static u64 last_refill_ns, last_refill_blocks, refill_failures;
static struct pid *pool_pids[MI_POOL_PIDS];
static u64 pid_uses[MI_POOL_PIDS];
static u64 system_uses, system_failures;
static unsigned int total_pages;
static void mi_pool_refill(struct work_struct *work);
static DECLARE_DELAYED_WORK(pool_work, mi_pool_refill);

static int pool_index(unsigned int order)
{
	unsigned int i;

	for (i = 0; i < MI_POOL_CLASSES; i++)
		if (pools[i].order == order)
			return i;
	return -1;
}

static unsigned int pool_target(unsigned int order, unsigned int scene)
{
	/* 4 MiB normally, up to 8 MiB in an explicit latency-sensitive scene. */
	return (MI_POOL_BASE_PAGES << !!scene) >> order;
}

static unsigned long threshold_pages(void)
{
	return (unsigned long)READ_ONCE(threshold_mb) << (20 - PAGE_SHIFT);
}

static struct page *pop_locked(unsigned int i, bool reclaim)
{
	struct mi_pool_class *p = &pools[i];
	struct page *page;

	if (!p->count)
		return NULL;
	page = list_first_entry(&p->pages, struct page, lru);
	list_del_init(&page->lru);
	p->count--;
	total_pages -= 1U << p->order;
	if (reclaim)
		p->reclaimed++;
	else
		p->releases++;
	return page;
}

static unsigned long mi_pool_drain(unsigned long target)
{
	unsigned long freed = 0, flags;
	struct page *page;
	int i;

	while (freed < target) {
		page = NULL;
		spin_lock_irqsave(&pool_lock, flags);
		/* Return contiguous higher-order blocks before smaller blocks. */
		for (i = MI_POOL_CLASSES - 1; i >= 0; i--)
			if ((page = pop_locked(i, true)))
				break;
		if (page)
			refill_after = jiffies + msecs_to_jiffies(MI_POOL_PRESSURE_MS);
		spin_unlock_irqrestore(&pool_lock, flags);
		if (!page)
			break;
		__free_pages(page, pools[i].order);
		freed += 1UL << pools[i].order;
	}
	return freed;
}

static unsigned long pool_count(struct shrinker *s, struct shrink_control *sc)
{
	return READ_ONCE(total_pages);
}

static unsigned long pool_scan(struct shrinker *s, struct shrink_control *sc)
{
	/* Base-page units, not the number of page blocks. */
	unsigned long n = mi_pool_drain(sc->nr_to_scan);

	sc->nr_scanned = n;
	/* Another allocator or reclaimer may already have emptied the pool. */
	return n ?: SHRINK_STOP;
}

static void mi_pool_refill(struct work_struct *work)
{
	unsigned int i, attempt, filled = 0;
	unsigned long flags;
	struct page *page;
	bool want, enabled;

	if (!READ_ONCE(pool_enabled))
		return;
	for (i = 0; i < MI_POOL_PIDS; i++) {
		struct pid *drop = NULL;

		spin_lock_irqsave(&pool_lock, flags);
		rcu_read_lock();
		if (pool_pids[i] && !pid_task(pool_pids[i], PIDTYPE_TGID)) {
			drop = pool_pids[i];
			pool_pids[i] = NULL;
			pid_uses[i] = 0;
		}
		rcu_read_unlock();
		spin_unlock_irqrestore(&pool_lock, flags);
		put_pid(drop);
	}
	if (global_zone_page_state(NR_FREE_PAGES) < threshold_pages() ||
	    si_mem_available() < (long)(threshold_pages() + 2 * MI_POOL_BASE_PAGES)) {
		mi_pool_drain(ULONG_MAX);
		goto later;
	}
	/* Reclaim excess after leaving a latency-sensitive scene. */
	for (i = 0; i < MI_POOL_CLASSES; i++) {
		struct mi_pool_class *p = &pools[i];

		for (;;) {
			spin_lock_irqsave(&pool_lock, flags);
			page = p->count > pool_target(p->order, pool_scene) ?
				pop_locked(i, true) : NULL;
			spin_unlock_irqrestore(&pool_lock, flags);
			if (!page)
				break;
			__free_pages(page, p->order);
		}
	}
	/* Optional reserves can wait for the next refill instead of waking kswapd. */
	for (i = 0; i < MI_POOL_CLASSES; i++) {
		struct mi_pool_class *p = &pools[i];

		for (attempt = 0; attempt < MI_POOL_BATCH; attempt++) {
			spin_lock_irqsave(&pool_lock, flags);
			want = pool_enabled && time_after_eq(jiffies, refill_after) &&
				p->count < pool_target(p->order, pool_scene);
			spin_unlock_irqrestore(&pool_lock, flags);
			if (!want)
				break;
			if (global_zone_page_state(NR_FREE_PAGES) <
			    threshold_pages() + (1UL << p->order))
				break;
			page = alloc_pages(__GFP_NOWARN | __GFP_NOMEMALLOC, p->order);
			spin_lock_irqsave(&pool_lock, flags);
			if (!page) {
				refill_failures++;
				spin_unlock_irqrestore(&pool_lock, flags);
				break;
			}
			want = pool_enabled && time_after_eq(jiffies, refill_after) &&
				p->count < pool_target(p->order, pool_scene);
			if (want) {
				list_add_tail(&page->lru, &p->pages);
				p->count++;
				p->refills++;
				total_pages += 1U << p->order;
				filled++;
			}
			spin_unlock_irqrestore(&pool_lock, flags);
			if (!want)
				__free_pages(page, p->order);
		}
	}
later:
	spin_lock_irqsave(&pool_lock, flags);
	if (filled) {
		last_refill_ns = ktime_get_boottime_ns();
		last_refill_blocks = filled;
	}
	enabled = pool_enabled;
	spin_unlock_irqrestore(&pool_lock, flags);
	if (enabled)
		schedule_delayed_work(&pool_work, msecs_to_jiffies(MI_POOL_DELAY_MS));
}

bool mi_mempool_release_for_alloc(gfp_t gfp, unsigned int order)
{
	unsigned long flags;
	struct page *page = NULL;
	int i, slot = -1;
	bool core;
	char comm[TASK_COMM_LEN];

	if (!READ_ONCE(pool_ready) || !READ_ONCE(pool_enabled) ||
	    !(gfp & __GFP_DIRECT_RECLAIM) || !in_task() ||
	    (current->flags & (PF_MEMALLOC | PF_KTHREAD)))
		return false;
	i = pool_index(order);
	if (i < 0)
		return false;
	get_task_comm(comm, current->group_leader);
	core = uid_eq(current_uid(), KUIDT_INIT(1000)) &&
		!strcmp(comm, "system_server");
	spin_lock_irqsave(&pool_lock, flags);
	if (!pool_enabled)
		goto out;
	for (slot = 0; slot < MI_POOL_PIDS; slot++)
		if (pool_pids[slot] && pool_pids[slot] == task_tgid(current))
			break;
	if (!core && slot == MI_POOL_PIDS && !pool_scene)
		goto out;
	page = pop_locked(i, false);
	if (page) {
		refill_after = jiffies + msecs_to_jiffies(MI_POOL_PRESSURE_MS);
		if (slot < MI_POOL_PIDS)
			pid_uses[slot]++;
		if (core)
			system_uses++;
	} else if (core) {
		system_failures++;
	}
out:
	spin_unlock_irqrestore(&pool_lock, flags);
	if (!page)
		return false;
	mi_mempool_free_for_retry(page, order);
	return true;
}

void mi_mempool_retry_result(unsigned int order, bool success)
{
	unsigned long flags;
	int i = pool_index(order);

	if (i < 0)
		return;
	spin_lock_irqsave(&pool_lock, flags);
	if (success)
		pools[i].retry_ok++;
	else
		pools[i].retry_fail++;
	spin_unlock_irqrestore(&pool_lock, flags);
}

void mi_mempool_set_scene(unsigned int scene)
{
	unsigned long flags;
	bool active;

	spin_lock_irqsave(&pool_lock, flags);
	pool_scene = scene;
	active = pool_ready && pool_enabled;
	spin_unlock_irqrestore(&pool_lock, flags);
	if (active)
		mod_delayed_work(system_wq, &pool_work, 0);
}

static ssize_t config_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(pool_enabled));
}

static ssize_t config_store(struct kobject *k, struct kobj_attribute *a,
			    const char *buf, size_t n)
{
	unsigned int val;
	unsigned long flags;
	int ret = kstrtouint(buf, 0, &val);

	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;
	mutex_lock(&pool_config_lock);
	spin_lock_irqsave(&pool_lock, flags);
	WRITE_ONCE(pool_enabled, !!val);
	spin_unlock_irqrestore(&pool_lock, flags);
	if (!val) {
		cancel_delayed_work_sync(&pool_work);
		mi_pool_drain(ULONG_MAX);
	} else {
		mod_delayed_work(system_wq, &pool_work, 0);
	}
	mutex_unlock(&pool_config_lock);
	return n;
}

static ssize_t direct_reclaim_threshold_mb_show(struct kobject *k,
					struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(threshold_mb));
}

static ssize_t direct_reclaim_threshold_mb_store(struct kobject *k,
	struct kobj_attribute *a, const char *buf, size_t n)
{
	unsigned int val;
	int ret = kstrtouint(buf, 0, &val);

	if (ret)
		return ret;
	if (val < 32 || val > MI_POOL_MAX_THRESHOLD)
		return -ERANGE;
	WRITE_ONCE(threshold_mb, val);
	return n;
}

static ssize_t pids_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned long flags;
	unsigned int i, len = 0;

	spin_lock_irqsave(&pool_lock, flags);
	for (i = 0; i < MI_POOL_PIDS; i++)
		if (pool_pids[i])
			len += sysfs_emit_at(buf, len, "%d ", pid_nr(pool_pids[i]));
	spin_unlock_irqrestore(&pool_lock, flags);
	return len + sysfs_emit_at(buf, len, "\n");
}

static ssize_t pids_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t n)
{
	struct pid *pid, *drop = NULL;
	unsigned long flags;
	int nr, i, empty = -1, ret = kstrtoint(buf, 0, &nr);

	if (ret || !nr || nr == INT_MIN)
		return -EINVAL;
	pid = find_get_pid(abs(nr));
	if (!pid)
		return -ESRCH;
	if (nr > 0) {
		bool live;

		rcu_read_lock();
		live = !!pid_task(pid, PIDTYPE_TGID);
		rcu_read_unlock();
		if (!live) {
			put_pid(pid);
			return -ESRCH;
		}
	}
	spin_lock_irqsave(&pool_lock, flags);
	for (i = 0; i < MI_POOL_PIDS; i++) {
		if (pool_pids[i] == pid)
			break;
		if (!pool_pids[i] && empty < 0)
			empty = i;
	}
	if (nr < 0) {
		if (i == MI_POOL_PIDS) {
			ret = -ENOENT;
		} else {
			drop = pool_pids[i];
			pool_pids[i] = NULL;
			pid_uses[i] = 0;
		}
	} else if (i == MI_POOL_PIDS) {
		if (empty < 0) {
			ret = -ENOSPC;
		} else {
			pool_pids[empty] = get_pid(pid);
			pid_uses[empty] = 0;
		}
	}
	spin_unlock_irqrestore(&pool_lock, flags);
	put_pid(drop);
	put_pid(pid);
	return ret ? ret : n;
}

static ssize_t process_use_count_show(struct kobject *k, struct kobj_attribute *a,
					char *buf)
{
	unsigned long flags;
	unsigned int i, len = 0;

	spin_lock_irqsave(&pool_lock, flags);
	len += sysfs_emit_at(buf, len, "system_server: %llu %llu\n", system_uses, system_failures);
	for (i = 0; i < MI_POOL_PIDS; i++)
		if (pool_pids[i])
			len += sysfs_emit_at(buf, len, "%d:%llu\n",
					    pid_nr(pool_pids[i]), pid_uses[i]);
	spin_unlock_irqrestore(&pool_lock, flags);
	return len;
}

static ssize_t general_stat_info_show(struct kobject *k, struct kobj_attribute *a,
					char *buf)
{
	unsigned long flags;
	unsigned int i, len = 0;

	spin_lock_irqsave(&pool_lock, flags);
	len += sysfs_emit_at(buf, len, "total_page_num: %u\n", total_pages);
	for (i = 0; i < MI_POOL_CLASSES; i++) {
		struct mi_pool_class *p = &pools[i];

		len += sysfs_emit_at(buf, len, "order-%u: %u %u %llu %llu %llu %llu\n",
				     p->order, p->count, pool_target(p->order, pool_scene),
				     p->refills, p->releases, p->reclaimed, p->retry_ok);
	}
	len += sysfs_emit_at(buf, len, "last_refill: %llu %llu %llu\n",
			     div_u64(last_refill_ns, NSEC_PER_MSEC),
			     last_refill_blocks, refill_failures);
	len += sysfs_emit_at(buf, len, "direct_reclaim_threshold:%umb\n",
			     READ_ONCE(threshold_mb));
	spin_unlock_irqrestore(&pool_lock, flags);
	return len;
}

static struct kobj_attribute config_attr = __ATTR_RW(config);
static struct kobj_attribute pids_attr = __ATTR_RW(pids);
static struct kobj_attribute threshold_attr = __ATTR_RW(direct_reclaim_threshold_mb);
static struct kobj_attribute process_attr = __ATTR_RO(process_use_count);
static struct kobj_attribute stat_attr = __ATTR_RO(general_stat_info);
static struct attribute *pool_attrs[] = {
	&config_attr.attr, &pids_attr.attr, &threshold_attr.attr,
	&process_attr.attr, &stat_attr.attr, NULL,
};
static const struct attribute_group pool_group = { .attrs = pool_attrs };

static int __init mi_mempool_init(void)
{
	struct kobject *k;
	struct shrinker *s;
	unsigned int i;
	int ret;

	for (i = 0; i < MI_POOL_CLASSES; i++)
		INIT_LIST_HEAD(&pools[i].pages);
	s = shrinker_alloc(0, "mi_mempool");
	if (!s)
		return -ENOMEM;
	s->count_objects = pool_count;
	s->scan_objects = pool_scan;
	s->seeks = DEFAULT_SEEKS;
	k = kobject_create_and_add("mi_mempool", kernel_kobj);
	if (!k) {
		shrinker_free(s);
		return -ENOMEM;
	}
	ret = sysfs_create_group(k, &pool_group);
	if (ret) {
		kobject_put(k);
		shrinker_free(s);
		return ret;
	}
	shrinker_register(s);
	refill_after = jiffies;
	WRITE_ONCE(pool_ready, true);
	schedule_delayed_work(&pool_work, msecs_to_jiffies(MI_POOL_DELAY_MS));
	pr_info("mi_mempool: native bounded page reserve ready\n");
	return 0;
}
late_initcall(mi_mempool_init);
