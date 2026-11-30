// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2017, 2019-2020 The Linux Foundation. All rights reserved.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/io.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/amba/bus.h>
#include <linux/topology.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/coresight.h>

#include "coresight-priv.h"
#include "apss_tgu.h"

#define tgu_writel(drvdata, val, off)	__raw_writel((val), drvdata->base + off)
#define tgu_readl(drvdata, off)		__raw_readl(drvdata->base + off)

#define TGU_LOCK(drvdata)						\
do {									\
	mb(); /* ensure configuration take effect before we lock it */	\
	tgu_writel(drvdata, 0x0, CORESIGHT_LAR);			\
} while (0)
#define TGU_UNLOCK(drvdata)						\
do {									\
	tgu_writel(drvdata, CORESIGHT_UNLOCK, CORESIGHT_LAR);		\
	mb(); /* ensure unlock take effect before we configure */	\
} while (0)

#define TGU_CONTROL			0x0000
#define TIMER0_STATUS			0x0004
#define COUNTER0_STATUS			0x000C
#define TGU_STATUS			0x0014
#define TIMER0_COMPARE_STEP(n)		(0x0040 + 0x1D8 * n)
#define COUNTER0_COMPARE_STEP(n)	(0x0048 + 0x1D8 * n)
#define GROUP_REG_STEP(grp, reg, step)	(0x0074 + 0x60 * grp + 0x4 * reg + \
								 0x1D8 * step)
#define CONDITION_DECODE_STEP(m, n)	(0x0050 + 0x4 * m + 0x1D8 * n)
#define CONDITION_SELECT_STEP(m, n)	(0x0060 + 0x4 * m + 0x1D8 * n)
#define GROUP0				0x0074
#define GROUP1				0x00D4
#define GROUP2				0x0134
#define GROUP3				0x0194
#define TGU_LAR				0x0FB0

#define MAX_GROUP_SETS			256
#define MAX_GROUPS			4
#define MAX_CONDITION_SETS		64
#define MAX_TIMER_COUNTER_SETS		8

/* Fixed register-layout bounds, independent of legacy DT index limits. */
#define TGU_MAX_STEPS			8
#define TGU_MAX_CONDITIONS		4
#define TGU_REGS_PER_GROUP		24

#define to_tgu_drvdata(c)		container_of(c, struct tgu_drvdata, tgu)

struct Trigger_group_data {
	unsigned long grpaddr;
	unsigned long value;
};

struct Trigger_condition_data {
	unsigned long condaddr;
	unsigned long value;
};

struct Trigger_select_data {
	unsigned long selectaddr;
	unsigned long value;
};

struct Trigger_timer_data {
	unsigned long timeraddr;
	unsigned long value;
};

struct Trigger_counter_data {
	unsigned long counteraddr;
	unsigned long value;
};
struct tgu_drvdata {
	void __iomem			*base;
	struct device			*dev;
	struct coresight_device		*csdev;
	struct clk			*clk;
	struct mutex			lock;
	u32				max_steps;
	u32				max_conditions;
	u32				max_regs;
	u32				max_timer_counter;
	struct Trigger_group_data	*grp_data;
	struct Trigger_condition_data	*condition_data;
	struct Trigger_select_data	*select_data;
	struct Trigger_timer_data	*timer_data;
	struct Trigger_counter_data	*counter_data;
	int				grp_refcnt;
	int				cond_refcnt;
	int				select_refcnt;
	int				timer_refcnt;
	int				counter_refcnt;
	bool				enable;
};

DEFINE_CORESIGHT_DEVLIST(tgu_devs, "tgu");

/* All configuration and runtime-PM state is serialized by drvdata->lock. */
static int tgu_parse_config(const char *buf, size_t size, unsigned int nr_index,
			    int *index, u32 *value)
{
	char *text, *cursor, *token;
	unsigned int count = 0;
	int ret = -EINVAL;

	if (!size || memchr(buf, '\0', size))
		return -EINVAL;
	text = kstrndup(buf, size, GFP_KERNEL);
	if (!text)
		return -ENOMEM;
	cursor = text;
	while ((token = strsep(&cursor, " \t\n\r\v\f"))) {
		if (!*token)
			continue;
		if (count < nr_index)
			ret = kstrtoint(token, 10, &index[count]);
		else if (count == nr_index)
			ret = kstrtou32(token, 16, value);
		else {
			ret = -EINVAL;
			goto out;
		}
		if (ret)
			goto out;
		count++;
	}
	ret = count == nr_index + 1 ? 0 : -EINVAL;
out:
	kfree(text);
	return ret;
}

static bool tgu_valid_step(struct tgu_drvdata *drvdata, int step)
{
	/* Keep the legacy DT maximum-index convention within the HW window. */
	return step >= 0 && step <= drvdata->max_steps && step < TGU_MAX_STEPS;
}

static ssize_t enable_tgu_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	unsigned long value;
	int ret = 0, i, j;

	if (!size || memchr(buf, '\0', size) || kstrtoul(buf, 16, &value))
		return -EINVAL;

	mutex_lock(&drvdata->lock);
	if (!value) {
		if (drvdata->enable) {
			TGU_UNLOCK(drvdata);
			tgu_writel(drvdata, 0, TGU_CONTROL);
			TGU_LOCK(drvdata);
			drvdata->enable = false;
			pm_runtime_put(drvdata->dev);
		}
		goto out;
	}

	/* One retained PM reference belongs to an enabled TGU, not each write. */
	if (!drvdata->enable) {
		ret = pm_runtime_resume_and_get(drvdata->dev);
		if (ret < 0)
			goto out;
	}

	TGU_UNLOCK(drvdata);
	tgu_writel(drvdata, 0, TGU_CONTROL);

	for (i = 0; i < drvdata->grp_refcnt; i++)
		tgu_writel(drvdata, drvdata->grp_data[i].value,
			   drvdata->grp_data[i].grpaddr);

	/* Decode slots end before the condition-select register block. */
	for (i = 0; i <= drvdata->max_conditions && i < TGU_MAX_CONDITIONS; i++)
		for (j = 0; j <= drvdata->max_steps; j++)
			tgu_writel(drvdata, 0x1000000, CONDITION_DECODE_STEP(i, j));

	for (i = 0; i < drvdata->cond_refcnt; i++)
		tgu_writel(drvdata, drvdata->condition_data[i].value,
			   drvdata->condition_data[i].condaddr);
	for (i = 0; i < drvdata->select_refcnt; i++)
		tgu_writel(drvdata, drvdata->select_data[i].value,
			   drvdata->select_data[i].selectaddr);
	for (i = 0; i < drvdata->timer_refcnt; i++)
		tgu_writel(drvdata, drvdata->timer_data[i].value,
			   drvdata->timer_data[i].timeraddr);
	for (i = 0; i < drvdata->counter_refcnt; i++)
		tgu_writel(drvdata, drvdata->counter_data[i].value,
			   drvdata->counter_data[i].counteraddr);

	tgu_writel(drvdata, 1, TGU_CONTROL);
	TGU_LOCK(drvdata);
	drvdata->enable = true;
out:
	mutex_unlock(&drvdata->lock);
	return ret < 0 ? ret : size;
}
static DEVICE_ATTR_WO(enable_tgu);

static ssize_t reset_tgu_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	unsigned long value;

	if (!size || memchr(buf, '\0', size) || kstrtoul(buf, 16, &value))
		return -EINVAL;
	/* Zero has always requested no reset; it must not drop a PM reference. */
	if (!value)
		return size;

	mutex_lock(&drvdata->lock);
	if (drvdata->enable) {
		TGU_UNLOCK(drvdata);
		tgu_writel(drvdata, 0, TGU_CONTROL);
		TGU_LOCK(drvdata);
		drvdata->enable = false;
		pm_runtime_put(drvdata->dev);
	}
	/* Inactive devices need no MMIO access to discard cached configuration. */
	drvdata->grp_refcnt = 0;
	drvdata->cond_refcnt = 0;
	drvdata->select_refcnt = 0;
	drvdata->timer_refcnt = 0;
	drvdata->counter_refcnt = 0;
	mutex_unlock(&drvdata->lock);
	return size;
}
static DEVICE_ATTR_WO(reset_tgu);

static ssize_t set_group_store(struct device *dev, struct device_attribute
					*attr, const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	int index[3], grp, reg, step;
	u32 value;
	int ret;

	ret = tgu_parse_config(buf, size, ARRAY_SIZE(index), index, &value);
	if (ret)
		return ret;
	grp = index[0];
	reg = index[1];
	step = index[2];
	if (grp < 0 || grp >= MAX_GROUPS || reg < 0 ||
	    reg > drvdata->max_regs || reg >= TGU_REGS_PER_GROUP ||
	    !tgu_valid_step(drvdata, step))
		return -EINVAL;

	mutex_lock(&drvdata->lock);
	if (drvdata->grp_refcnt >= MAX_GROUP_SETS) {
		ret = -EINVAL;
		goto out;
	}
	drvdata->grp_data[drvdata->grp_refcnt].grpaddr = GROUP_REG_STEP(grp, reg, step);
	drvdata->grp_data[drvdata->grp_refcnt].value = value;
	drvdata->grp_refcnt++;
out:
	mutex_unlock(&drvdata->lock);
	return ret ? ret : size;
}
static DEVICE_ATTR_WO(set_group);

static ssize_t set_condition_store(struct device *dev, struct device_attribute
					*attr, const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	int index[2], cond, step;
	u32 value;
	int ret;

	ret = tgu_parse_config(buf, size, ARRAY_SIZE(index), index, &value);
	if (ret)
		return ret;
	cond = index[0];
	step = index[1];
	if (cond < 0 || cond > drvdata->max_conditions || cond >= TGU_MAX_CONDITIONS ||
	    !tgu_valid_step(drvdata, step))
		return -EINVAL;

	mutex_lock(&drvdata->lock);
	if (drvdata->cond_refcnt >= MAX_CONDITION_SETS) {
		ret = -EINVAL;
		goto out;
	}
	drvdata->condition_data[drvdata->cond_refcnt].condaddr = CONDITION_DECODE_STEP(cond, step);
	drvdata->condition_data[drvdata->cond_refcnt].value = value;
	drvdata->cond_refcnt++;
out:
	mutex_unlock(&drvdata->lock);
	return ret ? ret : size;
}
static DEVICE_ATTR_WO(set_condition);

static ssize_t set_select_store(struct device *dev, struct device_attribute
					*attr, const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	int index[2], select, step;
	u32 value;
	int ret;

	ret = tgu_parse_config(buf, size, ARRAY_SIZE(index), index, &value);
	if (ret)
		return ret;
	select = index[0];
	step = index[1];
	if (select < 0 || select > drvdata->max_conditions || select >= TGU_MAX_CONDITIONS ||
	    !tgu_valid_step(drvdata, step))
		return -EINVAL;

	mutex_lock(&drvdata->lock);
	if (drvdata->select_refcnt >= MAX_CONDITION_SETS) {
		ret = -EINVAL;
		goto out;
	}
	drvdata->select_data[drvdata->select_refcnt].selectaddr = CONDITION_SELECT_STEP(select, step);
	drvdata->select_data[drvdata->select_refcnt].value = value;
	drvdata->select_refcnt++;
out:
	mutex_unlock(&drvdata->lock);
	return ret ? ret : size;
}
static DEVICE_ATTR_WO(set_select);

static ssize_t set_timer_store(struct device *dev, struct device_attribute
					*attr, const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	int step;
	u32 value;
	int ret;

	ret = tgu_parse_config(buf, size, 1, &step, &value);
	if (ret)
		return ret;
	if (!tgu_valid_step(drvdata, step) || step > drvdata->max_timer_counter)
		return -EINVAL;

	mutex_lock(&drvdata->lock);
	if (drvdata->timer_refcnt >= MAX_TIMER_COUNTER_SETS) {
		ret = -EINVAL;
		goto out;
	}
	drvdata->timer_data[drvdata->timer_refcnt].timeraddr = TIMER0_COMPARE_STEP(step);
	drvdata->timer_data[drvdata->timer_refcnt].value = value;
	drvdata->timer_refcnt++;
out:
	mutex_unlock(&drvdata->lock);
	return ret ? ret : size;
}
static DEVICE_ATTR_WO(set_timer);

static ssize_t set_counter_store(struct device *dev, struct device_attribute
					*attr, const char *buf, size_t size)
{
	struct tgu_drvdata *drvdata = dev_get_drvdata(dev->parent);
	int step;
	u32 value;
	int ret;

	ret = tgu_parse_config(buf, size, 1, &step, &value);
	if (ret)
		return ret;
	if (!tgu_valid_step(drvdata, step) || step > drvdata->max_timer_counter)
		return -EINVAL;

	mutex_lock(&drvdata->lock);
	if (drvdata->counter_refcnt >= MAX_TIMER_COUNTER_SETS) {
		ret = -EINVAL;
		goto out;
	}
	drvdata->counter_data[drvdata->counter_refcnt].counteraddr = COUNTER0_COMPARE_STEP(step);
	drvdata->counter_data[drvdata->counter_refcnt].value = value;
	drvdata->counter_refcnt++;
out:
	mutex_unlock(&drvdata->lock);
	return ret ? ret : size;
}
static DEVICE_ATTR_WO(set_counter);

static struct attribute *tgu_attrs[] = {
	&dev_attr_enable_tgu.attr,
	&dev_attr_reset_tgu.attr,
	&dev_attr_set_group.attr,
	&dev_attr_set_condition.attr,
	&dev_attr_set_select.attr,
	&dev_attr_set_timer.attr,
	&dev_attr_set_counter.attr,
	NULL,
};

static struct attribute_group tgu_attr_grp = {
	.attrs = tgu_attrs,
};

static const struct attribute_group *tgu_attr_grps[] = {
	&tgu_attr_grp,
	NULL,
};

static int tgu_probe(struct amba_device *adev, const struct amba_id *id)
{
	int ret = 0;
	struct device *dev = &adev->dev;
	struct coresight_platform_data *pdata;
	struct tgu_drvdata *drvdata;
	struct coresight_desc desc = { 0 };
	const char *name;

	desc.name = coresight_alloc_device_name(&tgu_devs, dev);
	if (!desc.name)
		return -ENOMEM;

	drvdata = devm_kzalloc(dev, sizeof(*drvdata), GFP_KERNEL);
	if (!drvdata)
		return -ENOMEM;

	drvdata->dev = &adev->dev;

	dev_set_drvdata(dev, drvdata);

	drvdata->base = devm_ioremap_resource(dev, &adev->res);
	if (IS_ERR(drvdata->base))
		return PTR_ERR(drvdata->base);

	mutex_init(&drvdata->lock);

	ret = of_property_read_u32(adev->dev.of_node, "tgu-steps",
						&drvdata->max_steps);
	if (ret)
		return -EINVAL;

	ret = of_property_read_u32(adev->dev.of_node, "tgu-conditions",
						&drvdata->max_conditions);
	if (ret)
		return -EINVAL;

	ret = of_property_read_u32(adev->dev.of_node, "tgu-regs",
							&drvdata->max_regs);
	if (ret)
		return -EINVAL;

	ret = of_property_read_u32(adev->dev.of_node, "tgu-timer-counters",
						&drvdata->max_timer_counter);
	if (ret)
		return -EINVAL;

	/* Reject DT bounds that could escape a step block or the mapped window. */
	if (drvdata->max_steps >= TGU_MAX_STEPS ||
	    drvdata->max_conditions > TGU_MAX_CONDITIONS ||
	    drvdata->max_regs >= TGU_REGS_PER_GROUP ||
	    drvdata->max_timer_counter > MAX_TIMER_COUNTER_SETS ||
	    resource_size(&adev->res) < CORESIGHT_LAR + sizeof(u32))
		return dev_err_probe(dev, -EINVAL, "invalid TGU register bounds\n");

	/* Alloc memory for Grps, Conditions and Steps */
	drvdata->grp_data = devm_kzalloc(dev, MAX_GROUP_SETS *
				       sizeof(*drvdata->grp_data),
				       GFP_KERNEL);
	if (!drvdata->grp_data)
		return -ENOMEM;

	drvdata->condition_data = devm_kzalloc(dev, MAX_CONDITION_SETS *
				       sizeof(*drvdata->condition_data),
				       GFP_KERNEL);

	if (!drvdata->condition_data)
		return -ENOMEM;

	drvdata->select_data = devm_kzalloc(dev, MAX_CONDITION_SETS *
				       sizeof(*drvdata->select_data),
				       GFP_KERNEL);
	if (!drvdata->select_data)
		return -ENOMEM;

	drvdata->timer_data = devm_kzalloc(dev, MAX_TIMER_COUNTER_SETS *
				       sizeof(*drvdata->timer_data),
				       GFP_KERNEL);
	if (!drvdata->timer_data)
		return -ENOMEM;

	drvdata->counter_data = devm_kzalloc(dev, MAX_TIMER_COUNTER_SETS *
				       sizeof(*drvdata->counter_data),
				       GFP_KERNEL);
	if (!drvdata->counter_data)
		return -ENOMEM;

	ret = of_property_read_string(dev->of_node, "coresight-name", &name);
	if (ret)
		return dev_err_probe(dev, ret, "missing or invalid coresight-name\n");
	if (!name[0])
		return dev_err_probe(dev, -EINVAL, "empty coresight-name\n");

	drvdata->enable = false;

	pdata = coresight_get_platform_data(dev);
	if (IS_ERR(pdata))
		return PTR_ERR(pdata);
	adev->dev.platform_data = pdata;

	desc.type = CORESIGHT_DEV_TYPE_HELPER;
	desc.subtype.helper_subtype = CORESIGHT_DEV_SUBTYPE_HELPER_TGU;
	desc.pdata = adev->dev.platform_data;
	desc.dev = &adev->dev;
	desc.groups = tgu_attr_grps;
	drvdata->csdev = coresight_register(&desc);
	if (IS_ERR(drvdata->csdev))
		return PTR_ERR(drvdata->csdev);

	if (!strcmp(name, "coresight-tgu-apss")) {
		ret = register_interrupt_handler(dev);
		if (ret)
			goto unregister_coresight;
	}

	pm_runtime_put(&adev->dev);
	dev_dbg(dev, "TGU initialized\n");
	return 0;
unregister_coresight:
	coresight_unregister(drvdata->csdev);
	/* AMBA rolls back its runtime-PM reference when probe fails. */
	return ret;
}

static struct amba_id tgu_ids[] = {
	{
		.id	=	0x0003b999,
		.mask	=	0x0003ffff,
		.data	=	"TGU",
	},
	{ 0, 0, NULL },
};

static struct amba_driver tgu_driver = {
	.drv = {
		.name			=	"coresight-tgu",
		.owner			=	THIS_MODULE,
		.suppress_bind_attrs	=	true,
	},
	.probe		=	tgu_probe,
	.id_table	=	tgu_ids,
};

builtin_amba_driver(tgu_driver);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("CoreSight TGU driver");
