// SPDX-License-Identifier: GPL-2.0-only
/*
 * Generic page table allocator for IOMMUs.
 *
 * Copyright (C) 2014 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 */

#include <linux/bug.h>
#include <linux/qcom-io-pgtable.h>
#include <linux/kernel.h>
#include <linux/types.h>
#ifdef CONFIG_IO_PGTABLE_PAGE_ACCOUNTING
#include <linux/iommu.h>
#include <linux/debugfs.h>
#include <linux/atomic.h>
#include <linux/module.h>
#endif

static const struct qcom_io_pgtable_init_fns *
qcom_io_pgtable_init_table[QCOM_IO_PGTABLE_NUM_FMTS] = {
#ifdef CONFIG_IOMMU_IO_PGTABLE_LPAE
	[QCOM_ARM_32_LPAE_S1] = &qcom_io_pgtable_arm_32_lpae_s1_init_fns,
	[QCOM_ARM_32_LPAE_S2] = &qcom_io_pgtable_arm_32_lpae_s2_init_fns,
	[QCOM_ARM_64_LPAE_S1] = &qcom_io_pgtable_arm_64_lpae_s1_init_fns,
	[QCOM_ARM_64_LPAE_S2] = &qcom_io_pgtable_arm_64_lpae_s2_init_fns,
	[QCOM_ARM_MALI_LPAE] = &qcom_io_pgtable_arm_mali_lpae_init_fns,
#endif
#ifdef CONFIG_IOMMU_IO_PGTABLE_ARMV7S
	[QCOM_ARM_V7S] = &qcom_io_pgtable_arm_v7s_init_fns,
#endif
#ifdef CONFIG_IOMMU_IO_PGTABLE_FAST
	[QCOM_ARM_V8L_FAST] = &qcom_io_pgtable_av8l_fast_init_fns,
#endif
};

struct qcom_io_pgtable_ops *qcom_alloc_io_pgtable_ops(enum qcom_io_pgtable_fmt fmt,
					    struct qcom_io_pgtable_cfg *cfg,
					    void *cookie)
{
	struct qcom_io_pgtable *iop;
	const struct qcom_io_pgtable_init_fns *fns;

	if (fmt >= QCOM_IO_PGTABLE_NUM_FMTS)
		return NULL;

	fns = qcom_io_pgtable_init_table[fmt];
	if (!fns)
		return NULL;

	iop = fns->alloc(cfg, cookie);
	if (!iop)
		return NULL;

	iop->fmt	= fmt;
	iop->cookie	= cookie;
	iop->cfg	= *cfg;

	return &iop->ops;
}
EXPORT_SYMBOL_GPL(qcom_alloc_io_pgtable_ops);

/*
 * It is the IOMMU driver's responsibility to ensure that the page table
 * is no longer accessible to the walker by this point.
 */
void qcom_free_io_pgtable_ops(struct qcom_io_pgtable_ops *ops)
{
	struct qcom_io_pgtable *iop;

	if (!ops)
		return;

	iop = container_of(ops, struct qcom_io_pgtable, ops);
	qcom_io_pgtable_tlb_flush_all(iop);
	qcom_io_pgtable_init_table[iop->fmt]->free(iop);
}
EXPORT_SYMBOL_GPL(qcom_free_io_pgtable_ops);

#ifdef CONFIG_IO_PGTABLE_PAGE_ACCOUNTING
static struct dentry *qcom_io_pgtable_top;
static atomic_t pages_allocated;

static int qcom_io_pgtable_init(void)
{
	qcom_io_pgtable_top = debugfs_create_dir("qcom-io-pgtable", iommu_debugfs_dir);
	if (!qcom_io_pgtable_top)
		return -ENODEV;

	debugfs_create_atomic_t("pages", 0600, qcom_io_pgtable_top, &pages_allocated);

	return 0;
}
module_init(qcom_io_pgtable_init);

static void qcom_io_pgtable_exit(void)
{
	debugfs_remove_recursive(qcom_io_pgtable_top);
}
module_exit(qcom_io_pgtable_exit);

static void mod_pages_allocated(int nr_pages)
{
	atomic_add(nr_pages, &pages_allocated);
}
#else
static void mod_pages_allocated(int nr_pages)
{
}
#endif

void *qcom_io_pgtable_alloc_pages(struct qcom_io_pgtable_cfg *cfg, void *cookie,
			     int order, gfp_t gfp_mask)
{
	struct device *dev;
	struct page *p;
	void *page_addr;

	if (!cfg)
		return NULL;

	if (cfg->qcom_iommu_pgtable_ops && cfg->qcom_iommu_pgtable_ops->alloc_pgtable) {
		page_addr = cfg->qcom_iommu_pgtable_ops->alloc_pgtable(cookie, order,
							     gfp_mask);
		if (likely(page_addr))
			mod_pages_allocated(1 << order);

		return page_addr;
	}

	dev = cfg->iommu_dev;
	p =  alloc_pages_node(dev ? dev_to_node(dev) : NUMA_NO_NODE,
			      gfp_mask, order);
	if (!p)
		return NULL;

	mod_pages_allocated(1 << order);
	return page_address(p);
}

void qcom_io_pgtable_free_pages(struct qcom_io_pgtable_cfg *cfg, void *cookie, void *virt,
			   int order)
{
	if (!cfg)
		return;

	if (cfg->qcom_iommu_pgtable_ops && cfg->qcom_iommu_pgtable_ops->free_pgtable)
		cfg->qcom_iommu_pgtable_ops->free_pgtable(cookie, virt, order);
	else
		free_pages((unsigned long)virt, order);

	mod_pages_allocated(-(1 << order));
}
