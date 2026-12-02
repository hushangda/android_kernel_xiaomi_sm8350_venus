// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native system DMA heap large contiguous extents. These are normal
 * zeroed compound pages from the buddy allocator, NOT hugetlbfs pages.
 * No special CPU PMD mapping is claimed; existing DMA/IOMMU map and
 * release paths are unchanged. The vendor-only implementation is absent.
 */
#include <linux/atomic.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/mm.h>
#include <linux/sysfs.h>
#include "mi_extent_pool.h"

static bool large_enabled;
static atomic64_t large_attempts, large_success, large_pages, large_fail;

bool mi_dma_large_enabled(void)
{
	return READ_ONCE(large_enabled);
}
void mi_dma_large_account(unsigned int order, bool success)
{
	atomic64_inc(&large_attempts);
	if (success) {
		atomic64_inc(&large_success);
		atomic64_add(1UL << order, &large_pages);
	} else {
		atomic64_inc(&large_fail);
	}
}

static ssize_t enable_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(large_enabled));
}
static ssize_t enable_store(struct kobject *k, struct kobj_attribute *a,
			   const char *buf, size_t count)
{
	bool v;
	int ret = kstrtobool(buf, &v);

	if (ret)
		return ret;
	WRITE_ONCE(large_enabled, v);
	return count;
}
static ssize_t stat_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "mode: native_2MiB_compound\nattempts: %lld\nsuccess: %lld\n"
			  "allocated_pages: %lld\nfallback: %lld\n",
			  atomic64_read(&large_attempts), atomic64_read(&large_success),
			  atomic64_read(&large_pages), atomic64_read(&large_fail));
}
static struct kobj_attribute enable_attr = __ATTR_RW(enable);
static struct kobj_attribute stat_attr = __ATTR_RO(stat);
static struct attribute *large_attrs[] = {
	&enable_attr.attr, &stat_attr.attr, NULL,
};
static const struct attribute_group large_group = { .attrs = large_attrs };

static int __init mi_dmabuf_hugetlb_init(void)
{
	struct kobject *k;
	int ret;

	k = kobject_create_and_add("dmabuf_hugetlb", kernel_kobj);
	if (!k)
		return -ENOMEM;
	ret = sysfs_create_group(k, &large_group);
	if (ret)
		kobject_put(k);
	return ret;
}
late_initcall(mi_dmabuf_hugetlb_init);
