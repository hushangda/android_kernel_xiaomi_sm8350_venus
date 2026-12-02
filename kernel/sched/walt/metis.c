// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi persistent VIP TID controls, backed by the native WALT MVP class. */
#include <linux/capability.h>
#include <linux/module.h>
#include <linux/pid.h>
#include <linux/sched/task.h>
#include <linux/security.h>

#include "walt.h"

/* Slots own task references. Identity follows a non-leader through exec's
 * TID exchange; a fork or a reused TID cannot inherit a registration.
 * Lock order is task rq -> slot lock. The exit callback only takes slot_lock.
 */
static DEFINE_RAW_SPINLOCK(slot_lock);
static struct task_struct *persist_vips[8];

static int change_slot(struct task_struct *task, bool enable)
{
	int i, empty = -1;

	lockdep_assert_held(&slot_lock);
	for (i = 0; i < ARRAY_SIZE(persist_vips); i++) {
		if (persist_vips[i] == task) {
			if (enable)
				return -EEXIST;
			persist_vips[i] = NULL;
			put_task_struct(task);
			return 0;
		}
		if (!persist_vips[i] && empty < 0)
			empty = i;
	}
	if (!enable)
		return -ENOENT;
	if (empty < 0)
		return -ENOSPC;
	get_task_struct(task);
	persist_vips[empty] = task;
	return 0;
}

void metis_persist_task_dead(struct task_struct *p)
{
	unsigned long flags;

	/* Called on the final switch, while the scheduler still owns p. */
	if (!walt_flag_test(p, WALT_METIS_PERSIST_VIP))
		return;
	raw_spin_lock_irqsave(&slot_lock, flags);
	change_slot(p, false);
	raw_spin_unlock_irqrestore(&slot_lock, flags);
}

static int update_task_vip(struct task_struct *p, bool enable)
{
	struct walt_task_struct *wts = task_walt(p);
	struct rq_flags rf;
	struct rq *rq;
	int ret;

	rq = task_rq_lock(p, &rf);
	if (READ_ONCE(p->flags) & PF_EXITING) {
		ret = -ESRCH;
		goto out;
	}
	if (READ_ONCE(p->__state) == TASK_NEW || READ_ONCE(walt_disabled) ||
	    !walt_flag_test(p, WALT_INIT)) {
		ret = -EAGAIN;
		goto out;
	}
	raw_spin_lock(&slot_lock);
	ret = change_slot(p, enable);
	raw_spin_unlock(&slot_lock);
	if (ret)
		goto out;

	walt_flag_set(p, WALT_METIS_PERSIST_VIP, enable);
	if (p->sched_class == &fair_sched_class && task_on_rq_queued(p) &&
	    !p->se.sched_delayed && wts->mvp_prio != walt_get_mvp_task_prio(p)) {
		update_rq_clock(rq);
		if (!list_empty(&wts->mvp_list))
			walt_cfs_deactivate_mvp_task(rq, p);
		walt_cfs_enqueue_task(rq, p);
		resched_curr(rq);
	}
out:
	task_rq_unlock(rq, p, &rf);
	return ret == -ENOENT ? 0 : ret;
}

static int write_vip_tid(const char *value, bool enable)
{
	struct task_struct *task;
	int tid, ret;

	ret = kstrtoint(value, 10, &tid);
	if (ret || tid <= 0)
		return ret ?: -EINVAL;
	task = find_get_task_by_vpid(tid);
	if (!task)
		return enable ? -ESRCH : 0;
	/* Android init writes its own TID before dropping UID for exec.
	 * DAC and SELinux guard the sysfs write and the scheduler operation.
	 */
	if ((task != current || !uid_eq(current_euid(), GLOBAL_ROOT_UID)) &&
	    !capable(CAP_SYS_NICE))
		ret = -EPERM;
	else if (task->flags & PF_KTHREAD)
		ret = -EPERM;
	else
		ret = security_task_setscheduler(task);
	if (!ret)
		ret = update_task_vip(task, enable);
	put_task_struct(task);
	return ret;
}

static int add_vip(const char *val, const struct kernel_param *kp)
{
	return write_vip_tid(val, true);
}

static int clear_vip(const char *val, const struct kernel_param *kp)
{
	return write_vip_tid(val, false);
}

static int show_vips(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	int i, n = 0;

	raw_spin_lock_irqsave(&slot_lock, flags);
	for (i = 0; i < ARRAY_SIZE(persist_vips); i++) {
		pid_t nr;

		if (!persist_vips[i])
			continue;
		nr = task_pid_vnr(persist_vips[i]);

		if (nr)
			n += sysfs_emit_at(buf, n, "%s%d", n ? " " : "", nr);
	}
	raw_spin_unlock_irqrestore(&slot_lock, flags);
	return n + sysfs_emit_at(buf, n, n ? "\n" : "empty\n");
}

static const struct kernel_param_ops add_ops = {
	.set = add_vip,
	.get = show_vips,
};
static const struct kernel_param_ops clear_ops = {
	.set = clear_vip,
};
module_param_cb(common_persist_vip_task, &add_ops, NULL, 0644);
module_param_cb(clear_persist_vip_task, &clear_ops, NULL, 0200);
MODULE_LICENSE("GPL");
