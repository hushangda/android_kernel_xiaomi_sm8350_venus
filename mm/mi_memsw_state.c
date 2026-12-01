// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi OCTVM memory/swap state ABI for Linux 6.18.
 *
 * Protocol reference: drivers/staging/android/memsw_state.{c,h} in
 * arter97/android_kernel_xiaomi_sdm845 at
 * 87e0a6c85f02d734dd3970e67b27782a268a45c5 (GPL), corroborated by
 * the Venus ROM's liboctvm_drv.so LP64 ioctl and 40-byte read ABI.
 *
 * Keep the original global thresholds and level-triggered notifications.
 * Sample real counters without hooks in allocator hot paths. Use deferrable
 * work only while authorized readers have a nonzero threshold; do not wake
 * an idle CPU or reclaim memory on behalf of the consumer.
 */
#include <linux/capability.h>
#include <linux/compat.h>
#include <linux/cred.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/swap.h>
#include <linux/uaccess.h>
#include <linux/vmstat.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <uapi/linux/xiaomi_memsw_state.h>

#define MEMSW_SAMPLE_MS 500

struct memsw_reader {
	u8 version;
};

#ifdef CONFIG_COMPAT
struct memsw_compat_data {
	u8 low_mem_triggered;
	u8 low_swap_triggered;
	compat_ulong_t mem_threshold;
	compat_ulong_t swap_threshold;
	compat_ulong_t current_freeram;
	compat_ulong_t current_freeswap;
};
#endif

static DEFINE_MUTEX(memsw_lock);
static DECLARE_WAIT_QUEUE_HEAD(memsw_wait);
static unsigned long memsw_mem_threshold;
static unsigned long memsw_swap_threshold;
static unsigned int memsw_readers;

static unsigned long memsw_sub_sat(unsigned long a, unsigned long b)
{
	return a > b ? a - b : 0;
}

static unsigned long memsw_pages_to_kb(unsigned long pages)
{
	if (pages > ULONG_MAX >> (PAGE_SHIFT - 10))
		return ULONG_MAX;
	return pages << (PAGE_SHIFT - 10);
}

/* Legacy metric: free pages above reserves plus non-swap-cache file pages.
 * This deliberately is not MemAvailable. Saturate to avoid underflow on
 * transient vmstat snapshots.
 */
static unsigned long memsw_free_kb(void)
{
	unsigned long free = memsw_sub_sat(global_zone_page_state(NR_FREE_PAGES),
					 READ_ONCE(totalreserve_pages));
	unsigned long file = memsw_sub_sat(global_node_page_state(NR_FILE_PAGES),
					 total_swapcache_pages());

	return memsw_pages_to_kb(free + min(file, ULONG_MAX - free));
}

/* Non-sleeping snapshot: read/wait/poll may evaluate the condition repeatedly. */
static bool memsw_snapshot(struct xiaomi_memsw_state_data *event)
{
	long swap = get_nr_swap_pages();

	/* Zero native-ABI padding before copying the structure to userspace. */
	memset(event, 0, sizeof(*event));
	event->mem_threshold = READ_ONCE(memsw_mem_threshold);
	event->swap_threshold = READ_ONCE(memsw_swap_threshold);
	event->current_freeram = memsw_free_kb();
	event->current_freeswap = memsw_pages_to_kb(max(swap, 0L));
	event->low_mem_triggered = event->mem_threshold &&
		event->current_freeram <= event->mem_threshold;
	event->low_swap_triggered = event->swap_threshold &&
		READ_ONCE(total_swap_pages) > 0 &&
		event->current_freeswap <= event->swap_threshold;
	return event->low_mem_triggered || event->low_swap_triggered;
}

static void memsw_sample_workfn(struct work_struct *work);
static DECLARE_DEFERRABLE_WORK(memsw_work, memsw_sample_workfn);

/* No worker when both channels are disabled or the last reader closes. */
static void memsw_schedule_locked(void)
{
	if (memsw_readers && (memsw_mem_threshold || memsw_swap_threshold))
		mod_delayed_work(system_freezable_power_efficient_wq, &memsw_work,
				 msecs_to_jiffies(MEMSW_SAMPLE_MS));
	else
		cancel_delayed_work(&memsw_work);
}

static void memsw_sample_workfn(struct work_struct *work)
{
	struct xiaomi_memsw_state_data event;
	bool pending;

	mutex_lock(&memsw_lock);
	pending = memsw_readers && memsw_snapshot(&event);
	memsw_schedule_locked();
	mutex_unlock(&memsw_lock);
	if (pending)
		wake_up_interruptible_poll(&memsw_wait, EPOLLIN | EPOLLRDNORM);
}

static int memsw_open(struct inode *inode, struct file *file)
{
	struct memsw_reader *reader;
	int ret;

	if (!(file->f_mode & FMODE_READ) || (file->f_mode & FMODE_WRITE))
		return -EBADF;
	if (!in_egroup_p(inode->i_gid) && !capable(CAP_SYS_ADMIN))
		return -EPERM;

	reader = kzalloc(sizeof(*reader), GFP_KERNEL);
	if (!reader)
		return -ENOMEM;
	ret = nonseekable_open(inode, file);
	if (ret) {
		kfree(reader);
		return ret;
	}
	reader->version = 1;
	file->private_data = reader;
	mutex_lock(&memsw_lock);
	memsw_readers++;
	memsw_schedule_locked();
	mutex_unlock(&memsw_lock);
	return 0;
}

static int memsw_release(struct inode *inode, struct file *file)
{
	mutex_lock(&memsw_lock);
	memsw_readers--;
	memsw_schedule_locked();
	mutex_unlock(&memsw_lock);
	kfree(file->private_data);
	return 0;
}

static ssize_t memsw_read(struct file *file, char __user *buf,
			  size_t count, loff_t *pos)
{
	struct xiaomi_memsw_state_data event;
	size_t len = sizeof(event);
	int ret;

#ifdef CONFIG_COMPAT
	if (in_compat_syscall())
		len = sizeof(struct memsw_compat_data);
#endif
	if (!count)
		return 0;
	if (count < len)
		return -EINVAL;

	if (!memsw_snapshot(&event)) {
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(memsw_wait, memsw_snapshot(&event));
		if (ret)
			return ret;
	}
#ifdef CONFIG_COMPAT
	if (in_compat_syscall()) {
		struct memsw_compat_data compat_event;

		memset(&compat_event, 0, sizeof(compat_event));
		compat_event.low_mem_triggered = event.low_mem_triggered;
		compat_event.low_swap_triggered = event.low_swap_triggered;
		compat_event.mem_threshold = min_t(unsigned long, event.mem_threshold, U32_MAX);
		compat_event.swap_threshold = min_t(unsigned long, event.swap_threshold, U32_MAX);
		compat_event.current_freeram = min_t(unsigned long, event.current_freeram, U32_MAX);
		compat_event.current_freeswap = min_t(unsigned long, event.current_freeswap, U32_MAX);
		return copy_to_user(buf, &compat_event, sizeof(compat_event)) ?
			-EFAULT : sizeof(compat_event);
	}
#endif
	return copy_to_user(buf, &event, sizeof(event)) ? -EFAULT : sizeof(event);
}

static __poll_t memsw_poll(struct file *file, poll_table *wait)
{
	struct xiaomi_memsw_state_data event;

	poll_wait(file, &memsw_wait, wait);
	return memsw_snapshot(&event) ? EPOLLIN | EPOLLRDNORM : 0;
}

static long memsw_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct memsw_reader *reader = file->private_data;
	void __user *ptr = (void __user *)arg;
	unsigned long value;
	u8 version;

	switch (cmd) {
	case XIAOMI_MEMSW_GET_VERSION:
		version = READ_ONCE(reader->version);
		return put_user(version, (u8 __user *)ptr);
	case XIAOMI_MEMSW_SET_VERSION:
		if (get_user(version, (u8 __user *)ptr))
			return -EFAULT;
		/* Only version 1 event layout is implemented. */
		if (version != 1)
			return -EINVAL;
		WRITE_ONCE(reader->version, version);
		return 0;
	case XIAOMI_MEMSW_GET_MEM:
	case XIAOMI_MEMSW_GET_SWAP:
		mutex_lock(&memsw_lock);
		value = cmd == XIAOMI_MEMSW_GET_MEM ?
			memsw_mem_threshold : memsw_swap_threshold;
		mutex_unlock(&memsw_lock);
#ifdef CONFIG_COMPAT
		if (in_compat_syscall())
			return put_user(min_t(unsigned long, value, U32_MAX),
					(compat_ulong_t __user *)ptr);
#endif
		return put_user(value, (unsigned long __user *)ptr);
	case XIAOMI_MEMSW_SET_MEM:
	case XIAOMI_MEMSW_SET_SWAP:
#ifdef CONFIG_COMPAT
		if (in_compat_syscall()) {
			compat_ulong_t compat_value;

			if (get_user(compat_value, (compat_ulong_t __user *)ptr))
				return -EFAULT;
			value = compat_value;
		} else
#endif
		if (get_user(value, (unsigned long __user *)ptr))
			return -EFAULT;

		mutex_lock(&memsw_lock);
		if (cmd == XIAOMI_MEMSW_SET_MEM)
			WRITE_ONCE(memsw_mem_threshold, value);
		else
			WRITE_ONCE(memsw_swap_threshold, value);
		memsw_schedule_locked();
		mutex_unlock(&memsw_lock);
		/* Recheck the actual condition, even if a threshold is disabled. */
		wake_up_interruptible_poll(&memsw_wait, EPOLLIN | EPOLLRDNORM);
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations memsw_fops = {
	.owner = THIS_MODULE,
	.open = memsw_open,
	.release = memsw_release,
	.read = memsw_read,
	.poll = memsw_poll,
	.unlocked_ioctl = memsw_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ptr_ioctl,
#endif
};

static struct miscdevice memsw_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "xiaomi_memsw_state",
	.fops = &memsw_fops,
	/* mcd_init/ueventd grants its existing root:system access. */
	.mode = 0600,
};

static int __init memsw_init(void)
{
	BUILD_BUG_ON(sizeof(struct xiaomi_memsw_state_data) !=
		     5 * sizeof(unsigned long));
#ifdef CONFIG_COMPAT
	BUILD_BUG_ON(sizeof(struct memsw_compat_data) != 20);
#endif
	return misc_register(&memsw_device);
}
device_initcall(memsw_init);
