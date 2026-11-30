// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/rtc.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/printk.h>
#include <linux/swap.h>
#include <linux/gfp.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>

#define MAX_RECORD_NUM		2048
#define MAX_ONE_RECORD_SIZE	128

#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
#define BUFF_SIZE           64
static DEFINE_SPINLOCK(mr_lock);
static char reclaim_buff[BUFF_SIZE];
#endif

static DEFINE_MUTEX(plr_lock);
struct perflock_records_buff {
	char msg[MAX_ONE_RECORD_SIZE];
	struct timespec64 key_time;
};

static struct perflock_records_buff plr_buff[MAX_RECORD_NUM];
static u32 plr_num;
static u32 index_head;
static u32 index_tail;
static struct proc_dir_entry *perflock_proc;
#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
static struct proc_dir_entry *global_reclaim_proc;
#endif

static void perflock_record(const char *perflock_msg)
{
	static int m;

	if (!perflock_msg)
		return;

	mutex_lock(&plr_lock);

	index_tail = m;
	ktime_get_real_ts64(&plr_buff[m].key_time);
	snprintf(plr_buff[m++].msg, MAX_ONE_RECORD_SIZE, "%s", perflock_msg);

	if (m >= MAX_RECORD_NUM)
		m = 0;

	plr_num++;
	if (plr_num >= MAX_RECORD_NUM) {
		plr_num = MAX_RECORD_NUM;
		index_head = index_tail + 1;
		if (index_head >= MAX_RECORD_NUM)
			index_head = 0;
	}

	mutex_unlock(&plr_lock);
}

static int perflock_records_show(struct seq_file *seq, void *v)
{
	struct rtc_time tm;
	unsigned int i;

	mutex_lock(&plr_lock);
	if (plr_num < MAX_RECORD_NUM) {
		for (i = 0; i < plr_num; i++) {
			rtc_time64_to_tm(plr_buff[i].key_time.tv_sec, &tm);
			seq_printf(seq, "%d-%02d-%02d %02d:%02d:%02d UTC { %s }\n",
					tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
					plr_buff[i].msg);
		}
	} else {
		for (i = index_head; i < MAX_RECORD_NUM; i++) {
			rtc_time64_to_tm(plr_buff[i].key_time.tv_sec, &tm);
			seq_printf(seq, "%d-%02d-%02d %02d:%02d:%02d UTC { %s }\n",
					tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
					plr_buff[i].msg);
		}

		if (index_head > index_tail) {
			for (i = 0; i <= index_tail; i++) {
				rtc_time64_to_tm(plr_buff[i].key_time.tv_sec, &tm);
				seq_printf(seq, "%d-%02d-%02d %02d:%02d:%02d UTC { %s }\n",
						tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
						plr_buff[i].msg);
			}
		}
	}
	mutex_unlock(&plr_lock);

	return 0;
}

static int perflock_records_open(struct inode *inode, struct file *file)
{
	return single_open(file, perflock_records_show, NULL);
}

static ssize_t perflock_records_write(struct file *file, const char __user *userbuf,
		size_t count, loff_t *data)
{
	char buf[MAX_ONE_RECORD_SIZE] = {0};

	if (!count || count >= MAX_ONE_RECORD_SIZE)
		return -EINVAL;

	if (copy_from_user(buf, userbuf, count))
		return -EFAULT;

	perflock_record(buf);

	return count;
}

#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
static int global_reclaim_show(struct seq_file *seq, void *v)
{
	spin_lock(&mr_lock);

	seq_printf(seq, "%s", reclaim_buff);

	spin_unlock(&mr_lock);

	return 0;
}

static int global_reclaim_open(struct inode *inode, struct file *file)
{
	return single_open(file, global_reclaim_show, NULL);
}

static void global_reclaim_record(unsigned long nr_reclaim)
{
	spin_lock(&mr_lock);

	snprintf(reclaim_buff, BUFF_SIZE, "reclaim %lu pages", nr_reclaim);

	spin_unlock(&mr_lock);
}

#include "perf_helper_reclaim.c"

static ssize_t global_reclaim_write(struct file *file, const char __user *userbuf,
		size_t count, loff_t *data)
{
	char buf[BUFF_SIZE] = {0};
	unsigned long reclaim_size;
	int ret;

	if (!count || count >= BUFF_SIZE)
		return -EINVAL;
	if (copy_from_user(buf, userbuf, count))
		return -EFAULT;
	if (memchr(buf, '\0', count))
		return -EINVAL;
	ret = kstrtoul(buf, 10, &reclaim_size);
	if (ret)
		return ret;
	ret = mimd_reclaim_submit(reclaim_size);
	if (ret)
		return ret;

	/* A successful write admits the request; readback is the last result. */
	return count;
}
#endif

static const struct proc_ops perflock_records_ops = {
	.proc_open           = perflock_records_open,
	.proc_read           = seq_read,
	.proc_write		= perflock_records_write,
	.proc_lseek         = seq_lseek,
	.proc_release        = single_release,
};

#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
static const struct proc_ops global_reclaim_ops = {
	.proc_open           = global_reclaim_open,
	.proc_read           = seq_read,
	.proc_write          = global_reclaim_write,
	.proc_lseek         = seq_lseek,
	.proc_release        = single_release,
};
#endif

#ifdef CONFIG_XIAOMI_MIMD_TRIGGER
#include "perf_helper_mimd.c"
#endif

static void perf_helper_cleanup(void)
{
#ifdef CONFIG_XIAOMI_MIMD_TRIGGER
	mimd_exit();
#endif
#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
	proc_remove(global_reclaim_proc);
	global_reclaim_proc = NULL;
#endif
	proc_remove(perflock_proc);
	perflock_proc = NULL;
#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
	/* proc_remove() waits for writers before their workqueue is destroyed. */
	mimd_reclaim_exit();
#endif
}

static int __init perf_helper_init(void)
{
	int ret;

#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
	ret = mimd_reclaim_init();
	if (ret)
		return ret;
#endif
	perflock_proc = proc_create("perflock_records", 0664, NULL,
				   &perflock_records_ops);
	if (!perflock_proc) {
		ret = -ENOMEM;
		goto cleanup;
	}
#ifdef CONFIG_XIAOMI_MIMD_RECLAIM
	global_reclaim_proc = proc_create("global_reclaim", 0664, NULL,
					 &global_reclaim_ops);
	if (!global_reclaim_proc) {
		ret = -ENOMEM;
		goto cleanup;
	}
#endif
#ifdef CONFIG_XIAOMI_MIMD_TRIGGER
	ret = mimd_init();
	if (ret)
		goto cleanup;
#endif
	return 0;

cleanup:
	perf_helper_cleanup();
	return ret;
}

static void __exit perf_helper_exit(void)
{
	perf_helper_cleanup();
}

module_init(perf_helper_init);
module_exit(perf_helper_exit);
MODULE_LICENSE("GPL v2");
