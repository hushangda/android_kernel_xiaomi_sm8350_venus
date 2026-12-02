// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi ROM control for the native read fault-around path. */
#include <linux/moduleparam.h>
#include <linux/kstrtox.h>
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/types.h>

static unsigned int mi_fault_around = 1;

bool mi_fault_around_enabled(void);
bool mi_fault_around_enabled(void)
{
	return READ_ONCE(mi_fault_around) != 0;
}

static int fault_around_set(const char *val, const struct kernel_param *kp)
{
	unsigned int enable;
	int ret = kstrtouint(val, 0, &enable);

	if (ret)
		return ret;
	if (enable > 1)
		return -EINVAL;
	WRITE_ONCE(mi_fault_around, enable);
	return 0;
}

static const struct kernel_param_ops fault_around_ops = {
	.set = fault_around_set,
	.get = param_get_uint,
};
module_param_cb(fault_around, &fault_around_ops, &mi_fault_around, 0644);
