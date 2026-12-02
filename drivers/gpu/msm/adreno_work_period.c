// SPDX-License-Identifier: GPL-2.0-only
#include <linux/math64.h>
#include <linux/slab.h>
#include "adreno.h"
#include "adreno_work_period.h"

#define CREATE_TRACE_POINTS
#include "kgsl_gpu_work_trace.h"

#define WORK_PERIOD_NS (250ULL * NSEC_PER_MSEC)
#define DELIVERY_GRACE_NS (1500ULL * NSEC_PER_MSEC)
#define A660_GPU_ID 1

struct uid_period {
	struct list_head list;
	u64 start_ns;
	u64 active_ns;
	uid_t uid;
};

bool adreno_work_period_enabled(void)
{
	return trace_gpu_work_period_enabled();
}

static u64 period_start(u64 time_ns)
{
	return div64_u64(time_ns, WORK_PERIOD_NS) * WORK_PERIOD_NS;
}

static u64 ticks_to_ns(u64 ticks)
{
	/* The A660 always-on clock and its preemptible context view are 19.2 MHz. */
	return mul_u64_u32_div(ticks, 10000, 192);
}

static void add_active(struct adreno_dispatcher *dispatcher, uid_t uid,
		       u64 start_ns, u64 active_ns)
{
	struct uid_period *bin;
	struct list_head *pos;

	/* Bins are ordered by time even if different rings retire out of order. */
	list_for_each_prev(pos, &dispatcher->period_bins) {
		bin = list_entry(pos, struct uid_period, list);
		if (bin->start_ns < start_ns)
			break;
		if (bin->start_ns == start_ns && bin->uid == uid) {
			bin->active_ns = min(bin->active_ns + active_ns, WORK_PERIOD_NS);
			return;
		}
	}
	bin = kmalloc(sizeof(*bin), GFP_KERNEL);
	if (!bin)
		return;
	bin->uid = uid;
	bin->start_ns = start_ns;
	bin->active_ns = active_ns;
	list_add(&bin->list, pos);
}

void adreno_work_period_record(struct adreno_device *adreno_dev,
		struct kgsl_drawobj_cmd *cmdobj, u64 start, u64 end, u64 active)
{
	struct adreno_dispatcher *dispatcher = &adreno_dev->dispatcher;
	uid_t uid = DRAWOBJ(cmdobj)->context->proc_priv->uid;
	u64 now = ktime_get_raw_ns();
	u64 begin_ns, end_ns, elapsed_ns, active_ns, cursor, limit;

	lockdep_assert_held(&dispatcher->mutex);
	if (!adreno_work_period_enabled() || !active || !cmdobj->submit_raw_ns ||
	    start < cmdobj->submit_ticks || end <= start)
		return;
	/* The context register is sampled one packet after the global register. */
	if (active > end - start && active - (end - start) > 19200)
		return;
	if (cmdobj->submit_raw_ns > now)
		return;
	/* Guard against reset/stale profile data before converting hardware time. */
	if (end - cmdobj->submit_ticks >
	    mul_u64_u32_div(now - cmdobj->submit_raw_ns + NSEC_PER_MSEC, 192, 10000))
		return;

	begin_ns = cmdobj->submit_raw_ns + ticks_to_ns(start - cmdobj->submit_ticks);
	end_ns = min(now, cmdobj->submit_raw_ns + ticks_to_ns(end - cmdobj->submit_ticks));
	if (end_ns <= begin_ns)
		return;
	elapsed_ns = end_ns - begin_ns;
	active_ns = min(elapsed_ns, ticks_to_ns(active));
	/* A hung/replayed job can retire too late for Android's two-second deadline. */
	limit = now > DELIVERY_GRACE_NS ? period_start(now - DELIVERY_GRACE_NS) : 0;
	cursor = max3(begin_ns, dispatcher->period_complete_ns, limit);
	while (cursor < end_ns) {
		u64 bin = period_start(cursor);
		u64 next = min(end_ns, bin + WORK_PERIOD_NS);
		/* Only total active time is available across a preemption. Apportion
		 * a boundary-crossing draw over its real execution interval.
		 */
		u64 before = mul_u64_u64_div_u64(active_ns, cursor - begin_ns, elapsed_ns);
		u64 after = mul_u64_u64_div_u64(active_ns, next - begin_ns, elapsed_ns);

		if (after > before)
			add_active(dispatcher, uid, bin, after - before);
		cursor = next;
	}

	if (!list_empty(&dispatcher->period_bins))
		queue_delayed_work(system_highpri_wq, &dispatcher->period_flush,
				   msecs_to_jiffies(125));
}

static void flush_periods(struct work_struct *work)
{
	struct adreno_dispatcher *dispatcher = container_of(to_delayed_work(work),
			struct adreno_dispatcher, period_flush);
	struct adreno_device *adreno_dev = container_of(dispatcher, struct adreno_device,
			dispatcher);
	struct uid_period *bin, *tmp;
	u64 now, earliest, deadline;
	unsigned int i;

	mutex_lock(&dispatcher->mutex);
	now = ktime_get_raw_ns();
	earliest = now;
	/* Each ring submits and retires its queue in order. Hold completed windows
	 * while earlier GPU work can still contribute, up to the delivery deadline.
	 */
	for (i = 0; i < adreno_dev->num_ringbuffers; i++) {
		struct adreno_dispatcher_drawqueue *q = &adreno_dev->ringbuffers[i].dispatch_q;
		if (q->head != q->tail)
			earliest = min(earliest, q->cmd_q[q->head]->submit_raw_ns);
	}
	deadline = now > DELIVERY_GRACE_NS ? now - DELIVERY_GRACE_NS : 0;
	dispatcher->period_complete_ns = max(dispatcher->period_complete_ns,
					    period_start(max(earliest, deadline)));
	list_for_each_entry_safe(bin, tmp, &dispatcher->period_bins, list) {
		if (bin->start_ns >= dispatcher->period_complete_ns)
			break;
		trace_gpu_work_period(A660_GPU_ID, bin->uid, bin->start_ns,
				      bin->start_ns + WORK_PERIOD_NS, bin->active_ns);
		list_del(&bin->list);
		kfree(bin);
	}
	if (!list_empty(&dispatcher->period_bins))
		queue_delayed_work(system_highpri_wq, &dispatcher->period_flush,
				   msecs_to_jiffies(125));
	mutex_unlock(&dispatcher->mutex);
}

void adreno_work_period_init(struct adreno_dispatcher *dispatcher)
{
	INIT_LIST_HEAD(&dispatcher->period_bins);
	INIT_DELAYED_WORK(&dispatcher->period_flush, flush_periods);
}

void adreno_work_period_close(struct adreno_dispatcher *dispatcher)
{
	struct uid_period *bin, *tmp;

	disable_delayed_work_sync(&dispatcher->period_flush);
	mutex_lock(&dispatcher->mutex);
	list_for_each_entry_safe(bin, tmp, &dispatcher->period_bins, list) {
		list_del(&bin->list);
		kfree(bin);
	}
	mutex_unlock(&dispatcher->mutex);
}
