// SPDX-License-Identifier: GPL-2.0-only
/* Native Venus boot stage timing. No recovery action or fabricated events. */
#include <linux/init.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>

#define BOOT_RECORDS 256
#define BOOT_TEXT 96
#define BOOT_TIMEOUT_MS 180000

struct boot_record {
	u64 ns;
	pid_t pid;
	char comm[TASK_COMM_LEN];
	char text[BOOT_TEXT];
};

static DEFINE_MUTEX(boot_lock);
static struct boot_record boot_log[BOOT_RECORDS];
static unsigned int boot_head, boot_count;
static bool boot_recording = true;
static bool boot_done, boot_timeout;
static u64 boot_done_ns;

static void boot_timeout_fn(struct work_struct *work);
static DECLARE_DELAYED_WORK(boot_timeout_work, boot_timeout_fn);

static void boot_add_locked(const char *text)
{
	struct boot_record *r = &boot_log[boot_head];

	r->ns = ktime_get_boottime_ns();
	r->pid = task_pid_nr(current);
	get_task_comm(r->comm, current);
	strscpy(r->text, text, sizeof(r->text));
	boot_head = (boot_head + 1) % BOOT_RECORDS;
	if (boot_count < BOOT_RECORDS)
		boot_count++;
}

static void boot_timeout_fn(struct work_struct *work)
{
	mutex_lock(&boot_lock);
	if (boot_recording && !boot_done) {
		boot_timeout = true;
		boot_add_locked("boot-timeout");
		pr_warn("mi_bootmonitor: userspace boot milestone not reached\n");
	}
	mutex_unlock(&boot_lock);
}

static int bootprof_show(struct seq_file *m, void *v)
{
	unsigned int i, start;

	mutex_lock(&boot_lock);
	start = (boot_head + BOOT_RECORDS - boot_count) % BOOT_RECORDS;
	seq_printf(m, "BOOT PROF (unit:msec) enabled=%u count=%u\n",
		   boot_recording, boot_count);
	for (i = 0; i < boot_count; i++) {
		const struct boot_record *r = &boot_log[(start + i) % BOOT_RECORDS];

		seq_printf(m, "%12llu.%06llu %5d %-16s %s\n",
			   div_u64(r->ns, NSEC_PER_MSEC),
			   r->ns % NSEC_PER_MSEC, r->pid, r->comm, r->text);
	}
	mutex_unlock(&boot_lock);
	return 0;
}

static int bootprof_open(struct inode *inode, struct file *file)
{
	return single_open(file, bootprof_show, NULL);
}

static ssize_t bootprof_write(struct file *file, const char __user *buf,
			      size_t len, loff_t *pos)
{
	char text[BOOT_TEXT], *p;

	if (!len || len >= sizeof(text))
		return -EINVAL;
	if (copy_from_user(text, buf, len))
		return -EFAULT;
	if (memchr(text, '\0', len))
		return -EINVAL;
	text[len] = 0;
	p = strim(text);
	if (!*p)
		return -EINVAL;

	mutex_lock(&boot_lock);
	if (!strcmp(p, "0")) {
		boot_recording = false;
		cancel_delayed_work(&boot_timeout_work);
	} else if (!strcmp(p, "1")) {
		boot_recording = true;
		if (!boot_done)
			mod_delayed_work(system_wq, &boot_timeout_work,
					 msecs_to_jiffies(BOOT_TIMEOUT_MS));
	} else if (!strcmp(p, "boot_completed")) {
		if (!boot_done) {
			boot_add_locked(p);
			boot_done_ns = ktime_get_boottime_ns();
			boot_done = true;
		}
		cancel_delayed_work(&boot_timeout_work);
	} else if (boot_recording) {
		boot_add_locked(p);
	}
	mutex_unlock(&boot_lock);
	return len;
}

static const struct proc_ops bootprof_ops = {
	.proc_open = bootprof_open,
	.proc_read = seq_read,
	.proc_write = bootprof_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int boot_monitor_show(struct seq_file *m, void *v)
{
	mutex_lock(&boot_lock);
	seq_printf(m, "%s\n", boot_done ? "boot_completed" :
		   boot_timeout ? "boot-timeout" : "start_android");
	seq_printf(m, "boot_completed_ms: %llu\n",
		   div_u64(boot_done_ns, NSEC_PER_MSEC));
	mutex_unlock(&boot_lock);
	return 0;
}

static int __init mi_bootmonitor_init(void)
{
	struct proc_dir_entry *profile;

	profile = proc_create("bootprof", 0664, NULL, &bootprof_ops);
	if (!profile)
		return -ENOMEM;
	if (!proc_create_single("boot_monitor", 0444, NULL, boot_monitor_show)) {
		proc_remove(profile);
		return -ENOMEM;
	}
	mutex_lock(&boot_lock);
	boot_add_locked("kernel:bootprof_init");
	mutex_unlock(&boot_lock);
	schedule_delayed_work(&boot_timeout_work, msecs_to_jiffies(BOOT_TIMEOUT_MS));
	return 0;
}
fs_initcall(mi_bootmonitor_init);
