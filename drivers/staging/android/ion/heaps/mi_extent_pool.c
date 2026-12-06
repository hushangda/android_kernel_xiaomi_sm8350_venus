// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus native DMA extent reserve. Preallocate clean, ordinary high-order
 * pages for system heap only, return via the normal allocator on pressure.
 * Never recycle buffers containing data from a previous DMA client.
 * Units: target MiB, dwork_delay ms. The donor tuning is unavailable.
 */
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/mutex.h>
#include <linux/shrinker.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/vmstat.h>
#include <linux/workqueue.h>
#include "mi_extent_pool.h"

#define EXTENT_CLASSES 2
#define EXTENT_MAX_MB 32
#define EXTENT_MIN_AVAIL_PAGES (SZ_256M >> PAGE_SHIFT)
#define EXTENT_REFILL_GFP ((GFP_HIGHUSER | __GFP_ZERO | __GFP_NOWARN | \
			   __GFP_NORETRY | __GFP_NOMEMALLOC) & ~__GFP_RECLAIM)

struct extent_class {
	struct list_head list;
	unsigned int order, count;
	u64 fills, hits, misses, drained, alloc_fail;
};

static struct extent_class pools[EXTENT_CLASSES] = {
	{ .order = 16 - PAGE_SHIFT }, { .order = 21 - PAGE_SHIFT },
};
static DEFINE_SPINLOCK(extent_lock);
static DEFINE_MUTEX(extent_config);
static bool ready, enabled;
static unsigned int target = 8, delay_ms = 1000;
static unsigned long nr_pages, pressure_until;
static void refill_worker(struct work_struct *work);
static DECLARE_DELAYED_WORK(refill_work, refill_worker);

static unsigned int target_blocks(unsigned int i)
{
	/* Equal byte budgets for the 64 KiB and 2 MiB reserves. */
	unsigned long bytes = (unsigned long)target * SZ_1M;

	return (bytes >> 1) >> (PAGE_SHIFT + pools[i].order);
}

static struct page *pop_locked(unsigned int i)
{
	struct extent_class *p = &pools[i];
	struct page *page;

	if (!p->count)
		return NULL;
	page = list_first_entry(&p->list, struct page, lru);
	list_del_init(&page->lru);
	p->count--;
	nr_pages -= 1UL << p->order;
	mod_node_page_state(page_pgdat(page), NR_KERNEL_MISC_RECLAIMABLE, -(1L << p->order));
	return page;
}

static unsigned long drain(unsigned long limit, bool trim)
{
	unsigned long freed = 0, flags;
	struct page *page;
	int i;

	while (freed < limit) {
		page = NULL;
		spin_lock_irqsave(&extent_lock, flags);
		for (i = EXTENT_CLASSES - 1; i >= 0; i--) {
			if (trim && enabled && pools[i].count <= target_blocks(i))
				continue;
			page = pop_locked(i);
			if (page) {
				pools[i].drained++;
				if (!trim)
					pressure_until = jiffies + 5 * HZ;
				break;
			}
		}
		spin_unlock_irqrestore(&extent_lock, flags);
		if (!page)
			break;
		__free_pages(page, pools[i].order);
		freed += 1UL << pools[i].order;
	}
	return freed;
}

static unsigned long pool_count(struct shrinker *s, struct shrink_control *sc)
{
	return READ_ONCE(nr_pages);
}

static unsigned long pool_scan(struct shrinker *s, struct shrink_control *sc)
{
	unsigned long n = drain(sc->nr_to_scan, false);

	/* A concurrent allocation or reclaim may have emptied the reserve. */
	if (!n)
		return SHRINK_STOP;
	sc->nr_scanned = n;
	return n;
}

static void refill_worker(struct work_struct *work)
{
	unsigned int i, n;
	unsigned long flags;
	bool want;
	struct page *page;

	if (!READ_ONCE(enabled))
		return;
	drain(ULONG_MAX, true);
	if (si_mem_available() < EXTENT_MIN_AVAIL_PAGES) {
		drain(ULONG_MAX, false);
		goto again;
	}
	for (i = 0; i < EXTENT_CLASSES; i++) {
		struct extent_class *p = &pools[i];

		for (n = 0; n < 16; n++) {
			spin_lock_irqsave(&extent_lock, flags);
			want = enabled && time_after_eq(jiffies, pressure_until) &&
				p->count < target_blocks(i);
			spin_unlock_irqrestore(&extent_lock, flags);
			if (!want || si_mem_available() < EXTENT_MIN_AVAIL_PAGES)
				break;
			page = alloc_pages(EXTENT_REFILL_GFP | (p->order == 9 ? __GFP_COMP : 0), p->order);
			spin_lock_irqsave(&extent_lock, flags);
			if (!page) {
				p->alloc_fail++;
				spin_unlock_irqrestore(&extent_lock, flags);
				break;
			}
			want = enabled && time_after_eq(jiffies, pressure_until) &&
				p->count < target_blocks(i);
			if (want) {
				list_add_tail(&page->lru, &p->list);
				p->count++;
				p->fills++;
				nr_pages += 1UL << p->order;
				mod_node_page_state(page_pgdat(page), NR_KERNEL_MISC_RECLAIMABLE, 1L << p->order);
			}
			spin_unlock_irqrestore(&extent_lock, flags);
			if (!want)
				__free_pages(page, p->order);
		}
	}
again:
	if (READ_ONCE(enabled))
		schedule_delayed_work(&refill_work, msecs_to_jiffies(READ_ONCE(delay_ms)));
}

struct page *mi_extent_take(unsigned int order)
{
	struct page *page = NULL;
	unsigned long flags;
	unsigned int i;

	if (!READ_ONCE(ready) || !READ_ONCE(enabled))
		return NULL;
	spin_lock_irqsave(&extent_lock, flags);
	if (!enabled)
		goto out;
	for (i = 0; i < EXTENT_CLASSES; i++) {
		if (pools[i].order != order)
			continue;
		page = pop_locked(i);
		if (page)
			pools[i].hits++;
		else
			pools[i].misses++;
		break;
	}
out:
	spin_unlock_irqrestore(&extent_lock, flags);
	/* Page was zeroed at allocation and never exposed to any client. */
	return page;
}

static ssize_t enable_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(enabled));
}

static ssize_t enable_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t n)
{
	bool v;
	unsigned long flags;
	int ret = kstrtobool(buf, &v);

	if (ret)
		return ret;
	mutex_lock(&extent_config);
	spin_lock_irqsave(&extent_lock, flags);
	WRITE_ONCE(enabled, v);
	spin_unlock_irqrestore(&extent_lock, flags);
	if (v)
		mod_delayed_work(system_wq, &refill_work, 0);
	else {
		cancel_delayed_work_sync(&refill_work);
		drain(ULONG_MAX, true);
	}
	mutex_unlock(&extent_config);
	return n;
}

static ssize_t target_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(target));
}
static ssize_t target_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t n)
{
	unsigned int v;
	unsigned long flags;
	int ret = kstrtouint(buf, 0, &v);

	if (ret)
		return ret;
	if (v > EXTENT_MAX_MB)
		return -ERANGE;
	mutex_lock(&extent_config);
	spin_lock_irqsave(&extent_lock, flags);
	WRITE_ONCE(target, v);
	spin_unlock_irqrestore(&extent_lock, flags);
	drain(ULONG_MAX, true);
	if (enabled)
		mod_delayed_work(system_wq, &refill_work, 0);
	mutex_unlock(&extent_config);
	return n;
}

static ssize_t dwork_delay_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(delay_ms));
}
static ssize_t dwork_delay_store(struct kobject *k, struct kobj_attribute *a,
				const char *buf, size_t n)
{
	unsigned int v;
	int ret = kstrtouint(buf, 0, &v);

	if (ret)
		return ret;
	if (v < 100 || v > 60000)
		return -ERANGE;
	WRITE_ONCE(delay_ms, v);
	return n;
}

static ssize_t stat_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned long flags;
	unsigned int i;
	ssize_t n;

	spin_lock_irqsave(&extent_lock, flags);
	n = sysfs_emit(buf, "total_page_num: %lu\ntarget_mb: %u\n", nr_pages, target);
	for (i = 0; i < EXTENT_CLASSES; i++) {
		struct extent_class *p = &pools[i];

		n += sysfs_emit_at(buf, n,
			"order-%u: blocks=%u target=%u refill=%llu hit=%llu miss=%llu drain=%llu fail=%llu\n",
			p->order, p->count, target_blocks(i), p->fills, p->hits,
			p->misses, p->drained, p->alloc_fail);
	}
	spin_unlock_irqrestore(&extent_lock, flags);
	return n;
}

static ssize_t status_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return stat_show(k, a, buf);
}

static ssize_t reset_store(struct kobject *k, struct kobj_attribute *a,
			  const char *buf, size_t n)
{
	unsigned long flags;
	unsigned int i, v;
	int ret = kstrtouint(buf, 0, &v);

	if (ret)
		return ret;
	if (v != 1)
		return -EINVAL;
	spin_lock_irqsave(&extent_lock, flags);
	for (i = 0; i < EXTENT_CLASSES; i++) {
		pools[i].fills = pools[i].hits = pools[i].misses = 0;
		pools[i].drained = pools[i].alloc_fail = 0;
	}
	spin_unlock_irqrestore(&extent_lock, flags);
	return n;
}
static struct kobj_attribute enable_attr = __ATTR_RW(enable);
static struct kobj_attribute target_attr = __ATTR_RW(target);
static struct kobj_attribute delay_attr = __ATTR_RW(dwork_delay);
static struct kobj_attribute status_attr = __ATTR_RO(status);
static struct kobj_attribute stat_attr = __ATTR_RO(stat);
static struct kobj_attribute reset_attr = __ATTR_WO(reset);
static struct attribute *extent_attrs[] = {
	&enable_attr.attr, &target_attr.attr, &delay_attr.attr,
	&status_attr.attr, &stat_attr.attr, &reset_attr.attr, NULL,
};
static const struct attribute_group extent_group = { .attrs = extent_attrs };

static int __init mi_extent_init(void)
{
	struct shrinker *s;
	struct kobject *k;
	unsigned int i;
	int ret;

	for (i = 0; i < EXTENT_CLASSES; i++)
		INIT_LIST_HEAD(&pools[i].list);
	s = shrinker_alloc(0, "mi_extent_pool");
	if (!s)
		return -ENOMEM;
	s->count_objects = pool_count;
	s->scan_objects = pool_scan;
	s->seeks = DEFAULT_SEEKS;
	k = kobject_create_and_add("extent_pool", kernel_kobj);
	if (!k) {
		shrinker_free(s);
		return -ENOMEM;
	}
	pressure_until = jiffies;
	shrinker_register(s);
	ret = sysfs_create_group(k, &extent_group);
	if (ret) {
		shrinker_free(s);
		kobject_put(k);
		return ret;
	}
	WRITE_ONCE(ready, true);
	return 0;
}
late_initcall(mi_extent_init);
