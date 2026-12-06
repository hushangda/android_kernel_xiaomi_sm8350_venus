// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus native MTMR port. Use bounded short-lived folio references and
 * native eviction, existing cgroup reclaim and slab shrinkers. Never place
 * folios on a second LRU, change mapcount, or reserve private page flags.
 * No exact donor noncompress LRU, kcompressd or private QoS ABI is claimed.
 */
#include <linux/cred.h>
#include <linux/gfp.h>
#include <linux/hash.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/memcontrol.h>
#include <linux/mi_mtmr.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/pagemap.h>
#include <linux/pid.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/shrinker.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/swap.h>
#include <linux/sysfs.h>
#include <linux/uidgid.h>
#include <linux/vmstat.h>
#include <linux/workqueue.h>
#include "internal.h"

#define MTMR_BITS 9
#define MTMR_SLOTS (1U << MTMR_BITS)
#define MTMR_PIN_LIMIT 1024
#define MTMR_SCENE_MS 3000
#define MTMR_PERIOD_MS 500
#define MTMR_PRESSURE_PAGES (SZ_256M >> PAGE_SHIFT)
#define MTMR_SWAP_MIN (SZ_64M >> PAGE_SHIFT)
#define MTMR_RECLAIM_BATCH 128
#define MTMR_PRESSURE_PERIOD (10 * HZ)

enum mtmr_feature {
	F_RA, F_NOMAP, F_NONCOMP, F_CS, F_DR, F_KCOMP, F_KSLAB, F_VIP, F_DFX, F_NR,
};

struct mtmr_candidate {
	struct folio *folio;
	unsigned long since;
	unsigned int pages;
	enum mi_mtmr_kind kind;
	bool accessed;
};
struct mtmr_class {
	unsigned long pages;
	u64 added, scanned, reclaimed, dropped, collisions;
};
struct mtmr_scene {
	struct pid *pid;
	unsigned long expires;
};
struct mtmr_vip {
	struct pid *pid;
	kuid_t uid;
	unsigned long expires;
	bool valid, uid_only;
};

static struct mtmr_candidate candidates[MTMR_SLOTS];
static struct mtmr_class classes[MI_MTMR_KINDS];
static struct mtmr_scene scenes[3];
static struct mtmr_vip vips[4];
static DEFINE_SPINLOCK(mtmr_lock);
static DEFINE_MUTEX(config_lock);
static bool features[F_NR], ready;
static unsigned int ra_count = MTMR_SLOTS, ra_age = 500, nc_ratio = 50;
static unsigned long pinned, kcomp_scene, kslab_scene, next_pressure;
static unsigned int nr_candidates;
static unsigned int sample_count, sample_huge, recent_count, recent_huge;
static atomic64_t zram_pages, zram_huge_pages, vip_promotions, file_first_count;
static atomic64_t direct_calls, direct_pages, comp_calls, comp_pages, comp_skips;
static atomic64_t slab_calls, slab_objects, slab_ns;
static void mtmr_worker(struct work_struct *work);
static DECLARE_DELAYED_WORK(mtmr_work, mtmr_worker);

static bool kind_enabled(enum mi_mtmr_kind kind)
{
	return READ_ONCE(features[kind == MI_MTMR_RA ? F_RA : F_NOMAP]);
}

void mi_mtmr_track(struct folio *folio, enum mi_mtmr_kind kind)
{
	unsigned int slot, pages;
	unsigned long flags;
	struct mtmr_candidate *c;
	struct mtmr_class *s;

	/*
	 * The last PTE of a driver allocation also goes through rmap.
	 * Only file-cache folios can be evicted by scan_candidates().
	 */
	if (!READ_ONCE(ready) || !kind_enabled(kind) || folio_test_anon(folio) ||
	    folio_test_swapbacked(folio) || folio_test_dirty(folio) ||
	    folio_test_writeback(folio) || folio_test_unevictable(folio) ||
	    folio_mapped(folio) || !folio_mapping(folio))
		return;
	pages = folio_nr_pages(folio);
	if (!pages || pages > 16)
		return;
	slot = hash_ptr(folio, MTMR_BITS);
	spin_lock_irqsave(&mtmr_lock, flags);
	c = &candidates[slot];
	s = &classes[kind];
	if (!kind_enabled(kind))
		goto out;
	if (c->folio) {
		if (c->folio != folio)
			s->collisions++;
		goto out;
	}
	if (pinned + pages > MTMR_PIN_LIMIT ||
	    (kind == MI_MTMR_RA && s->pages + pages > ra_count))
		goto out;

	/* The readahead or rmap caller already owns a live reference. */
	folio_get(folio);
	*c = (struct mtmr_candidate) {
		.folio = folio, .since = jiffies, .pages = pages, .kind = kind,
	};
	s->pages += pages;
	s->added += pages;
	pinned += pages;
	nr_candidates++;
out:
	spin_unlock_irqrestore(&mtmr_lock, flags);
}

static bool live_scene_locked(unsigned int i)
{
	return scenes[i].pid && time_before(jiffies, scenes[i].expires);
}

static bool vip_current_locked(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(vips); i++) {
		struct mtmr_vip *v = &vips[i];

		if (!v->valid || (!v->uid_only && time_after_eq(jiffies, v->expires)))
			continue;
		if (uid_eq(current_uid(), v->uid) &&
		    (v->uid_only || v->pid == task_tgid(current)))
			return true;
	}
	return false;
}

void mi_mtmr_access(struct folio *folio, bool classic_lru)
{
	struct mtmr_candidate *c;
	unsigned long flags;
	bool promote = false;

	if (!READ_ONCE(ready) || folio_test_anon(folio) ||
	    folio_test_swapbacked(folio) || !folio_mapping(folio) ||
	    (!kind_enabled(MI_MTMR_RA) && !kind_enabled(MI_MTMR_NOMAP) &&
	     !READ_ONCE(features[F_VIP])))
		return;
	spin_lock_irqsave(&mtmr_lock, flags);
	c = &candidates[hash_ptr(folio, MTMR_BITS)];
	if (c->folio == folio)
		c->accessed = true;
	if (classic_lru && features[F_VIP] && !folio_test_active(folio) &&
	    !folio_test_unevictable(folio) && !folio_test_referenced(folio))
		promote = vip_current_locked();
	spin_unlock_irqrestore(&mtmr_lock, flags);

	/* The ordinary folio_mark_accessed path performs the activation and
	 * native LRU accounting. We only supply its reference hint. */
	if (promote) {
		folio_set_referenced(folio);
		atomic64_add(folio_nr_pages(folio), &vip_promotions);
	}
}

bool mi_mtmr_scene_file_first(void)
{
	unsigned long flags;
	unsigned int i;
	bool match = false;

	if (!READ_ONCE(ready) || !READ_ONCE(features[F_CS]) ||
	    !READ_ONCE(features[F_DR]))
		return false;
	spin_lock_irqsave(&mtmr_lock, flags);
	for (i = 0; i < ARRAY_SIZE(scenes); i++)
		if (live_scene_locked(i) && scenes[i].pid == task_tgid(current)) {
			match = true;
			break;
		}
	spin_unlock_irqrestore(&mtmr_lock, flags);
	if (match)
		atomic64_inc(&file_first_count);
	return match;
}

void mi_mtmr_direct_reclaim_done(unsigned long pages)
{
	if (READ_ONCE(features[F_DFX])) {
		atomic64_inc(&direct_calls);
		atomic64_add(pages, &direct_pages);
	}
}

void mi_mtmr_zram_sample(bool huge)
{
	unsigned long flags;

	if (!READ_ONCE(features[F_NONCOMP]))
		return;
	atomic64_inc(&zram_pages);
	if (huge)
		atomic64_inc(&zram_huge_pages);
	spin_lock_irqsave(&mtmr_lock, flags);
	sample_count++;
	sample_huge += huge;
	if (sample_count == 128) {
		recent_count = sample_count;
		recent_huge = sample_huge;
		sample_count = sample_huge = 0;
	}
	spin_unlock_irqrestore(&mtmr_lock, flags);
}

/*
 * Detach under the private lock, operate on the reference outside it.
 * An explicit request may evict only clean, unused file-cache folios.
 * Normal expiry just drops the pin unless memory is under pressure.
 */
static unsigned long scan_candidates(int kind, unsigned long limit,
				    bool force, bool release_only,
				    unsigned long *objects)
{
	unsigned int i;
	unsigned long freed = 0, scanned = 0, flags;

	for (i = 0; i < MTMR_SLOTS && scanned < limit; i++) {
		struct mtmr_candidate c;
		struct mtmr_class *s;
		struct address_space *mapping;
		bool evict;
		long n = 0;

		spin_lock_irqsave(&mtmr_lock, flags);
		if (!nr_candidates) {
			spin_unlock_irqrestore(&mtmr_lock, flags);
			break;
		}
		c = candidates[i];
		if (!c.folio || (kind >= 0 && c.kind != kind) ||
		    (!force && !release_only && kind_enabled(c.kind) &&
		     !c.accessed && time_before(jiffies, c.since +
				msecs_to_jiffies(c.kind == MI_MTMR_RA ? ra_age : 500)))) {
			spin_unlock_irqrestore(&mtmr_lock, flags);
			continue;
		}
		candidates[i].folio = NULL;
		nr_candidates--;
		s = &classes[c.kind];
		s->pages -= c.pages;
		pinned -= c.pages;
		s->scanned += c.pages;
		spin_unlock_irqrestore(&mtmr_lock, flags);

		evict = !release_only && !c.accessed && kind_enabled(c.kind) &&
			(force || si_mem_available() < MTMR_PRESSURE_PAGES);
		if (evict && folio_trylock(c.folio)) {
			mapping = folio_mapping(c.folio);
			if (mapping && !folio_test_anon(c.folio) &&
			    !folio_test_swapbacked(c.folio) &&
			    !folio_test_active(c.folio) &&
			    !folio_test_referenced(c.folio) &&
			    !folio_test_dirty(c.folio) &&
			    !folio_test_writeback(c.folio) && !folio_mapped(c.folio))
				n = mapping_evict_folio(mapping, c.folio);
			folio_unlock(c.folio);
		}
		folio_put(c.folio);
		/* The shrinker budgets objects, explicit reclaim budgets pages. */
		scanned += release_only ? 1 : c.pages;
		(*objects)++;
		spin_lock_irqsave(&mtmr_lock, flags);
		if (n > 0) {
			s->reclaimed += n;
			freed += n;
		} else {
			s->dropped += c.pages;
		}
		spin_unlock_irqrestore(&mtmr_lock, flags);
	}
	return freed;
}

static unsigned long tracking_count(struct shrinker *s, struct shrink_control *sc)
{
	unsigned int n;
	unsigned long flags;

	spin_lock_irqsave(&mtmr_lock, flags);
	n = nr_candidates;
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return n;
}

static unsigned long tracking_scan(struct shrinker *s, struct shrink_control *sc)
{
	unsigned long objects = 0;

	/* Shrinker units are tracking objects released, not claimed free pages. */
	scan_candidates(-1, sc->nr_to_scan, true, true, &objects);
	sc->nr_scanned = objects;
	return objects ?: SHRINK_STOP;
}

static bool scene_busy(bool compress)
{
	unsigned int i;
	unsigned long flags;
	bool busy;

	spin_lock_irqsave(&mtmr_lock, flags);
	busy = time_before(jiffies, (compress ? READ_ONCE(kcomp_scene) : READ_ONCE(kslab_scene)));
	for (i = 0; i < ARRAY_SIZE(scenes); i++)
		busy |= live_scene_locked(i);
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return busy;
}

static bool bad_compression(void)
{
	unsigned long flags;
	bool bad;

	spin_lock_irqsave(&mtmr_lock, flags);
	bad = features[F_NONCOMP] && recent_count &&
		recent_huge * 100 >= nc_ratio * recent_count;
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return bad;
}

static void mtmr_worker(struct work_struct *work)
{
	unsigned long objects = 0, n;
	u64 start;
	int nid;
	unsigned int i;
	bool active = false;

	scan_candidates(-1, MTMR_PIN_LIMIT, false, false, &objects);
	if (time_after_eq(jiffies, next_pressure) &&
	    si_mem_available() < MTMR_PRESSURE_PAGES) {
		next_pressure = jiffies + MTMR_PRESSURE_PERIOD;
		if (READ_ONCE(features[F_KSLAB]) && !scene_busy(false) &&
		    global_node_page_state_pages(NR_SLAB_RECLAIMABLE_B) >
							(SZ_64M >> PAGE_SHIFT)) {
			start = ktime_get_ns();
			n = 0;
			for_each_node_state(nid, N_MEMORY)
				n += shrink_slab(GFP_KERNEL, nid, root_mem_cgroup, 8);
			atomic64_inc(&slab_calls);
			atomic64_add(n, &slab_objects);
			atomic64_add(ktime_get_ns() - start, &slab_ns);
		}
		if (READ_ONCE(features[F_KCOMP])) {
			if (!scene_busy(true) && !bad_compression() &&
			    get_nr_swap_pages() > MTMR_SWAP_MIN &&
			    si_mem_available() < MTMR_PRESSURE_PAGES) {
				/* Native scoped reclaim, only inactive anon, no OOM
				 * escalation. A requested page count, not a claim
				 * of a hard cap on native scanning work. */
				n = xiaomi_reclaim_memcg(root_mem_cgroup,
						MTMR_RECLAIM_BATCH,
						XIAOMI_RECLAIM_INACTIVE_ANON);
				atomic64_inc(&comp_calls);
				atomic64_add(n, &comp_pages);
			} else {
				atomic64_inc(&comp_skips);
			}
		}
	}
	for (i = 0; i < F_NR; i++)
		active |= READ_ONCE(features[i]);
	if (active || READ_ONCE(pinned))
		schedule_delayed_work(&mtmr_work,
			msecs_to_jiffies(READ_ONCE(pinned) ? MTMR_PERIOD_MS : 2000));
}

struct feature_attr {
	struct kobj_attribute attr;
	enum mtmr_feature id;
};
static ssize_t feature_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct feature_attr *f = container_of(a, struct feature_attr, attr);

	return sysfs_emit(buf, "%u\n", READ_ONCE(features[f->id]));
}
static ssize_t feature_store(struct kobject *k, struct kobj_attribute *a,
			    const char *buf, size_t n)
{
	struct feature_attr *f = container_of(a, struct feature_attr, attr);
	bool v;
	unsigned long objects = 0;
	int ret = kstrtobool(buf, &v);

	if (ret)
		return ret;
	mutex_lock(&config_lock);
	WRITE_ONCE(features[f->id], v);
	if (!v && (f->id == F_RA || f->id == F_NOMAP))
		scan_candidates(f->id == F_RA ? MI_MTMR_RA : MI_MTMR_NOMAP,
				MTMR_PIN_LIMIT, true, true, &objects);
	if (v)
		mod_delayed_work(system_wq, &mtmr_work, 0);
	mutex_unlock(&config_lock);
	return n;
}
#define FEATURE(name, id_) \
static struct feature_attr name##_attr = { \
	.attr = __ATTR(name.enable, 0644, feature_show, feature_store), .id = id_ }
FEATURE(readahead, F_RA);
FEATURE(nomap, F_NOMAP);
FEATURE(noncompress, F_NONCOMP);
FEATURE(cs, F_CS);
FEATURE(dr, F_DR);
FEATURE(kcompressd, F_KCOMP);
FEATURE(kshrinkslabd, F_KSLAB);
FEATURE(vippagecache, F_VIP);
FEATURE(dfx, F_DFX);

#define RANGE_ATTR(name, var, minv, maxv) \
static ssize_t name##_show(struct kobject *k, struct kobj_attribute *a, char *buf) \
{ return sysfs_emit(buf, "%u\n", READ_ONCE(var)); } \
static ssize_t name##_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t n) \
{ unsigned int v; int ret = kstrtouint(buf, 0, &v); \
  if (ret) return ret; if (v < minv || v > maxv) return -ERANGE; \
  WRITE_ONCE(var, v); return n; } \
static struct kobj_attribute name##_attr = __ATTR_RW(name)
RANGE_ATTR(count, ra_count, 1, MTMR_PIN_LIMIT);
RANGE_ATTR(age_ms, ra_age, 100, 5000);
RANGE_ATTR(ratio, nc_ratio, 1, 100);

static ssize_t class_stats(char *buf, unsigned int kind)
{
	struct mtmr_class s;
	unsigned long flags;

	spin_lock_irqsave(&mtmr_lock, flags);
	s = classes[kind];
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return sysfs_emit(buf, "pages: %lu\nadded: %llu\ntotal_nr_to_scan: %llu\n"
			  "total_reclaimed: %llu\nreleased: %llu\ncollisions: %llu\n",
			  s.pages, s.added, s.scanned, s.reclaimed, s.dropped, s.collisions);
}

#define CLASS_ATTR(prefix, node, kind) \
static ssize_t prefix##_pages_show(struct kobject *k, struct kobj_attribute *a, char *buf) \
{ return sysfs_emit(buf, "%lu\n", READ_ONCE(classes[kind].pages)); } \
static ssize_t prefix##_stats_show(struct kobject *k, struct kobj_attribute *a, char *buf) \
{ return class_stats(buf, kind); } \
static ssize_t prefix##_reclaim_show(struct kobject *k, struct kobj_attribute *a, char *buf) \
{ return sysfs_emit(buf, "%llu\n", READ_ONCE(classes[kind].reclaimed)); } \
static ssize_t prefix##_reclaim_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t n) \
{ unsigned int v; unsigned long objects = 0; int ret = kstrtouint(buf, 0, &v); \
  if (ret) return ret; if (v > MTMR_PIN_LIMIT) return -ERANGE; \
  if (v && !kind_enabled(kind)) return -EOPNOTSUPP; \
  scan_candidates(kind, v, true, false, &objects); return n; } \
static struct kobj_attribute prefix##_pages_attr = __ATTR(node, 0444, prefix##_pages_show, NULL); \
static struct kobj_attribute prefix##_stats_attr = __ATTR(stats, 0444, prefix##_stats_show, NULL); \
static struct kobj_attribute prefix##_reclaim_attr = __ATTR(reclaim, 0644, prefix##_reclaim_show, prefix##_reclaim_store)
CLASS_ATTR(ra, pages, MI_MTMR_RA);
CLASS_ATTR(nomap, cnt, MI_MTMR_NOMAP);

static ssize_t nc_pages_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%llu\n", mi_mtmr_zram_resident_huge());
}
static ssize_t nc_stats_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned long flags;
	unsigned int count, huge;

	spin_lock_irqsave(&mtmr_lock, flags);
	count = recent_count;
	huge = recent_huge;
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return sysfs_emit(buf, "zram_write_samples: %lld\nincompressible_writes: %lld\n"
			  "last_window_samples: %u\nlast_window_incompressible: %u\n",
			  atomic64_read(&zram_pages), atomic64_read(&zram_huge_pages),
			  count, huge);
}
static struct kobj_attribute nc_pages_attr = __ATTR(pages, 0444, nc_pages_show, NULL);
static struct kobj_attribute nc_stats_attr = __ATTR(stats, 0444, nc_stats_show, NULL);

struct scene_attr {
	struct kobj_attribute attr;
	unsigned int id;
};
static ssize_t scene_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct scene_attr *f = container_of(a, struct scene_attr, attr);
	unsigned long flags;
	int nr;

	spin_lock_irqsave(&mtmr_lock, flags);
	nr = live_scene_locked(f->id) ? pid_nr(scenes[f->id].pid) : 0;
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return sysfs_emit(buf, "%d\n", nr);
}
static ssize_t scene_store(struct kobject *k, struct kobj_attribute *a,
			  const char *buf, size_t n)
{
	struct scene_attr *f = container_of(a, struct scene_attr, attr);
	struct pid *pid = NULL, *old;
	unsigned long flags;
	int nr, ret = kstrtoint(buf, 0, &nr);

	if (ret || nr < 0)
		return -EINVAL;
	if (nr) {
		pid = find_get_pid(nr);
		if (!pid)
			return -ESRCH;
	}
	spin_lock_irqsave(&mtmr_lock, flags);
	old = scenes[f->id].pid;
	scenes[f->id].pid = pid;
	scenes[f->id].expires = jiffies + msecs_to_jiffies(MTMR_SCENE_MS);
	spin_unlock_irqrestore(&mtmr_lock, flags);
	put_pid(old);
	return n;
}
#define SCENE(name, id_) \
static struct scene_attr name##_attr = { .attr = __ATTR(name, 0644, scene_show, scene_store), .id = id_ }
SCENE(app_start_pid, 0);
SCENE(controlcenter_pid, 1);
SCENE(notification_pid, 2);

#define WORK_SCENE(prefix, var) \
static ssize_t prefix##_show(struct kobject *k, struct kobj_attribute *a, char *buf) \
{ return sysfs_emit(buf, "%u\n", time_before(jiffies, READ_ONCE(var))); } \
static ssize_t prefix##_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t n) \
{ bool v; int ret = kstrtobool(buf, &v); if (ret) return ret; \
  WRITE_ONCE(var, v ? jiffies + msecs_to_jiffies(MTMR_SCENE_MS) : jiffies); return n; } \
static struct kobj_attribute prefix##_attr = __ATTR(app_launch_scenario, 0644, prefix##_show, prefix##_store)
WORK_SCENE(kc_scene, kcomp_scene);
WORK_SCENE(ks_scene, kslab_scene);

static ssize_t top_pid_uid_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned long flags;
	unsigned int i, len = 0;

	spin_lock_irqsave(&mtmr_lock, flags);
	for (i = 0; i < ARRAY_SIZE(vips); i++)
		if (vips[i].valid && (vips[i].uid_only || time_before(jiffies, vips[i].expires)))
			len += sysfs_emit_at(buf, len, "%u %d %u\n", i,
					    pid_nr(vips[i].pid), __kuid_val(vips[i].uid));
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return len;
}
static ssize_t top_pid_uid_store(struct kobject *k, struct kobj_attribute *a,
				 const char *buf, size_t n)
{
	unsigned int type, uid;
	int nr;
	struct pid *pid = NULL, *old;
	kuid_t kuid;
	unsigned long flags;
	bool live = false;
	char extra;

	if (sscanf(buf, "%u %d %u %c", &type, &nr, &uid, &extra) != 3 ||
	    type >= ARRAY_SIZE(vips) || nr < 0)
		return -EINVAL;
	kuid = make_kuid(&init_user_ns, uid);
	if (!uid_valid(kuid))
		return -EINVAL;
	if (nr) {
		struct task_struct *task;

		pid = find_get_pid(nr);
		if (!pid)
			return -ESRCH;
		rcu_read_lock();
		task = pid_task(pid, PIDTYPE_TGID);
		live = task && uid_eq(task_uid(task), kuid);
		rcu_read_unlock();
		if (!live) {
			put_pid(pid);
			return -ESRCH;
		}
	} else if (uid && type != 2) {
		return -EINVAL;
	}
	spin_lock_irqsave(&mtmr_lock, flags);
	old = vips[type].pid;
	vips[type] = (struct mtmr_vip) {
		.pid = pid, .uid = kuid, .expires = jiffies + 60 * HZ,
		.valid = nr || uid, .uid_only = !nr && uid && type == 2,
	};
	spin_unlock_irqrestore(&mtmr_lock, flags);
	put_pid(old);
	return n;
}
static struct kobj_attribute top_pid_uid_attr = __ATTR_RW(top_pid_uid);

static ssize_t kc_stats_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "native_anon_reclaim_calls: %lld\nreclaimed_pages: %lld\nskips: %lld\n",
			  atomic64_read(&comp_calls), atomic64_read(&comp_pages), atomic64_read(&comp_skips));
}
static ssize_t ks_stats_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "native_slab_calls: %lld\nreclaimed_objects: %lld\nruntime_us: %llu\n",
			  atomic64_read(&slab_calls), atomic64_read(&slab_objects),
			  div_u64(atomic64_read(&slab_ns), NSEC_PER_USEC));
}
static struct kobj_attribute kc_stats_attr = __ATTR(stats, 0444, kc_stats_show, NULL);
static struct kobj_attribute ks_stats_attr = __ATTR(stats, 0444, ks_stats_show, NULL);

static ssize_t dfx_exp_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct mtmr_class ra, nomap;
	unsigned long flags;

	spin_lock_irqsave(&mtmr_lock, flags);
	ra = classes[MI_MTMR_RA]; nomap = classes[MI_MTMR_NOMAP];
	spin_unlock_irqrestore(&mtmr_lock, flags);
	return sysfs_emit(buf, "ExtNomapNum: %llu\nExtNomapReclaimed: %llu\n"
			  "RaReclaimedPages: %llu\nDirectReclaimCalls: %lld\n"
			  "DirectReclaimPages: %lld\nSceneFileFirst: %lld\n"
			  "VipPromotedPages: %lld\nZramIncompressibleWrites: %lld\n"
			  "KcompressdReclaimedPages: %lld\nShrinkslabdObjNum: %lld (objects)\n",
			  nomap.added, nomap.reclaimed, ra.reclaimed,
			  atomic64_read(&direct_calls), atomic64_read(&direct_pages),
			  atomic64_read(&file_first_count), atomic64_read(&vip_promotions),
			  atomic64_read(&zram_huge_pages), atomic64_read(&comp_pages),
			  atomic64_read(&slab_objects));
}
static ssize_t dfx_fault_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned long events[NR_VM_EVENT_ITEMS];

	all_vm_events(events);
	return sysfs_emit(buf, "PGFAULT_since_boot: %lu\nPGMAJFAULT_since_boot: %lu\n"
			  "PSWPIN_since_boot: %lu\nPSWPOUT_since_boot: %lu\n",
			  events[PGFAULT], events[PGMAJFAULT], events[PSWPIN], events[PSWPOUT]);
}
static ssize_t dfx_reset_store(struct kobject *k, struct kobj_attribute *a,
			       const char *buf, size_t n)
{
	unsigned long flags;
	unsigned int i, val;
	int ret = kstrtouint(buf, 0, &val);

	if (ret || val != 1)
		return -EINVAL;
	spin_lock_irqsave(&mtmr_lock, flags);
	for (i = 0; i < MI_MTMR_KINDS; i++) {
		unsigned long pages = classes[i].pages;
		memset(&classes[i], 0, sizeof(classes[i]));
		classes[i].pages = pages;
	}
	spin_unlock_irqrestore(&mtmr_lock, flags);
	atomic64_set(&direct_calls, 0); atomic64_set(&direct_pages, 0);
	atomic64_set(&file_first_count, 0); atomic64_set(&vip_promotions, 0);
	atomic64_set(&zram_pages, 0); atomic64_set(&zram_huge_pages, 0);
	atomic64_set(&comp_calls, 0); atomic64_set(&comp_pages, 0); atomic64_set(&comp_skips, 0);
	atomic64_set(&slab_calls, 0); atomic64_set(&slab_objects, 0); atomic64_set(&slab_ns, 0);
	return n;
}
static struct kobj_attribute dfx_exp_attr = __ATTR_RO(dfx_exp);
static struct kobj_attribute dfx_fault_attr = __ATTR_RO(dfx_fault);
static struct kobj_attribute dfx_reset_attr = __ATTR(dfx_exp.reset, 0220, NULL, dfx_reset_store);

static struct attribute *root_attrs[] = {
	&readahead_attr.attr.attr, &nomap_attr.attr.attr, &noncompress_attr.attr.attr,
	&cs_attr.attr.attr, &dr_attr.attr.attr, &kcompressd_attr.attr.attr,
	&kshrinkslabd_attr.attr.attr, &vippagecache_attr.attr.attr, &dfx_attr.attr.attr, NULL,
};
static struct attribute *ra_attrs[] = {
	&ra_pages_attr.attr, &ra_reclaim_attr.attr, &ra_stats_attr.attr,
	&count_attr.attr, &age_ms_attr.attr, NULL,
};
static struct attribute *nomap_attrs[] = {
	&nomap_pages_attr.attr, &nomap_reclaim_attr.attr, &nomap_stats_attr.attr, NULL,
};
static struct attribute *nc_attrs[] = { &nc_pages_attr.attr, &nc_stats_attr.attr, &ratio_attr.attr, NULL };
static struct attribute *cs_attrs[] = {
	&app_start_pid_attr.attr.attr, &controlcenter_pid_attr.attr.attr,
	&notification_pid_attr.attr.attr, NULL,
};
static struct attribute *kc_attrs[] = { &kc_scene_attr.attr, &kc_stats_attr.attr, NULL };
static struct attribute *ks_attrs[] = { &ks_scene_attr.attr, &ks_stats_attr.attr, NULL };
static struct attribute *vip_attrs[] = { &top_pid_uid_attr.attr, NULL };
static struct attribute *dfx_attrs[] = { &dfx_exp_attr.attr, &dfx_fault_attr.attr, &dfx_reset_attr.attr, NULL };
#define GROUP(var, name_, attrs_) \
static const struct attribute_group var = { .name = name_, .attrs = attrs_ }
GROUP(root_group, NULL, root_attrs);
GROUP(ra_group, "readahead", ra_attrs);
GROUP(nomap_group, "nomap", nomap_attrs);
GROUP(nc_group, "noncompress", nc_attrs);
GROUP(cs_group, "cs", cs_attrs);
GROUP(kc_group, "kcompressd", kc_attrs);
GROUP(ks_group, "kshrinkslabd", ks_attrs);
GROUP(vip_group, "vippagecache", vip_attrs);
GROUP(dfx_group, "dfx", dfx_attrs);
static const struct attribute_group *mtmr_groups[] = {
	&root_group, &ra_group, &nomap_group, &nc_group, &cs_group,
	&kc_group, &ks_group, &vip_group, &dfx_group, NULL,
};

static int __init mi_mtmr_init(void)
{
	struct kobject *k;
	struct shrinker *s;
	int ret;

	k = kobject_create_and_add("mi_mtmr", kernel_kobj);
	if (!k)
		return -ENOMEM;
	s = shrinker_alloc(0, "mi_mtmr_candidates");
	if (!s) {
		kobject_put(k);
		return -ENOMEM;
	}
	s->count_objects = tracking_count;
	s->scan_objects = tracking_scan;
	s->seeks = DEFAULT_SEEKS;
	next_pressure = kcomp_scene = kslab_scene = jiffies;
	shrinker_register(s);
	ret = sysfs_create_groups(k, mtmr_groups);
	if (ret) {
		shrinker_free(s);
		kobject_put(k);
		return ret;
	}
	WRITE_ONCE(ready, true);
	return 0;
}
late_initcall(mi_mtmr_init);
