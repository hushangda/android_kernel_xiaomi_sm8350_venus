// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 */

#include <linux/completion.h>
#include <linux/kref.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <uapi/linux/venus_cdsp_stats.h>
#include <linux/of.h>
#include <linux/device.h>
#include <linux/unaligned.h>
#include <linux/soc/qcom/smem.h>
#include <linux/soc/qcom/sysmon_subsystem_stats.h>

#define SYSMON_SMEM_ID					634
#define SYSMON_POWER_STATS_VERSIONID			0x1
#define SYSMON_POWER_STATS_FEATUREID			0x3

/**
 * sysmon_stats_query_power_residency() - * API to query requested
 * DSP subsystem power residency.On success, returns power residency
 * statistics in the given sysmon_smem_power_stats structure.
 */
int sysmon_stats_query_power_residency(enum dsp_id_t dsp_id,
					struct sysmon_smem_power_stats *sysmon_power_stats)
{
	const u8 *record;
	size_t remaining;

	if (!sysmon_power_stats || !dsp_id)
		return -EINVAL;
	record = qcom_smem_get(dsp_id, SYSMON_SMEM_ID, &remaining);
	if (IS_ERR(record))
		return PTR_ERR(record);

	while (remaining >= sizeof(u32)) {
		u32 header = get_unaligned_le32(record);
		size_t len = (header >> 16) & 0xfff;

		if (len < sizeof(header) || len > remaining)
			return -EBADMSG;
		if ((header >> 28) == SYSMON_POWER_STATS_FEATUREID) {
			if ((header & 0xffff) != SYSMON_POWER_STATS_VERSIONID)
				return -EPROTONOSUPPORT;
			if (len < sizeof(header) + sizeof(*sysmon_power_stats))
				return -EBADMSG;
			memcpy(sysmon_power_stats, record + sizeof(header),
			       sizeof(*sysmon_power_stats));
			return 0;
		}
		remaining -= len;
		record += len;
	}
	return -ENODATA;
}
EXPORT_SYMBOL(sysmon_stats_query_power_residency);

/* Older Lahaina firmware exposes this table through its signed CDSP
 * sysmondomain service. Request it only when a sysfs consumer needs it.
 */
struct cdsp_sample {
	struct kref ref;
	struct completion done;
	struct sysmon_smem_power_stats stats;
	unsigned long expires;
	u32 token;
	int status;
};

static DEFINE_MUTEX(cdsp_lock);
static DECLARE_WAIT_QUEUE_HEAD(cdsp_requests);
static struct cdsp_sample *cdsp_pending;
static struct sysmon_smem_power_stats cdsp_cache;
static unsigned long cdsp_cache_until;
static bool cdsp_cached;
static bool cdsp_connected;
static u32 cdsp_serial;
static u32 cdsp_ready;

static void cdsp_sample_free(struct kref *ref)
{
	kfree(container_of(ref, struct cdsp_sample, ref));
}

/* All pending readers hold their own references to this generation. */
static void cdsp_finish_locked(int status)
{
	struct cdsp_sample *sample = cdsp_pending;

	sample->status = status;
	cdsp_pending = NULL;
	WRITE_ONCE(cdsp_ready, 0);
	complete_all(&sample->done);
	kref_put(&sample->ref, cdsp_sample_free);
}

static int cdsp_query_provider(struct sysmon_smem_power_stats *stats)
{
	struct cdsp_sample *sample;
	long remaining, waited;
	int ret;

	mutex_lock(&cdsp_lock);
	if (!cdsp_connected) {
		ret = -ENODATA;
		goto unlock;
	}
	if (cdsp_cached && time_before(jiffies, cdsp_cache_until)) {
		*stats = cdsp_cache;
		ret = 0;
		goto unlock;
	}

	sample = cdsp_pending;
	if (sample && time_after_eq(jiffies, sample->expires)) {
		cdsp_finish_locked(-ETIMEDOUT);
		sample = NULL;
	}
	if (!sample) {
		sample = kzalloc(sizeof(*sample), GFP_KERNEL);
		if (!sample) {
			ret = -ENOMEM;
			goto unlock;
		}
		kref_init(&sample->ref);
		init_completion(&sample->done);
		sample->expires = jiffies + msecs_to_jiffies(3000);
		if (!++cdsp_serial)
			++cdsp_serial;
		sample->token = cdsp_serial;
		cdsp_pending = sample;
		WRITE_ONCE(cdsp_ready, sample->token);
		wake_up_interruptible(&cdsp_requests);
	}
	kref_get(&sample->ref);
	remaining = max_t(long, 1, (long)(sample->expires - jiffies));
	mutex_unlock(&cdsp_lock);

	waited = wait_for_completion_interruptible_timeout(&sample->done, remaining);
	mutex_lock(&cdsp_lock);
	if (!waited && cdsp_pending == sample)
		cdsp_finish_locked(-ETIMEDOUT);
	if (waited < 0) {
		ret = waited;
	} else {
		ret = sample->status;
		if (!ret)
			*stats = sample->stats;
	}
	kref_put(&sample->ref, cdsp_sample_free);
unlock:
	mutex_unlock(&cdsp_lock);
	return ret;
}

static int cdsp_provider_open(struct inode *inode, struct file *file)
{
	int ret = 0;

	if ((file->f_mode & (FMODE_READ | FMODE_WRITE)) != (FMODE_READ | FMODE_WRITE))
		return -EACCES;
	mutex_lock(&cdsp_lock);
	if (cdsp_connected)
		ret = -EBUSY;
	else
		cdsp_connected = true;
	mutex_unlock(&cdsp_lock);
	return ret;
}

static int cdsp_provider_release(struct inode *inode, struct file *file)
{
	mutex_lock(&cdsp_lock);
	cdsp_connected = false;
	cdsp_cached = false;
	if (cdsp_pending)
		cdsp_finish_locked(-EPIPE);
	mutex_unlock(&cdsp_lock);
	return 0;
}

static ssize_t cdsp_provider_read(struct file *file, char __user *buf,
				  size_t len, loff_t *offset)
{
	int ret;

	if (len < sizeof(cdsp_ready))
		return -EINVAL;
	for (;;) {
		mutex_lock(&cdsp_lock);
		if (cdsp_ready)
			break;
		mutex_unlock(&cdsp_lock);
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(cdsp_requests, READ_ONCE(cdsp_ready));
		if (ret)
			return ret;
	}
	if (copy_to_user(buf, &cdsp_ready, sizeof(cdsp_ready))) {
		ret = -EFAULT;
	} else {
		WRITE_ONCE(cdsp_ready, 0);
		ret = sizeof(cdsp_ready);
	}
	mutex_unlock(&cdsp_lock);
	return ret;
}

static int cdsp_decode(const struct venus_cdsp_stats_reply *reply,
		       struct sysmon_smem_power_stats *stats)
{
	unsigned int i;

	if (reply->version != VENUS_CDSP_STATS_VERSION)
		return -EPROTO;
	if (reply->status) {
		if (reply->count || (reply->status != -EIO && reply->status != -ENODATA &&
				     reply->status != -ETIMEDOUT))
			return -EBADMSG;
		return reply->status;
	}
	if (!reply->count || reply->count > ARRAY_SIZE(stats->clk_arr))
		return -EBADMSG;
	for (i = 0; i < reply->count; i++) {
		u64 seconds = div_u64(reply->active_us[i], USEC_PER_SEC);

		if (!reply->freq_khz[i] || reply->freq_khz[i] > 10000000 ||
		    (i && reply->freq_khz[i] <= reply->freq_khz[i - 1]) ||
		    seconds > U32_MAX)
			return -EBADMSG;
		stats->clk_arr[i] = reply->freq_khz[i];
		stats->active_time[i] = seconds;
	}
	return 0;
}

static ssize_t cdsp_provider_write(struct file *file, const char __user *buf,
				   size_t len, loff_t *offset)
{
	struct venus_cdsp_stats_reply reply;
	struct sysmon_smem_power_stats stats = {};
	int ret;

	if (len != sizeof(reply))
		return -EINVAL;
	if (copy_from_user(&reply, buf, sizeof(reply)))
		return -EFAULT;
	mutex_lock(&cdsp_lock);
	if (!cdsp_pending || cdsp_ready || cdsp_pending->token != reply.token) {
		ret = -ESTALE;
		goto out;
	}
	if (time_after_eq(jiffies, cdsp_pending->expires)) {
		cdsp_finish_locked(-ETIMEDOUT);
		ret = -ESTALE;
		goto out;
	}
	ret = cdsp_decode(&reply, &stats);
	if (!ret) {
		cdsp_cache = cdsp_pending->stats = stats;
		cdsp_cache_until = jiffies + msecs_to_jiffies(500);
		cdsp_cached = true;
	}
	cdsp_finish_locked(ret);
	ret = len;
out:
	mutex_unlock(&cdsp_lock);
	return ret;
}

static const struct file_operations cdsp_provider_fops = {
	.owner = THIS_MODULE,
	.open = cdsp_provider_open,
	.release = cdsp_provider_release,
	.read = cdsp_provider_read,
	.write = cdsp_provider_write,
};

static struct miscdevice cdsp_provider = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "venus_cdsp_stats",
	.fops = &cdsp_provider_fops,
	.mode = 0600,
};
static bool cdsp_provider_registered;

static ssize_t cdsp_power_stats_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct sysmon_smem_power_stats stats;
	int ret, i, len = 0;

	ret = sysmon_stats_query_power_residency(CDSP, &stats);
	if (ret == -ENOENT || ret == -ENODATA)
		ret = cdsp_query_provider(&stats);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(stats.clk_arr); i++) {
		if (stats.clk_arr[i])
			len += sysfs_emit_at(buf, len, "%u %u\n",
					     stats.clk_arr[i], stats.active_time[i]);
	}
	return len ? len : -ENODATA;
}
static DEVICE_ATTR_RO(cdsp_power_stats);

static struct attribute *sysmon_attrs[] = {
	&dev_attr_cdsp_power_stats.attr,
	NULL,
};
ATTRIBUTE_GROUPS(sysmon);

static const struct class sysmon_class = {
	.name = "class_subsystem_stats",
};

static struct device *sysmon_dev;

static int __init sysmon_stats_init(void)
{
	int ret;

	if (!of_machine_is_compatible("qcom,lahaina"))
		return 0;
	ret = class_register(&sysmon_class);
	if (ret)
		return ret;
	sysmon_dev = device_create_with_groups(&sysmon_class, NULL, 0, NULL,
					       sysmon_groups, "sysmon_subsystem_stats");
	if (IS_ERR(sysmon_dev)) {
		class_unregister(&sysmon_class);
		return PTR_ERR(sysmon_dev);
	}
	ret = misc_register(&cdsp_provider);
	if (ret)
		dev_warn(sysmon_dev, "CDSP RPC provider unavailable: %d\n", ret);
	else
		cdsp_provider_registered = true;
	return 0;
}
module_init(sysmon_stats_init);

static void __exit sysmon_stats_exit(void)
{
	if (cdsp_provider_registered)
		misc_deregister(&cdsp_provider);
	if (sysmon_dev) {
		device_unregister(sysmon_dev);
		class_unregister(&sysmon_class);
	}
}
module_exit(sysmon_stats_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("Qualcomm Technologies, Inc. Sysmon subsystem Stats driver");
