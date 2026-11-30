/*
 * Copyright (c) Xiaomi Technologies Co., Ltd. 2020. All rights reserved.
 * Copyright (C) 2021 XiaoMi, Inc.
 *
 * File name: oem_binder.c
 * Description: millet-binder-driver
 * Author: guchao1@xiaomi.com
 * Version: 1.0
 * Date:  2020/9/9
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/freezer.h>
#include <linux/ktime.h>
#include <linux/hrtimer.h>
#include <linux/proc_fs.h>
#include <linux/pid.h>
#include <trace/hooks/binder.h>
#include "../android/binder_internal.h"
#include "millet.h"

static void
__binder_sendto(struct millet_data *data, struct task_struct *dst,
		struct task_struct *src, int caller_tid, bool oneway, int code);

static struct hlist_head *millet_binder_procs;
static struct mutex *millet_binder_procs_lock;

static void
mi_binder_reply_hook(struct task_struct *dst, struct task_struct *src,
		int caller_tid, bool oneway, int code)
{
	struct millet_data data = {};

	if (!millet_is_active())
		return;

	if (unlikely(!dst || !src))
		return;

	get_task_struct(dst);
	if (task_uid(dst).val > frozen_uid_min) {
		put_task_struct(dst);
		return;
	}

	memset(&data, 0, sizeof(struct millet_data));
	data.pri[0] =  BINDER_REPLY;

	get_task_struct(src);
	__binder_sendto(&data, dst, src, caller_tid, oneway, code);
	put_task_struct(src);
	put_task_struct(dst);
}

static void
mi_binder_trans_hook(struct task_struct *dst, struct task_struct *src,
		int caller_tid, bool oneway, int code)
{
	struct millet_data data = {};

	if (!millet_is_active())
		return;

	if (unlikely(!dst || !src))
		return;

	get_task_struct(dst);
	if ((task_uid(dst).val <= frozen_uid_min)
			|| (dst->pid == src->pid)) {
		put_task_struct(dst);
		return;
	}

	memset(&data, 0, sizeof(struct millet_data));
	data.pri[0] =  BINDER_TRANS;

	get_task_struct(src);
	__binder_sendto(&data, dst, src, caller_tid, oneway, code);
	put_task_struct(src);
	put_task_struct(dst);
}

static void
mi_binder_wait4_hook(struct task_struct *dst, struct task_struct *src,
			int caller_tid, bool oneway, int code)
{
	struct millet_data data = {};

	if (!millet_is_active())
		return;

	if (unlikely(!dst || !src))
		return;

	get_task_struct(dst);
	if ((task_uid(dst).val > frozen_uid_min)
			|| (dst->pid == src->pid)) {
		put_task_struct(dst);
		return;
	}

	memset(&data, 0, sizeof(struct millet_data));
	data.pri[0] =  BINDER_THREAD_HAS_WORK;

	get_task_struct(src);
	__binder_sendto(&data, dst, src, caller_tid, oneway, code);
	put_task_struct(src);
	put_task_struct(dst);
}

static void
mi_binder_overflow_hook(struct task_struct *dst, struct task_struct *src,
		int caller_tid, bool oneway, int code)
{
	struct millet_data data = {};

	if (!millet_is_active())
		return;

	if (unlikely(!dst || !src))
		return;

	get_task_struct(dst);
	memset(&data, 0, sizeof(struct millet_data));
	data.pri[0] =  BINDER_BUFF_WARN;
	get_task_struct(src);
	__binder_sendto(&data, dst, src, caller_tid, oneway, code);
	put_task_struct(src);
	put_task_struct(dst);
}


static void
__binder_sendto(struct millet_data *data, struct task_struct *dst,
		struct task_struct *src, int caller_tid, bool oneway, int code)
{
	data->mod.k_priv.binder.trans.src_task = src;
	data->mod.k_priv.binder.trans.caller_tid = caller_tid;
	data->mod.k_priv.binder.trans.dst_task = dst;
	data->mod.k_priv.binder.trans.tf_oneway = oneway;
	data->mod.k_priv.binder.trans.code = code;
	millet_sendmsg(BINDER_TYPE, dst, data);
}

static void
mi_query_binder_st_hook(int uid, struct task_struct *tsk, int tid, int pid,
		enum BINDER_STAT reason)
{
	struct millet_data data = {};

	if (!millet_is_active())
		return;

	memset(&data, 0, sizeof(struct millet_data));

	data.uid = uid;
	data.mod.k_priv.binder.stat.task = tsk;
	data.mod.k_priv.binder.stat.tid = tid;
	data.mod.k_priv.binder.stat.pid = pid;
	data.mod.k_priv.binder.stat.reason = reason;
	millet_sendmsg(BINDER_ST_TYPE, tsk, &data);
}

static int binder_sendmsg(struct task_struct *tsk,
		struct millet_data *data, struct millet_sock *sk)
{
	int ret = 0;
	struct task_struct *src_task;
	struct task_struct *dst_task;

	if (!sk || !data || !tsk) {
		pr_err("%s input invalid\n", __FUNCTION__);
		return RET_ERR;
	}

	data->msg_type = MSG_TO_USER;
	data->owner = BINDER_TYPE;
	src_task = (struct task_struct *)data->mod.k_priv.binder.trans.src_task;
	data->mod.k_priv.binder.trans.caller_pid = task_pid_nr(src_task);
	data->mod.k_priv.binder.trans.caller_uid = task_uid(src_task).val;
	dst_task = (struct task_struct *)data->mod.k_priv.binder.trans.dst_task;
	data->mod.k_priv.binder.trans.dst_pid = task_pid_nr(dst_task);
	data->uid = task_uid(dst_task).val;

	if (frozen_task_group(tsk))
		ret = millet_sendto_user(tsk, data, sk);

	return ret;
}

static void binder_init_millet(struct millet_sock *sk)
{
	if (sk)
		sk->mod[BINDER_TYPE].monitor = BINDER_TYPE;
}

static int binder_st_sendmsg(struct task_struct *tsk,
		struct millet_data *data, struct millet_sock *sk)

{
	int ret = RET_OK;

	if (!sk || !data || !tsk) {
		pr_err("%s input invalid\n", __FUNCTION__);
		return RET_ERR;
	}

	data->msg_type = MSG_TO_USER;
	data->owner = BINDER_ST_TYPE;
	ret = millet_sendto_user(tsk, data, sk);

	return ret;
}

static void binder_st_init_millet(struct millet_sock *sk)
{
	if (sk)
		sk->mod[BINDER_ST_TYPE].monitor = BINDER_TYPE;
}

static enum BINDER_STAT millet_query_proc(struct binder_proc *proc, int uid)
{
	struct binder_thread *thread;
	struct binder_transaction *transaction;
	struct task_struct *task = NULL;
	struct rb_node *node;
	enum BINDER_STAT status = BINDER_IN_IDLE;
	int tid = 0, pid = 0;

	spin_lock(&proc->inner_lock);
	if (proc->tsk && !list_empty(&proc->todo)) {
		task = proc->tsk;
		tid = task_pid_nr(task);
		pid = task_tgid_nr(task);
		status = BINDER_PROC_IN_BUSY;
		goto found;
	}
	for (node = rb_first(&proc->threads); node; node = rb_next(node)) {
		thread = rb_entry(node, struct binder_thread, rb_node);
		if (!thread->task)
			continue;
		if (!list_empty(&thread->todo)) {
			task = thread->task;
			status = BINDER_THREAD_IN_BUSY;
		} else if (thread->transaction_stack) {
			transaction = thread->transaction_stack;
			spin_lock(&transaction->lock);
			if (transaction->to_thread == thread) {
				task = thread->task;
				status = BINDER_IN_TRANSACTION;
			}
			spin_unlock(&transaction->lock);
		}
		if (task) {
			tid = thread->pid;
			pid = task_tgid_nr(task);
			goto found;
		}
	}
found:
	if (task)
		get_task_struct(task);
	spin_unlock(&proc->inner_lock);
	if (task) {
		mi_query_binder_st_hook(uid, task, tid, pid, status);
		put_task_struct(task);
	}
	return status;
}

static void binder_recv_hook(void *data, unsigned int len)
{
	struct millet_userconf *payload = data;
	struct hlist_head *procs = READ_ONCE(millet_binder_procs);
	struct mutex *lock = READ_ONCE(millet_binder_procs_lock);
	struct binder_proc *proc;
	enum BINDER_STAT status = BINDER_IN_IDLE;
	int uid;

	if (len < sizeof(*payload) || !procs || !lock)
		return;
	uid = payload->mod.u_priv.binder_st.uid;
	mutex_lock(lock);
	hlist_for_each_entry(proc, procs, proc_node) {
		if (proc->tsk && task_uid(proc->tsk).val == uid &&
		    millet_query_proc(proc, uid) != BINDER_IN_IDLE)
			status = BINDER_IN_BUSY;
	}
	mutex_unlock(lock);
	mi_query_binder_st_hook(uid, current, 0, task_tgid_nr(current), status);
}

static void millet_binder_preset(void *unused, struct hlist_head *procs,
		struct mutex *lock, struct binder_proc *proc)
{
	WRITE_ONCE(millet_binder_procs, procs);
	WRITE_ONCE(millet_binder_procs_lock, lock);
}

static void millet_binder_trans(void *unused, struct binder_proc *target,
		struct binder_proc *proc, struct binder_thread *thread,
		struct binder_transaction_data *tr)
{
	if (target && proc && thread && tr)
		mi_binder_trans_hook(target->tsk, proc->tsk, thread->pid,
				     !!(tr->flags & TF_ONE_WAY), tr->code);
}

static void millet_binder_reply(void *unused, struct binder_proc *target,
		struct binder_proc *proc, struct binder_thread *thread,
		struct binder_transaction_data *tr)
{
	if (target && proc && thread && tr)
		mi_binder_reply_hook(target->tsk, proc->tsk, thread->pid,
				     !!(tr->flags & TF_ONE_WAY), tr->code);
}

static void millet_binder_wait(void *unused, bool do_proc_work,
		struct binder_thread *thread, struct binder_proc *proc)
{
	struct binder_transaction *transaction;
	struct task_struct *target = NULL;
	unsigned int flags = 0, code = 0;

	if (!millet_is_active() || !thread || !proc)
		return;
	/* The hook runs with proc->inner_lock; transaction links use t->lock. */
	transaction = thread->transaction_stack;
	if (!transaction)
		return;
	spin_lock(&transaction->lock);
	if (transaction->to_proc && transaction->to_proc->tsk) {
		target = transaction->to_proc->tsk;
		get_task_struct(target);
		flags = transaction->flags;
		code = transaction->code;
	}
	spin_unlock(&transaction->lock);
	if (target) {
		mi_binder_wait4_hook(target, proc->tsk, thread->pid,
				    !!(flags & TF_ONE_WAY), code);
		put_task_struct(target);
	}
}

static void millet_binder_buffer(void *unused, size_t size,
		size_t *free_async_space, int is_async, bool *should_fail)
{
	struct binder_alloc *alloc;
	struct task_struct *target;

	if (!millet_is_active() || !is_async || !free_async_space)
		return;
	if (*free_async_space >= WARN_AHEAD_MSGS *
	    (size + sizeof(struct binder_buffer)) &&
	    *free_async_space >= READ_ONCE(binder_warn_ahead_space))
		return;
	alloc = container_of(free_async_space, struct binder_alloc, free_async_space);
	target = find_get_task_by_vpid(alloc->pid);
	if (!target)
		return;
	mi_binder_overflow_hook(target, current, task_pid_nr(current), true, 0);
	put_task_struct(target);
}

static int __init millet_register_binder_hooks(void)
{
	int ret;

	ret = register_trace_android_vh_binder_preset(millet_binder_preset, NULL);
	if (ret)
		return ret;
	ret = register_trace_android_vh_binder_trans(millet_binder_trans, NULL);
	if (ret)
		goto preset;
	ret = register_trace_android_vh_binder_reply(millet_binder_reply, NULL);
	if (ret)
		goto trans;
	ret = register_trace_android_vh_binder_wait_for_work(millet_binder_wait, NULL);
	if (ret)
		goto reply;
	ret = register_trace_android_vh_binder_alloc_new_buf_locked(
		millet_binder_buffer, NULL);
	if (!ret)
		return 0;
	unregister_trace_android_vh_binder_wait_for_work(millet_binder_wait, NULL);
reply:
	unregister_trace_android_vh_binder_reply(millet_binder_reply, NULL);
trans:
	unregister_trace_android_vh_binder_trans(millet_binder_trans, NULL);
preset:
	unregister_trace_android_vh_binder_preset(millet_binder_preset, NULL);
	return ret;
}

static int __init init_millet_binder_drv(void)
{
	int ret;

	ret = register_millet_hook(BINDER_TYPE, NULL,
				  binder_sendmsg, binder_init_millet);
	if (ret)
		return ret;
	ret = register_millet_hook(BINDER_ST_TYPE, binder_recv_hook,
				  binder_st_sendmsg, binder_st_init_millet);
	if (ret)
		goto binder;
	ret = millet_register_binder_hooks();
	if (!ret)
		return 0;
	unregister_millet_hook(BINDER_ST_TYPE);
binder:
	unregister_millet_hook(BINDER_TYPE);
	return ret;
}

module_init(init_millet_binder_drv);
MODULE_LICENSE("GPL");
