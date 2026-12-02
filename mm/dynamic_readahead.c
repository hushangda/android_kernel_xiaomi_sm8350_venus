// SPDX-License-Identifier: GPL-2.0-only
/* Per-UID exclusions for Xiaomi's file-backed read fault-around policy. */
#include <linux/cred.h>
#include <linux/kstrtox.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/sched.h>
#include <linux/xarray.h>
#include "internal.h"

static DEFINE_XARRAY(disabled_uids);
/* The ROM rebuilds one Android user's package list (100000 possible IDs).
 * Keep full Linux UIDs as keys so different users never alias each other.
 */
#define MAX_DISABLED_UIDS 100000
static unsigned int nr_disabled_uids;

bool mi_fault_around_enabled(struct mm_struct *mm)
{
	kuid_t uid;

	if (xa_empty(&disabled_uids))
		return true;

	if (likely(current->mm == mm)) {
		uid = current_uid();
	} else {
#ifdef CONFIG_MEMCG
		struct task_struct *owner;

		rcu_read_lock();
		owner = rcu_dereference(mm->owner);
		uid = owner ? task_uid(owner) : INVALID_UID;
		rcu_read_unlock();
#else
		return true;
#endif
	}

	return !xa_load(&disabled_uids, __kuid_val(uid));
}

static int fault_around_set(const char *val, const struct kernel_param *kp)
{
	unsigned int uid;
	void *old;
	int ret;

	ret = kstrtouint(val, 10, &uid);
	if (ret)
		return ret;
	if (uid > INT_MAX)
		return -ERANGE;

	/* Each FileWriter flush issues one write. Zero clears the previous
	 * exclusions; each following write adds a UID. The parameter core
	 * serializes writers, and XArray lookups on the fault path use RCU.
	 */
	if (!uid) {
		xa_destroy(&disabled_uids);
		nr_disabled_uids = 0;
		return 0;
	}
	if (xa_load(&disabled_uids, uid))
		return 0;
	if (nr_disabled_uids >= MAX_DISABLED_UIDS)
		return -ENOSPC;

	old = xa_store(&disabled_uids, uid, xa_mk_value(1), GFP_KERNEL_ACCOUNT);
	if (xa_is_err(old))
		return xa_err(old);
	nr_disabled_uids++;
	return 0;
}

static int fault_around_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%u\n", !xa_load(&disabled_uids,
					      __kuid_val(current_uid())));
}

static const struct kernel_param_ops fault_around_ops = {
	.set = fault_around_set,
	.get = fault_around_get,
};
module_param_cb(fault_around, &fault_around_ops, NULL, 0664);
