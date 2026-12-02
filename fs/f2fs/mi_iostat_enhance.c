// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi ROM enhanced F2FS I/O latency interface for Venus.
 * Use native BIO contexts instead of donor-specific tracepoint layouts.
 */
#include <linux/blkdev.h>
#include <linux/f2fs_fs.h>
#include <linux/ktime.h>
#include <linux/ioprio.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/math64.h>
#include <linux/sizes.h>

#include "f2fs.h"
#include "iostat.h"

#define MI_PRIOS 4
#define MI_DIRS 2
#define MI_SIZES 4
#define MI_RANGES 5
#define MI_MAX_PERIOD 86400
#define MI_MAX_THRESHOLD 86400000

struct mi_bucket {
	u64 sum_ns;
	u64 peak_ns;
	u64 count;
};

struct mi_hist {
	struct mi_bucket bucket[MI_PRIOS][MI_DIRS][MI_SIZES][MI_RANGES];
};

struct mi_snapshot {
	struct mi_hist daily, window[2];
	unsigned int threshold[MI_RANGES - 1];
};

static DEFINE_SPINLOCK(mi_lock);
static bool mi_enabled;
static u32 mi_generation = 1;
static unsigned int mi_period = 60;
static unsigned int mi_threshold[MI_RANGES - 1] = { 1, 10, 50, 100 };
static struct mi_hist mi_daily, mi_window[2];
static u64 mi_window_start;
static const char * const mi_prio_names[] = { "VIP", "HIPRI", "NORMAL", "LOWPRI" };
static const char * const mi_dir_names[] = { "READ", "WRITE" };
static const char * const mi_size_names[] = { "16", "256", "512", "512+" };

static void mi_clear_locked(void)
{
	memset(&mi_daily, 0, sizeof(mi_daily));
	memset(mi_window, 0, sizeof(mi_window));
	mi_window_start = 0;
	/* A reconfiguration never mixes outstanding BIOs with new samples. */
	WRITE_ONCE(mi_generation, mi_generation == U32_MAX ? 1 : mi_generation + 1);
}

static void mi_rotate_locked(u64 now)
{
	u64 period = (u64)mi_period * NSEC_PER_SEC;
	u64 elapsed;

	if (!mi_window_start) {
		mi_window_start = now;
		return;
	}
	if (now <= mi_window_start)
		return;
	elapsed = now - mi_window_start;
	if (elapsed < period)
		return;
	if (elapsed / period == 1)
		memcpy(&mi_window[1], &mi_window[0], sizeof(mi_window[0]));
	else
		memset(&mi_window[1], 0, sizeof(mi_window[1]));
	memset(&mi_window[0], 0, sizeof(mi_window[0]));
	mi_window_start = now - elapsed % period;
}

/* The donor monitors large userdata F2FS volumes (>=33 GiB).
 * Avoid retaining a block-device pointer after unmount. */
static bool mi_userdata(const struct bio_iostat_ctx *ctx)
{
	struct block_device *bdev = ctx->sbi->sb->s_bdev;

	return bdev && bdev_nr_bytes(bdev) >= 33ULL * SZ_1G;
}

static u8 mi_priority(struct bio *bio)
{
	unsigned int prio = bio->bi_ioprio;

	if (IOPRIO_PRIO_CLASS(prio) == IOPRIO_CLASS_NONE)
		prio = get_current_ioprio();

	/* The donor's private get_task_qos_lvl() is not available on Venus.
	 * Use native block I/O priority instead; this is diagnostic only. */
	switch (IOPRIO_PRIO_CLASS(prio)) {
	case IOPRIO_CLASS_RT:
		return IOPRIO_PRIO_LEVEL(prio) == 0 ? 0 : 1;
	case IOPRIO_CLASS_IDLE:
		return 3;
	default:
		return (bio->bi_opf & REQ_PRIO) ? 1 : 2;
	}
}

void mi_iostat_enhance_submit(struct bio *bio, struct bio_iostat_ctx *ctx)
{
	ctx->enhance_start_ns = 0;
	if (!READ_ONCE(mi_enabled) ||
	    !READ_ONCE(ctx->sbi->en_iostat_enable) || !mi_userdata(ctx))
		return;
	if (bio_op(bio) != REQ_OP_READ && bio_op(bio) != REQ_OP_WRITE)
		return;
	ctx->enhance_generation = READ_ONCE(mi_generation);
	ctx->enhance_bytes = bio->bi_iter.bi_size;
	ctx->enhance_priority = mi_priority(bio);
	ctx->enhance_start_ns = ktime_get_ns();
}

static void mi_add(struct mi_bucket *b, u64 ns)
{
	b->sum_ns += min(ns, U64_MAX - b->sum_ns);
	if (b->count != U64_MAX)
		b->count++;
	b->peak_ns = max(b->peak_ns, ns);
}

static unsigned int mi_size_bucket(unsigned int bytes)
{
	if (bytes <= 16 * SZ_1K)
		return 0;
	if (bytes <= 256 * SZ_1K)
		return 1;
	if (bytes <= 512 * SZ_1K)
		return 2;
	return 3;
}

void mi_iostat_enhance_complete(struct bio *bio, struct bio_iostat_ctx *ctx)
{
	unsigned long flags;
	unsigned int dir, size, range, prio;
	u64 now, ns;

	if (!ctx->enhance_start_ns || !READ_ONCE(mi_enabled) ||
	    !READ_ONCE(ctx->sbi->en_iostat_enable))
		return;
	now = ktime_get_ns();
	if (now < ctx->enhance_start_ns)
		return;
	ns = now - ctx->enhance_start_ns;
	dir = bio_op(bio) == REQ_OP_WRITE;
	size = mi_size_bucket(ctx->enhance_bytes);
	prio = ctx->enhance_priority;

	spin_lock_irqsave(&mi_lock, flags);
	if (!mi_enabled || ctx->enhance_generation != mi_generation)
		goto unlock;
	mi_rotate_locked(now);
	for (range = 0; range < MI_RANGES - 1; range++)
		if (ns < (u64)mi_threshold[range] * NSEC_PER_MSEC)
			break;
	mi_add(&mi_daily.bucket[prio][dir][size][range], ns);
	mi_add(&mi_window[0].bucket[prio][dir][size][range], ns);
unlock:
	spin_unlock_irqrestore(&mi_lock, flags);
}

static void mi_range_name(char *buf, size_t len, unsigned int *threshold,
			  unsigned int range)
{
	if (!range)
		snprintf(buf, len, "0-%u", threshold[0]);
	else if (range == MI_RANGES - 1)
		snprintf(buf, len, "%u+", threshold[range - 1]);
	else
		snprintf(buf, len, "%u-%u", threshold[range - 1], threshold[range]);
}

static int mi_hist_show(struct seq_file *m, void *v)
{
	struct mi_snapshot *snap;
	unsigned long flags;
	bool window = (unsigned long)m->private;
	unsigned int d, p, s, r, w;
	char range[32];

	snap = kvzalloc(sizeof(*snap), GFP_KERNEL);
	if (!snap)
		return -ENOMEM;
	spin_lock_irqsave(&mi_lock, flags);
	if (mi_window_start)
		mi_rotate_locked(ktime_get_ns());
	memcpy(snap->threshold, mi_threshold, sizeof(mi_threshold));
	if (window)
		memcpy(snap->window, mi_window, sizeof(mi_window));
	else
		memcpy(&snap->daily, &mi_daily, sizeof(mi_daily));
	spin_unlock_irqrestore(&mi_lock, flags);

	for (d = 0; d < MI_DIRS; d++) {
		seq_printf(m, "[%s]\n", mi_dir_names[d]);
		for (p = 0; p < MI_PRIOS; p++) {
			seq_printf(m, "  [%s]\n", mi_prio_names[p]);
			if (window)
				seq_printf(m, "  %-8s %-8s %-12s %-16s %-16s %-16s\n",
					   "Size", "Window", "Range(ms)", "Sum(ms)", "Count", "Peak(ms)");
			else
				seq_printf(m, "  %-8s %-12s %-16s %-16s %-16s\n",
					   "Size", "Range(ms)", "Sum(ms)", "Count", "Peak(ms)");
			for (w = 0; w < (window ? 2 : 1); w++) {
				struct mi_hist *h = window ? &snap->window[w] : &snap->daily;

				for (s = 0; s < MI_SIZES; s++) {
					for (r = 0; r < MI_RANGES; r++) {
						struct mi_bucket *b = &h->bucket[p][d][s][r];

						if (!b->count)
							continue;
						mi_range_name(range, sizeof(range), snap->threshold, r);
						seq_printf(m, "  %-8s ", mi_size_names[s]);
						if (window)
							seq_printf(m, "%-8u ", w);
						seq_printf(m, "%-12s %-16llu %-16llu %-16llu\n",
							   range, div_u64(b->sum_ns, NSEC_PER_MSEC),
							   b->count, div_u64(b->peak_ns, NSEC_PER_MSEC));
					}
				}
			}
		}
	}
	kvfree(snap);
	return 0;
}

enum mi_control { MI_ENABLE, MI_PERIOD, MI_THRESHOLD };

static int mi_control_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	unsigned int value[4];
	unsigned long which = (unsigned long)m->private;

	spin_lock_irqsave(&mi_lock, flags);
	if (which == MI_ENABLE)
		value[0] = mi_enabled;
	else if (which == MI_PERIOD)
		value[0] = mi_period;
	else
		memcpy(value, mi_threshold, sizeof(value));
	spin_unlock_irqrestore(&mi_lock, flags);

	if (which == MI_THRESHOLD)
		seq_printf(m, "%u,%u,%u,%u\n", value[0], value[1], value[2], value[3]);
	else
		seq_printf(m, "%u\n", value[0]);
	return 0;
}

static ssize_t mi_control_write(struct file *file, const char __user *user,
			       size_t count, loff_t *pos)
{
	struct seq_file *m = file->private_data;
	unsigned long which = (unsigned long)m->private;
	unsigned long flags;
	unsigned int val[4], i;
	char buf[96], *p, *part;
	int ret;

	if (!count || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, user, count))
		return -EFAULT;
	buf[count] = 0;
	p = strim(buf);

	if (which == MI_THRESHOLD) {
		for (i = 0; i < ARRAY_SIZE(val); i++) {
			part = strsep(&p, ",");
			if (!part)
				return -EINVAL;
			ret = kstrtouint(strim(part), 10, &val[i]);
			if (ret || !val[i] || val[i] > MI_MAX_THRESHOLD ||
			    (i && val[i] <= val[i - 1]))
				return -EINVAL;
		}
		if (p)
			return -EINVAL;
	} else {
		ret = kstrtouint(p, 10, &val[0]);
		if (ret)
			return ret;
		if (which == MI_ENABLE ? val[0] > 1 :
		    !val[0] || val[0] > MI_MAX_PERIOD)
			return -EINVAL;
	}

	spin_lock_irqsave(&mi_lock, flags);
	if (which == MI_ENABLE) {
		if (mi_enabled != !!val[0]) {
			mi_clear_locked();
			WRITE_ONCE(mi_enabled, !!val[0]);
		}
	} else if (which == MI_PERIOD) {
		if (mi_period != val[0]) {
			mi_period = val[0];
			mi_clear_locked();
		}
	} else if (memcmp(mi_threshold, val, sizeof(val))) {
		memcpy(mi_threshold, val, sizeof(val));
		mi_clear_locked();
	}
	spin_unlock_irqrestore(&mi_lock, flags);
	return count;
}

static int mi_control_open(struct inode *inode, struct file *file)
{
	return single_open(file, mi_control_show, pde_data(inode));
}

static const struct proc_ops mi_control_ops = {
	.proc_open = mi_control_open,
	.proc_read = seq_read,
	.proc_write = mi_control_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init mi_iostat_enhance_init(void)
{
	struct proc_dir_entry *dir = proc_mkdir("iostat_enhance", NULL);

	if (!dir)
		return -ENOMEM;
	if (!proc_create_data("enable", 0644, dir, &mi_control_ops, (void *)MI_ENABLE) ||
	    !proc_create_data("window_period_s", 0640, dir, &mi_control_ops, (void *)MI_PERIOD) ||
	    !proc_create_data("latency_threshold_ms", 0640, dir, &mi_control_ops, (void *)MI_THRESHOLD) ||
	    !proc_create_single_data("daily_latency", 0444, dir, mi_hist_show, NULL) ||
	    !proc_create_single_data("window_latency", 0444, dir, mi_hist_show, (void *)1)) {
		proc_remove(dir);
		return -ENOMEM;
	}
	pr_info("iostat_enhance: Venus native F2FS monitor registered (built-in)\n");
	return 0;
}
late_initcall(mi_iostat_enhance_init);
