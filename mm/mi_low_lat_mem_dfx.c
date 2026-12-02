// SPDX-License-Identifier: GPL-2.0-only
/*
 * Read-only instrumentation of existing allocation paths. Implements
 * the ROM's low_lat_mem DFX scene and latency controls. It does NOT
 * provide the donor's CMA reserve, pre-compaction pool or allocation
 * bypass. Those require a separately verified allocator port.
 */
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/log2.h>
#include <linux/math64.h>
#include <linux/mi_mem_fault_events.h>
#include <linux/mi_mempool.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/uidgid.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/dmabuf.h>

enum llm_kind { LLM_CMA, LLM_DMA, LLM_ORDER0, LLM_ORDER4,
		LLM_ORDER9, LLM_RECLAIM, LLM_KINDS };
#define LLM_SCENES 5
#define LLM_TYPES 2
#define LLM_BUCKETS 12

struct llm_count {
	u64 count, total_ns, max_ns, timeouts;
	u64 bins[LLM_BUCKETS];
};

static DEFINE_SPINLOCK(llm_lock);
static struct llm_count llm_stats[LLM_SCENES][LLM_TYPES][LLM_KINDS];
static bool llm_dfx_enabled;
static unsigned int llm_scene;
static u64 llm_scene_start;
/* Conservative Venus diagnostics defaults, in ms, not donor tuning.
 * Zero disables fault notification for a kind, not measurement.
 */
static unsigned int llm_timeout[LLM_KINDS] = { 500, 500, 100, 200, 500, 100 };
static const char *const llm_kind_names[LLM_KINDS] = {
	"cma_alloc", "dma_alloc", "order0_alloc", "order4_alloc",
	"order9_alloc", "direct_reclaim",
};

/* 0-1, 1-2, 2-4, ..., 512-1024, 1024-INF ms. */
static unsigned int llm_bucket(u64 ns)
{
	u64 ms = div_u64(ns, NSEC_PER_MSEC);

	if (!ms)
		return 0;
	return min_t(unsigned int, ilog2(ms) + 1, LLM_BUCKETS - 1);
}

static void llm_count_add(struct llm_count *s, u64 ns, bool timeout)
{
	s->count++;
	s->total_ns += ns;
	s->max_ns = max(s->max_ns, ns);
	s->bins[llm_bucket(ns)]++;
	if (timeout)
		s->timeouts++;
}

/* Exact scene codes recovered from the reference implementation:
 * 101 fling, 102 unlock, 103 cold start, 104 camera, 105 game;
 * corresponding stop codes are 201..205.
 */
static int llm_scene_command(unsigned int *scene, unsigned int value)
{
	if (value >= 101 && value <= 105) {
		if (*scene && *scene != value)
			return -EBUSY;
		*scene = value;
		return 0;
	}
	if (value >= 201 && value <= 205) {
		if (*scene && *scene != value - 100)
			return -EINVAL;
		*scene = 0;
		return 0;
	}
	return -EINVAL;
}

static void llm_begin(void *unused, u64 *stime)
{
	if (READ_ONCE(llm_dfx_enabled) && READ_ONCE(llm_scene))
		*stime = ktime_get_ns();
}

static void llm_record(u64 start, unsigned int kind, u64 pages)
{
	struct mi_mem_fault_sample sample;
	unsigned long flags;
	unsigned int scene, type, timeout;
	u64 now, ns;
	bool report;

	if (!start || !READ_ONCE(llm_dfx_enabled) || kind >= LLM_KINDS)
		return;
	now = ktime_get_ns();
	if (now < start)
		return;
	ns = now - start;
	type = current->pid == current->tgid ? 0 : 1;
	spin_lock_irqsave(&llm_lock, flags);
	scene = llm_scene;
	/* Ignore operations started in a previous/disabled scene. */
	if (!llm_dfx_enabled || scene < 101 || scene > 105 ||
	    start < llm_scene_start) {
		spin_unlock_irqrestore(&llm_lock, flags);
		return;
	}
	timeout = llm_timeout[kind];
	report = timeout && ns >= (u64)timeout * NSEC_PER_MSEC;
	llm_count_add(&llm_stats[scene - 101][type][kind], ns, report);
	spin_unlock_irqrestore(&llm_lock, flags);
	/* No allocation, blocking or page reservation in the trace callback. */
	if (report && kind != LLM_RECLAIM) {
		sample = (struct mi_mem_fault_sample) {
			.elapsed_ns = ns, .pages = pages, .kind = kind,
			.scene = scene, .tgid = task_tgid_nr(current),
		};
		mi_mem_fault_submit(&sample);
	}
}

static void llm_slow_end(void *unused, gfp_t *mask, unsigned int order,
			 unsigned long alloc_start, u64 start,
			 unsigned long progress, unsigned long reclaimed,
			 int retries)
{
	unsigned int kind;

	/* The stock DFX ABI has exactly these order classes. */
	switch (order) {
	case 0: kind = LLM_ORDER0; break;
	case 4: kind = LLM_ORDER4; break;
	case 9: kind = LLM_ORDER9; break;
	default: return;
	}
	llm_record(start, kind, 1UL << order);
}

static void llm_reclaim_end(void *unused, unsigned int order, u64 start)
{
	llm_record(start, LLM_RECLAIM, 1UL << order);
}

static void llm_cma_begin(void *unused, unsigned long long *start)
{
	llm_begin(unused, start);
}

static void llm_cma_end(void *unused, unsigned long long start,
			unsigned long pages)
{
	llm_record(start, LLM_CMA, pages);
}

static void llm_dma_begin(void *unused, unsigned long long *start)
{
	llm_begin(unused, start);
}

static void llm_dma_end(void *unused, unsigned long long start, size_t len,
			struct dma_buf *buf)
{
	llm_record(start, LLM_DMA, DIV_ROUND_UP(len, PAGE_SIZE));
}

static ssize_t enable_show(struct kobject *k, struct kobj_attribute *a,
			   char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(llm_dfx_enabled));
}

static ssize_t enable_store(struct kobject *k, struct kobj_attribute *a,
			    const char *buf, size_t count)
{
	unsigned long flags;
	unsigned int v;
	int ret = kstrtouint(buf, 10, &v);

	if (ret)
		return ret;
	if (v > 1)
		return -EINVAL;
	spin_lock_irqsave(&llm_lock, flags);
	if (!!v != llm_dfx_enabled) {
		WRITE_ONCE(llm_dfx_enabled, !!v);
		llm_scene_start = ktime_get_ns();
	}
	spin_unlock_irqrestore(&llm_lock, flags);
	return count;
}

static ssize_t start_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t count)
{
	unsigned long flags;
	unsigned int v, scene;
	int ret = kstrtouint(buf, 10, &v);

	if (ret)
		return ret;
	spin_lock_irqsave(&llm_lock, flags);
	scene = llm_scene;
	ret = llm_scene_command(&scene, v);
	if (!ret && scene != llm_scene) {
		llm_scene_start = ktime_get_ns();
		WRITE_ONCE(llm_scene, scene);
	}
	spin_unlock_irqrestore(&llm_lock, flags);
	if (!ret)
		mi_mempool_set_scene(READ_ONCE(llm_scene));
	return ret ? ret : count;
}

static ssize_t reset_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t count)
{
	unsigned long flags;
	unsigned int v;
	int ret = kstrtouint(buf, 10, &v);

	if (ret)
		return ret;
	if (v != 1)
		return -EINVAL;
	spin_lock_irqsave(&llm_lock, flags);
	memset(llm_stats, 0, sizeof(llm_stats));
	llm_scene_start = ktime_get_ns();
	spin_unlock_irqrestore(&llm_lock, flags);
	return count;
}

static ssize_t scene_show(char *buf, unsigned int scene)
{
	struct llm_count (*copy)[LLM_KINDS];
	unsigned long flags;
	int pos = 0, type, kind, i;
	static const char *const names[LLM_TYPES] = {
		"main_thread", "background",
	};

	copy = kmalloc(sizeof(llm_stats[0]), GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	spin_lock_irqsave(&llm_lock, flags);
	memcpy(copy, llm_stats[scene], sizeof(llm_stats[0]));
	spin_unlock_irqrestore(&llm_lock, flags);
	for (type = 0; type < LLM_TYPES; type++) {
		pos += sysfs_emit_at(buf, pos, "===proc_type: %s===\n", names[type]);
		for (kind = 0; kind < LLM_KINDS && pos < PAGE_SIZE - 1; kind++) {
			const struct llm_count *s = &copy[type][kind];
			const char *name = llm_kind_names[kind];
			u64 avg = s->count ? div64_u64(s->total_ns, s->count) : 0;

			pos += sysfs_emit_at(buf, pos, "%s total:%llu\n", name, s->count);
			for (i = 0; i < LLM_BUCKETS && pos < PAGE_SIZE - 1; i++) {
				if (i == LLM_BUCKETS - 1)
					pos += sysfs_emit_at(buf, pos, "%s_1024_INF  %llu\n",
							     name, s->bins[i]);
				else
					pos += sysfs_emit_at(buf, pos, "%s_%u_%u  %llu\n",
						name, i ? 1U << (i - 1) : 0,
						1U << i, s->bins[i]);
			}
			pos += sysfs_emit_at(buf, pos, "avg_ms: %llu\nmax_ms: %llu\n\n",
					div_u64(avg, NSEC_PER_MSEC),
					div_u64(s->max_ns, NSEC_PER_MSEC));
		}
	}
	kfree(copy);
	return pos;
}

#define LLM_SCENE(name, n) \
static ssize_t scene_##name##_show(struct kobject *k, struct kobj_attribute *a, char *b) \
{ return scene_show(b, n); } \
static struct kobj_attribute scene_##name##_attr = __ATTR_RO(scene_##name)

LLM_SCENE(fling, 0);
LLM_SCENE(unlock, 1);
LLM_SCENE(cold_start, 2);
LLM_SCENE(camera, 3);
LLM_SCENE(game, 4);

#define LLM_TIMEOUT(name, kind) \
static ssize_t timeout_##name##_show(struct kobject *k, struct kobj_attribute *a, char *b) \
{ return sysfs_emit(b, "%u\n", READ_ONCE(llm_timeout[kind])); } \
static ssize_t timeout_##name##_store(struct kobject *k, struct kobj_attribute *a, \
				     const char *b, size_t n) \
{ \
	unsigned long f; unsigned int v; int r = kstrtouint(b, 10, &v); \
	if (r) return r; \
	if (v > 60000) return -ERANGE; \
	spin_lock_irqsave(&llm_lock, f); WRITE_ONCE(llm_timeout[kind], v); \
	spin_unlock_irqrestore(&llm_lock, f); return n; \
} \
static struct kobj_attribute timeout_##name##_attr = __ATTR(timeout_##name, 0664, timeout_##name##_show, timeout_##name##_store)

LLM_TIMEOUT(cma, LLM_CMA);
LLM_TIMEOUT(dma, LLM_DMA);
LLM_TIMEOUT(order0, LLM_ORDER0);
LLM_TIMEOUT(order4, LLM_ORDER4);
LLM_TIMEOUT(order9, LLM_ORDER9);
LLM_TIMEOUT(direct_reclaim, LLM_RECLAIM);

static struct kobj_attribute enable_attr = __ATTR(enable, 0664, enable_show, enable_store);
static struct kobj_attribute reset_attr = __ATTR(reset, 0220, NULL, reset_store);
static struct kobj_attribute start_attr = __ATTR(start, 0220, NULL, start_store);
static struct attribute *dfx_attrs[] = {
	&enable_attr.attr, &reset_attr.attr,
	&scene_fling_attr.attr, &scene_unlock_attr.attr,
	&scene_cold_start_attr.attr, &scene_camera_attr.attr,
	&scene_game_attr.attr,
	&timeout_cma_attr.attr, &timeout_dma_attr.attr,
	&timeout_order0_attr.attr, &timeout_order4_attr.attr,
	&timeout_order9_attr.attr, &timeout_direct_reclaim_attr.attr, NULL,
};
static const struct attribute_group dfx_group = {
	.name = "dfx", .attrs = dfx_attrs,
};
static struct attribute *llm_attrs[] = { &start_attr.attr, NULL };
static const struct attribute_group llm_group = { .attrs = llm_attrs };

static int __init mi_low_lat_mem_dfx_init(void)
{
	struct kobject *kobj;
	int ret;

	ret = register_trace_android_vh_alloc_pages_slowpath_start(llm_begin, NULL);
	if (ret)
		return ret;
	ret = register_trace_android_vh_alloc_pages_slowpath_end(llm_slow_end, NULL);
	if (ret)
		goto slow_start;
	ret = register_trace_android_vh_mm_direct_reclaim_start(llm_begin, NULL);
	if (ret)
		goto slow_end;
	ret = register_trace_android_vh_mm_direct_reclaim_end(llm_reclaim_end, NULL);
	if (ret)
		goto reclaim_start;
	ret = register_trace_android_vh_cma_alloc_lat_start(llm_cma_begin, NULL);
	if (ret)
		goto reclaim_end;
	ret = register_trace_android_vh_cma_alloc_lat_end(llm_cma_end, NULL);
	if (ret)
		goto cma_start;
	ret = register_trace_android_vh_dma_heap_buffer_alloc_lat_start(llm_dma_begin, NULL);
	if (ret)
		goto cma_end;
	ret = register_trace_android_vh_dma_heap_buffer_alloc_lat_end(llm_dma_end, NULL);
	if (ret)
		goto dma_start;
	kobj = kobject_create_and_add("low_lat_mem", kernel_kobj);
	if (!kobj) {
		ret = -ENOMEM;
		goto dma_end;
	}
	ret = sysfs_create_group(kobj, &llm_group);
	if (ret)
		goto put;
	ret = sysfs_create_group(kobj, &dfx_group);
	if (ret)
		goto rm_root;
	/* Preserve Android system-group DAC access to these exact controls.
	 * SELinux remains authoritative; no security-policy bypass.
	 */
	ret = sysfs_group_change_owner(kobj, &dfx_group, GLOBAL_ROOT_UID,
					KGIDT_INIT(1000));
	if (ret)
		goto rm_dfx;
	ret = sysfs_group_change_owner(kobj, &llm_group, GLOBAL_ROOT_UID,
					KGIDT_INIT(1000));
	if (ret)
		goto rm_dfx;
	pr_info("low_lat_mem: built-in allocation latency diagnostics ready (no pool bypass)\n");
	return 0;
rm_dfx:
	sysfs_remove_group(kobj, &dfx_group);
rm_root:
	sysfs_remove_group(kobj, &llm_group);
put:
	kobject_put(kobj);
dma_end:
	unregister_trace_android_vh_dma_heap_buffer_alloc_lat_end(llm_dma_end, NULL);
dma_start:
	unregister_trace_android_vh_dma_heap_buffer_alloc_lat_start(llm_dma_begin, NULL);
cma_end:
	unregister_trace_android_vh_cma_alloc_lat_end(llm_cma_end, NULL);
cma_start:
	unregister_trace_android_vh_cma_alloc_lat_start(llm_cma_begin, NULL);
reclaim_end:
	unregister_trace_android_vh_mm_direct_reclaim_end(llm_reclaim_end, NULL);
reclaim_start:
	unregister_trace_android_vh_mm_direct_reclaim_start(llm_begin, NULL);
slow_end:
	unregister_trace_android_vh_alloc_pages_slowpath_end(llm_slow_end, NULL);
slow_start:
	unregister_trace_android_vh_alloc_pages_slowpath_start(llm_begin, NULL);
	tracepoint_synchronize_unregister();
	return ret;
}
device_initcall(mi_low_lat_mem_dfx_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Venus native allocation latency diagnostic monitor");
