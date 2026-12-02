// SPDX-License-Identifier: GPL-2.0-only
#include <linux/compat.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/venus_modem_wake.h>
#include <uapi/linux/venus_powerinsight.h>

static_assert(sizeof(struct powerinsight_modem_event) == 36);
static_assert(offsetof(struct powerinsight_modem_event, timestamp_ns) == 28);
static_assert(IOC_MODEM_INFO_GET == 0x80100301);
static_assert(IOC_MODEM_INFO_GET32 == 0x800c0301);

static struct powerinsight_modem_event events[POWERINSIGHT_MODEM_MAX_EVENTS];
static DEFINE_SPINLOCK(event_lock);
static unsigned int first;
static unsigned int queued;

void venus_modem_wake_record(const struct powerinsight_modem_event *event)
{
	unsigned long flags;

	spin_lock_irqsave(&event_lock, flags);
	/* Unread slots remain immutable, including during a userspace copy. */
	if (queued < ARRAY_SIZE(events)) {
		events[(first + queued) % ARRAY_SIZE(events)] = *event;
		queued++;
	}
	spin_unlock_irqrestore(&event_lock, flags);
}

/* powerinsight_ioctl serializes all readers across file opens. The producer
 * drops new events when full. It can therefore run throughout both user
 * copies without overwriting a snapshot or delaying GLINK packet delivery.
 */
int venus_modem_wake_read(void __user *arg, bool compat_layout)
{
	struct powerinsight_modem_stats desc;
	struct powerinsight_modem_stats32 desc32;
	struct powerinsight_modem_event __user *dest;
	unsigned long flags;
	unsigned int start, count, initial;

	if (compat_layout) {
		if (copy_from_user(&desc32, arg, sizeof(desc32)))
			return -EFAULT;
		desc.capacity = desc32.capacity;
		desc.events = desc32.events;
	} else if (copy_from_user(&desc, arg, sizeof(desc))) {
		return -EFAULT;
	}
	if (desc.capacity > ARRAY_SIZE(events))
		return -EINVAL;
	dest = u64_to_user_ptr(desc.events);

	spin_lock_irqsave(&event_lock, flags);
	start = first;
	count = min(desc.capacity, queued);
	spin_unlock_irqrestore(&event_lock, flags);

	initial = min_t(unsigned int, count, ARRAY_SIZE(events) - start);
	if (initial && copy_to_user(dest, events + start, initial * sizeof(*dest)))
		return -EFAULT;
	if (count > initial && copy_to_user(dest + initial, events, (count - initial) * sizeof(*dest)))
		return -EFAULT;
	/* Both descriptors put count at offset 4. Commit after all user copies. */
	if (put_user(count, &((struct powerinsight_modem_stats __user *)arg)->count))
		return -EFAULT;

	spin_lock_irqsave(&event_lock, flags);
	first = (first + count) % ARRAY_SIZE(events);
	queued -= count;
	spin_unlock_irqrestore(&event_lock, flags);
	return 0;
}
