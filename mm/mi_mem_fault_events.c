// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Venus compatibility for the ROM's blocking mem_event_notify
 * read and "<event_code> <error_code>" acknowledgement ABI.
 *
 * No producer waits for userspace. A single bounded request owns its
 * sample until ACK or expiry. The vendor MiSight character-device
 * transport is not available on this device; report the real measured
 * sample locally rather than claiming to send a MiSight event.
 */
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/math64.h>
#include <linux/mi_mem_fault_events.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#define MI_FAULT_TIMEOUT_MS 30000
#define MI_FAULT_COOLDOWN_MS 60000

enum mi_fault_state { MF_IDLE, MF_QUEUED, MF_WAIT_ACK, MF_EXPIRED };
static DEFINE_SPINLOCK(mf_lock);
static DEFINE_MUTEX(mf_read_lock);
static DECLARE_WAIT_QUEUE_HEAD(mf_readq);
static enum mi_fault_state mf_state;
static bool mf_reader, mf_ready, mf_rate_active;
static unsigned long mf_deadline, mf_next;
static struct mi_mem_fault_sample mf_sample, mf_last;
static int mf_last_result;
static u64 mf_submitted, mf_delivered, mf_acked, mf_timeout, mf_busy;
static u64 mf_no_reader, mf_rate_limited;
static struct delayed_work mf_timer;

/* Under mf_lock. Expired delivered requests remain quarantined until
 * the late ACK is drained, since the vendor ABI has no transaction ID.
 */
static bool mf_expire_locked(unsigned long now)
{
	if ((mf_state != MF_QUEUED && mf_state != MF_WAIT_ACK) ||
	    time_before(now, mf_deadline))
		return false;
	mf_timeout++;
	mf_last = mf_sample;
	mf_last_result = -ETIMEDOUT;
	WRITE_ONCE(mf_state, mf_state == MF_WAIT_ACK ? MF_EXPIRED : MF_IDLE);
	return true;
}

static void mf_timeout_work(struct work_struct *work)
{
	unsigned long flags, now = jiffies;

	spin_lock_irqsave(&mf_lock, flags);
	if (!mf_expire_locked(now) &&
	    (mf_state == MF_QUEUED || mf_state == MF_WAIT_ACK))
		mod_delayed_work(system_wq, &mf_timer,
				 max_t(unsigned long, 1, mf_deadline - now));
	spin_unlock_irqrestore(&mf_lock, flags);
}

int mi_mem_fault_submit(const struct mi_mem_fault_sample *sample)
{
	unsigned long flags, now = jiffies;
	int ret = 0;

	if (!sample || !sample->elapsed_ns)
		return -EINVAL;
	if (!READ_ONCE(mf_ready))
		return -ENODEV;

	spin_lock_irqsave(&mf_lock, flags);
	mf_expire_locked(now);
	if (mf_state != MF_IDLE) {
		mf_busy++;
		ret = -EBUSY;
	} else if (!mf_reader) {
		mf_no_reader++;
		ret = -EAGAIN;
	} else if (mf_rate_active && time_before(now, mf_next)) {
		mf_rate_limited++;
		ret = -EAGAIN;
	} else {
		mf_sample = *sample;
		mf_submitted++;
		mf_rate_active = true;
		mf_next = now + msecs_to_jiffies(MI_FAULT_COOLDOWN_MS);
		mf_deadline = now + msecs_to_jiffies(MI_FAULT_TIMEOUT_MS);
		WRITE_ONCE(mf_state, MF_QUEUED);
		mod_delayed_work(system_wq, &mf_timer,
				 msecs_to_jiffies(MI_FAULT_TIMEOUT_MS));
	}
	spin_unlock_irqrestore(&mf_lock, flags);
	if (!ret)
		wake_up_interruptible(&mf_readq);
	return ret;
}

static ssize_t mem_event_notify_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	unsigned long flags;
	int ret;

	if (!mutex_trylock(&mf_read_lock))
		return -EBUSY;

	spin_lock_irqsave(&mf_lock, flags);
	mf_expire_locked(jiffies);
	/* Only a single waiting read; no second event while ACK is due. */
	if (mf_state == MF_WAIT_ACK || mf_state == MF_EXPIRED) {
		spin_unlock_irqrestore(&mf_lock, flags);
		ret = -EBUSY;
		goto out;
	}
	mf_reader = true;
	spin_unlock_irqrestore(&mf_lock, flags);

	for (;;) {
		ret = wait_event_interruptible(mf_readq,
					READ_ONCE(mf_state) == MF_QUEUED);
		spin_lock_irqsave(&mf_lock, flags);
		if (ret) {
			mf_reader = false;
			spin_unlock_irqrestore(&mf_lock, flags);
			break;
		}
		mf_expire_locked(jiffies);
		if (mf_state == MF_QUEUED) {
			mf_reader = false;
			WRITE_ONCE(mf_state, MF_WAIT_ACK);
			mf_delivered++;
			spin_unlock_irqrestore(&mf_lock, flags);
			ret = sysfs_emit(buf, "%d\n", MI_MEM_ALLOC_FAULT_CODE);
			break;
		}
		spin_unlock_irqrestore(&mf_lock, flags);
	}
out:
	mutex_unlock(&mf_read_lock);
	return ret;
}

/* Exact vendor acknowledgement syntax; reject stale/malformed responses. */
static int mf_ack_locked(int code, int error, unsigned long now)
{
	mf_expire_locked(now);
	if (code != MI_MEM_ALLOC_FAULT_CODE)
		return -EINVAL;
	if (mf_state == MF_EXPIRED) {
		WRITE_ONCE(mf_state, MF_IDLE);
		return -ESTALE;
	}
	if (mf_state != MF_WAIT_ACK)
		return -ENOENT;
	mf_last = mf_sample;
	mf_last_result = error;
	mf_acked++;
	WRITE_ONCE(mf_state, MF_IDLE);
	return 0;
}

static ssize_t mem_event_notify_store(struct kobject *kobj,
				      struct kobj_attribute *attr,
				      const char *buf, size_t count)
{
	unsigned long flags;
	char trailing;
	int code, error, ret;

	if (sscanf(buf, "%d %d %c", &code, &error, &trailing) != 2)
		return -EINVAL;
	spin_lock_irqsave(&mf_lock, flags);
	ret = mf_ack_locked(code, error, jiffies);
	spin_unlock_irqrestore(&mf_lock, flags);
	return ret ? ret : count;
}

static ssize_t stats_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	struct mi_mem_fault_sample sample;
	unsigned long flags;
	u64 submitted, delivered, acked, timeouts, busy, no_reader, rate;
	int result, state;
	bool reader;

	spin_lock_irqsave(&mf_lock, flags);
	submitted = mf_submitted;
	delivered = mf_delivered;
	acked = mf_acked;
	timeouts = mf_timeout;
	busy = mf_busy;
	no_reader = mf_no_reader;
	rate = mf_rate_limited;
	state = mf_state;
	reader = mf_reader;
	sample = mf_last;
	result = mf_last_result;
	spin_unlock_irqrestore(&mf_lock, flags);
	return sysfs_emit(buf,
		"state: %d\nreader_waiting: %d\nsubmitted: %llu\n"
		"delivered: %llu\nacked: %llu\ntimeouts: %llu\nbusy: %llu\n"
		"no_reader: %llu\nrate_limited: %llu\nlast_result: %d\n"
		"last_kind: %u\nlast_scene: %u\nlast_tgid: %u\n"
		"last_elapsed_us: %llu\nlast_pages: %llu\n",
		state, reader, submitted, delivered, acked, timeouts, busy,
		no_reader, rate, result, sample.kind, sample.scene, sample.tgid,
		div_u64(sample.elapsed_ns, NSEC_PER_USEC), sample.pages);
}

static struct kobj_attribute mem_event_notify_attr =
	__ATTR(mem_event_notify, 0664, mem_event_notify_show,
	       mem_event_notify_store);
static struct kobj_attribute stats_attr = __ATTR(stats, 0400, stats_show, NULL);
static struct attribute *mf_attrs[] = {
	&mem_event_notify_attr.attr, &stats_attr.attr, NULL,
};
static const struct attribute_group mf_group = { .attrs = mf_attrs };

static int __init mi_mem_fault_init(void)
{
	struct kobject *kobj;
	int ret;

	INIT_DELAYED_WORK(&mf_timer, mf_timeout_work);
	kobj = kobject_create_and_add("mem_fault_events", kernel_kobj);
	if (!kobj)
		return -ENOMEM;
	ret = sysfs_create_group(kobj, &mf_group);
	if (ret) {
		kobject_put(kobj);
		return ret;
	}
	WRITE_ONCE(mf_ready, true);
	pr_info("mem_fault_events: built-in bounded allocation fault coordinator ready\n");
	return 0;
}
subsys_initcall(mi_mem_fault_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Venus allocation fault notification and ACK coordinator");
