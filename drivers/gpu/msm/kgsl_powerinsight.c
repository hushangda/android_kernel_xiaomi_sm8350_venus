// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi PowerInsight GPU ioctls backed by the Venus KGSL counters. */

#include <linux/compat.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/msm_kgsl.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/venus_modem_wake.h>
#include <uapi/linux/venus_powerinsight.h>

#include "kgsl_powerinsight.h"

static_assert(sizeof(struct powerinsight_gpu_stats) == 484);

/* The Xiaomi HAL enables and reads a global sampler across separate opens. */
static DEFINE_MUTEX(stats_lock);
static struct miscdevice powerinsight;
static bool enabled;
static struct kgsl_gpu_freq_stat previous[POWERINSIGHT_GPU_FREQ_MAX_SIZE];

static int read_gpu_stats(void __user *argp)
{
	struct kgsl_gpu_freq_stat sample[POWERINSIGHT_GPU_FREQ_MAX_SIZE] = {};
	struct powerinsight_gpu_stats report = {};
	int ret, i;

	if (!enabled)
		return -EOPNOTSUPP;

	ret = kgsl_gpu_stat(sample, ARRAY_SIZE(sample));
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(sample); i++) {
		struct powerinsight_gpu_freq_info *entry;
		u64 active = sample[i].active_time;
		u64 idle = sample[i].idle_time;

		if (!sample[i].freq)
			continue;

		if (previous[i].freq == sample[i].freq) {
			/* Keep small cross-clock sampling corrections out of deltas. */
			sample[i].active_time = max(active, previous[i].active_time);
			sample[i].idle_time = max(idle, previous[i].idle_time);
			active = sample[i].active_time - previous[i].active_time;
			idle = sample[i].idle_time - previous[i].idle_time;
		}
		if (!active && !idle)
			continue;

		entry = &report.array[report.num++];
		entry->freq = sample[i].freq;
		entry->run_time = active;
		entry->idle_time = idle;
	}

	if (copy_to_user(argp, &report, sizeof(report)))
		return -EFAULT;
	memcpy(previous, sample, sizeof(previous));
	return 0;
}

static long powerinsight_ioctl(struct file *file, unsigned int cmd,
				unsigned long arg)
{
	void __user *argp = (void __user *)arg;
	u8 value;
	int ret;

	mutex_lock(&stats_lock);
	if (!powerinsight.parent) {
		ret = -ENODEV;
		goto unlock;
	}

	switch (cmd) {
#ifdef CONFIG_VENUS_POWERINSIGHT_MODEM
	case IOC_MODEM_INFO_GET:
		ret = venus_modem_wake_read(argp, false);
		break;
#ifdef CONFIG_COMPAT
	case IOC_MODEM_INFO_GET32:
		ret = in_compat_syscall() ? venus_modem_wake_read(argp, true) : -ENOTTY;
		break;
#endif
#endif
	case IOC_GPU_ENABLE:
		/* The ABI encodes an int, but Xiaomi reads one byte. */
		if (get_user(value, (u8 __user *)argp) || value > 1) {
			ret = -EFAULT;
			break;
		}
		if (!value)
			memset(previous, 0, sizeof(previous));
		enabled = value;
		ret = 0;
		break;
	case IOC_GPU_INFO_GET:
		ret = read_gpu_stats(argp);
		break;
	default:
		ret = -EINVAL;
	}
unlock:
	mutex_unlock(&stats_lock);
	return ret;
}

static const struct file_operations powerinsight_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = powerinsight_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ptr_ioctl,
#endif
};

static struct miscdevice powerinsight = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "powerinsight",
	.fops = &powerinsight_fops,
};

void kgsl_powerinsight_bind(struct device *dev)
{
	int ret;

	mutex_lock(&stats_lock);
	if (powerinsight.parent) {
		mutex_unlock(&stats_lock);
		return;
	}

	powerinsight.parent = dev;
	ret = misc_register(&powerinsight);
	if (ret) {
		powerinsight.parent = NULL;
		dev_warn(dev, "PowerInsight registration failed: %d\n", ret);
	}
	mutex_unlock(&stats_lock);
}

void kgsl_powerinsight_unbind(struct device *dev)
{
	mutex_lock(&stats_lock);
	if (powerinsight.parent != dev) {
		mutex_unlock(&stats_lock);
		return;
	}

	misc_deregister(&powerinsight);
	enabled = false;
	memset(previous, 0, sizeof(previous));
	powerinsight.parent = NULL;
	mutex_unlock(&stats_lock);
}
