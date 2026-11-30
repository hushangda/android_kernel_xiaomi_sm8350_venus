// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2018 Linaro Limited, All rights reserved.
 * Author: Mike Leach <mike.leach@linaro.org>
 */

#include <linux/amba/bus.h>
#include <linux/atomic.h>
#include <linux/bits.h>
#include <linux/coresight.h>
#include <linux/coresight-cti-tmc.h>
#include <linux/export.h>
#include <linux/limits.h>
#include <linux/cpu.h>
#include <linux/cpu_pm.h>
#include <linux/cpuhotplug.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/smp.h>
#include <linux/spinlock.h>

#include "coresight-priv.h"
#include "coresight-cti.h"

/*
 * CTI devices can be associated with a PE, or be connected to CoreSight
 * hardware. We have a list of all CTIs irrespective of CPU bound or
 * otherwise.
 *
 * We assume that the non-CPU CTIs are always powered as we do with sinks etc.
 *
 * We leave the client to figure out if all the CTIs are interconnected with
 * the same CTM, in general this is the case but does not always have to be.
 */

/* net of CTI devices connected via CTM */
static LIST_HEAD(ect_net);

/* protect the list */
static DEFINE_MUTEX(ect_mutex);

#define csdev_to_cti_drvdata(csdev)	\
	dev_get_drvdata(csdev->dev.parent)

/* power management handling */
static int nr_cti_cpu;
static DEFINE_MUTEX(cti_pm_mutex);

#define CTI_LEGACY_PERIPHID	0x0003b966
#define CTI_LEGACY_PERIPHID_MASK	0x0003ffff

/* quick lookup list for CPU bound CTIs when power handling */
static struct cti_drvdata *cti_cpu_drvdata[NR_CPUS];

/*
 * CTI naming. CTI bound to cores will have the name cti_cpu<N> where
 * N is the CPU ID. System CTIs will have the name cti_sys<I> where I
 * is an index allocated by order of discovery.
 *
 * CTI device name list - for CTI not bound to cores.
 */
DEFINE_CORESIGHT_DEVLIST(cti_sys_devs, "cti_sys");

static int cti_legacy_init_locked(struct device *dev, struct cti_drvdata *drvdata);

/* write set of regs to hardware - call with spinlock claimed */
void cti_write_all_hw_regs(struct cti_drvdata *drvdata)
{
	struct cti_config *config = &drvdata->config;
	int i;

	CS_UNLOCK(drvdata->base);

	/* disable CTI before writing registers */
	writel_relaxed(0, drvdata->base + CTICONTROL);

	/* write the CTI trigger registers */
	for (i = 0; i < config->nr_trig_max; i++) {
		writel_relaxed(config->ctiinen[i], drvdata->base + CTIINEN(i));
		writel_relaxed(config->ctiouten[i],
			       drvdata->base + CTIOUTEN(i));
	}

	/* other regs */
	writel_relaxed(config->ctigate, drvdata->base + CTIGATE);
	/* The legacy BSP never programs this implementation-defined register. */
	if (!drvdata->legacy)
		writel_relaxed(config->asicctl, drvdata->base + ASICCTL);
	writel_relaxed(config->ctiappset, drvdata->base + CTIAPPSET);

	/* re-enable CTI */
	writel_relaxed(1, drvdata->base + CTICONTROL);

	CS_LOCK(drvdata->base);
}

/* write regs to hardware and enable */
static int cti_enable_hw(struct device *dev, struct cti_drvdata *drvdata)
{
	struct cti_config *config = &drvdata->config;
	unsigned long flags;
	int rc = 0;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);

	if (!cti_hw_ready(drvdata)) {
		rc = cti_legacy_init_locked(dev, drvdata);
		if (rc)
			goto cti_err_not_enabled;
	}

	if (config->enable_req_count == INT_MAX) {
		rc = -EOVERFLOW;
		goto cti_err_not_enabled;
	}

	/* no need to do anything if enabled or unpowered*/
	if (config->hw_enabled || !config->hw_powered)
		goto cti_state_unchanged;

	/* claim the device */
	rc = coresight_claim_device(drvdata->csdev);
	if (rc)
		goto cti_err_not_enabled;

	cti_write_all_hw_regs(drvdata);

	config->hw_enabled = true;
	drvdata->config.enable_req_count++;
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return rc;

cti_state_unchanged:
	drvdata->config.enable_req_count++;

	/* cannot enable due to error */
cti_err_not_enabled:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return rc;
}

/* re-enable CTI on CPU when using CPU hotplug */
static void cti_cpuhp_enable_hw(struct cti_drvdata *drvdata)
{
	unsigned long flags;
	struct cti_config *config = &drvdata->config;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	config->hw_powered = true;

	/* no need to do anything if no enable request */
	if (!drvdata->config.enable_req_count)
		goto cti_hp_not_enabled;

	/* try to claim the device */
	if (coresight_claim_device(drvdata->csdev))
		goto cti_hp_not_enabled;

	cti_write_all_hw_regs(drvdata);
	config->hw_enabled = true;
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return;

	/* did not re-enable due to no claim / no request */
cti_hp_not_enabled:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
}

/* disable hardware */
static int cti_disable_hw(struct cti_drvdata *drvdata)
{
	unsigned long flags;
	struct cti_config *config = &drvdata->config;
	struct coresight_device *csdev = drvdata->csdev;
	int ret = 0;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);

	/* don't allow negative refcounts, return an error */
	if (!drvdata->config.enable_req_count) {
		ret = -EINVAL;
		goto cti_not_disabled;
	}

	/* check refcount - disable on 0 */
	if (--drvdata->config.enable_req_count > 0)
		goto cti_not_disabled;

	/* no need to do anything if disabled or cpu unpowered */
	if (!config->hw_enabled || !config->hw_powered)
		goto cti_not_disabled;

	CS_UNLOCK(drvdata->base);

	/* disable CTI */
	writel_relaxed(0, drvdata->base + CTICONTROL);
	config->hw_enabled = false;

	coresight_disclaim_device_unlocked(csdev);
	CS_LOCK(drvdata->base);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return ret;

	/* not disabled this call */
cti_not_disabled:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return ret;
}

void cti_write_single_reg(struct cti_drvdata *drvdata, int offset, u32 value)
{
	CS_UNLOCK(drvdata->base);
	writel_relaxed(value, drvdata->base + offset);
	CS_LOCK(drvdata->base);
}

void cti_write_intack(struct device *dev, u32 ackval)
{
	unsigned long flags;
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_config *config = &drvdata->config;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	/* write if enabled */
	if (cti_active(config))
		cti_write_single_reg(drvdata, CTIINTACK, ackval);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
}

/*
 * Look at the HW DEVID register for some of the HW settings.
 * DEVID[15:8] - max number of in / out triggers.
 */
#define CTI_DEVID_MAXTRIGS(devid_val) ((int) BMVAL(devid_val, 8, 15))

/* DEVID[19:16] - number of CTM channels */
#define CTI_DEVID_CTMCHANNELS(devid_val) ((int) BMVAL(devid_val, 16, 19))

static int cti_set_default_config(struct device *dev,
				  struct cti_drvdata *drvdata)
{
	struct cti_config *config = &drvdata->config;
	int nr_trigs, nr_channels;
	u32 devid;

	devid = readl_relaxed(drvdata->base + CORESIGHT_DEVID);
	nr_trigs = CTI_DEVID_MAXTRIGS(devid);
	if (drvdata->legacy) {
		/* Legacy DEVID exposes the channel count in bits [21:16]. */
		nr_channels = BMVAL(devid, 16, 21);
		if (!nr_trigs || nr_trigs > CTIINOUTEN_MAX ||
		    !nr_channels || nr_channels > 32)
			return dev_err_probe(dev, -EINVAL,
					     "Invalid legacy CTI DEVID %#x\n", devid);
	} else {
		if (nr_trigs > CTIINOUTEN_MAX) {
			dev_warn_once(dev,
				      "Limiting HW MaxTrig value(%d) to driver max(%d)\n",
				      nr_trigs, CTIINOUTEN_MAX);
			nr_trigs = CTIINOUTEN_MAX;
		}
		nr_channels = CTI_DEVID_CTMCHANNELS(devid);
	}

	/* Do not publish invalid/partial hardware capabilities on an error. */
	config->nr_trig_max = nr_trigs;
	config->nr_ctm_channels = nr_channels;
	config->trig_filter_enable = true;
	config->ctigate = GENMASK(nr_channels - 1, 0);
	config->enable_req_count = 0;
	return 0;
}

/* Caller holds the CTI lock and a successful AMBA parent runtime PM reference. */
static int cti_legacy_init_locked(struct device *dev, struct cti_drvdata *drvdata)
{
	struct cti_trig_con *con = drvdata->deferred_con;
	struct csdev_access access = CSDEV_ACCESS_IOMEM(drvdata->base);
	u32 auth, mask;
	int ret;

	if (cti_hw_ready(drvdata))
		return 0;
	if (!con)
		return -EINVAL;

	/* Authentication gates individual triggers; keep its real state visible. */
	auth = readl_relaxed(drvdata->base + CORESIGHT_AUTHSTATUS);
	dev_info(dev, "Legacy CTI AUTHSTATUS=%#x (hardware trigger gating)\n", auth);
	ret = cti_set_default_config(dev, drvdata);
	if (ret)
		return ret;

	mask = GENMASK(drvdata->config.nr_trig_max - 1, 0);
	con->con_in->nr_sigs = drvdata->config.nr_trig_max;
	con->con_out->nr_sigs = drvdata->config.nr_trig_max;
	con->con_in->used_mask = mask;
	con->con_out->used_mask = mask;
	drvdata->config.trig_in_use = mask;
	drvdata->config.trig_out_use = mask;
	coresight_clear_self_claim_tag(&access);

	/* Readers must acquire this before taking a count/mask snapshot. */
	smp_store_release(&drvdata->hw_initialized, true);
	return 0;
}

/* For register attributes whose caller already holds the AMBA parent PM vote. */
int cti_prepare_hw(struct device *dev)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	unsigned long flags;
	int ret;

	if (cti_hw_ready(drvdata))
		return 0;
	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	ret = cti_legacy_init_locked(dev->parent, drvdata);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return ret;
}

/* Sleepable entry for sysfs requests that need real hardware capabilities. */
int cti_sysfs_prepare(struct device *dev)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	int ret;

	if (cti_hw_ready(drvdata))
		return 0;
	ret = pm_runtime_resume_and_get(dev->parent);
	if (ret < 0)
		return ret;
	ret = cti_prepare_hw(dev);
	pm_runtime_put(dev->parent);
	return ret;
}

/*
 * GPIO state changes are sleepable and belong to configuration requests, not
 * to probe, capability reads, or the atomic CoreSight helper-enable callback.
 */
static struct cti_gpio_route *
cti_gpio_for_trigger(struct cti_drvdata *drvdata, enum cti_trig_dir dir, u32 trigger)
{
	struct cti_gpio_route *route;

	if (!drvdata->legacy)
		return NULL;
	route = dir == CTI_TRIG_IN ? &drvdata->gpio_in : &drvdata->gpio_out;
	return route->trig >= 0 && route->trig == trigger ? route : NULL;
}

static void cti_gpio_release(struct cti_gpio_route *route)
{
	if (route->pctrl) {
		pinctrl_put(route->pctrl);
		WRITE_ONCE(route->pctrl, NULL);
	}
}

static int cti_gpio_select(struct device *dev, struct cti_drvdata *drvdata,
			  struct cti_gpio_route *route)
{
	struct pinctrl_state *state;
	struct pinctrl *pctrl;
	const char *name;
	int ret;

	if (!route || route->pctrl)
		return 0;
	if (!IS_ENABLED(CONFIG_PINCTRL))
		return -EOPNOTSUPP;
	pctrl = pinctrl_get(dev);
	if (IS_ERR(pctrl))
		return PTR_ERR(pctrl);
	name = route == &drvdata->gpio_in ? "cti-trigin-pctrl" : "cti-trigout-pctrl";
	state = pinctrl_lookup_state(pctrl, name);
	if (IS_ERR(state)) {
		ret = PTR_ERR(state);
		goto put;
	}
	ret = pinctrl_select_state(pctrl, state);
	if (ret)
		goto put;
	WRITE_ONCE(route->pctrl, pctrl);
	return 0;
put:
	pinctrl_put(pctrl);
	return ret;
}

static void cti_gpio_release_if_unused(struct cti_drvdata *drvdata,
				      struct cti_gpio_route *route,
				      enum cti_trig_dir dir)
{
	unsigned long flags;
	u32 mask;

	if (!route)
		return;
	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	mask = dir == CTI_TRIG_IN ? drvdata->config.ctiinen[route->trig] :
				   drvdata->config.ctiouten[route->trig];
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	if (!mask)
		cti_gpio_release(route);
}

static void cti_gpio_release_all(void *data)
{
	struct cti_drvdata *drvdata = data;

	mutex_lock(&drvdata->gpio_lock);
	cti_gpio_release(&drvdata->gpio_in);
	cti_gpio_release(&drvdata->gpio_out);
	mutex_unlock(&drvdata->gpio_lock);
}

static int cti_parse_legacy_gpio(struct device *dev, struct cti_drvdata *drvdata)
{
	static const char * const props[] = {
		"qcom,cti-gpio-trigin", "qcom,cti-gpio-trigout",
	};
	struct cti_gpio_route *routes[] = { &drvdata->gpio_in, &drvdata->gpio_out };
	u32 trig;
	int i, ret;

	drvdata->gpio_in.trig = -1;
	drvdata->gpio_out.trig = -1;
	if (!drvdata->legacy)
		return 0;
	for (i = 0; i < ARRAY_SIZE(props); i++) {
		if (!device_property_present(dev, props[i]))
			continue;
		ret = device_property_read_u32(dev, props[i], &trig);
		if (ret)
			return ret;
		if (trig >= CTIINOUTEN_MAX)
			return -EINVAL;
		routes[i]->trig = trig;
	}
	return devm_add_action_or_reset(dev, cti_gpio_release_all, drvdata);
}

/*
 * Reject attempts to remove a TMC-owned channel bit. A successful explicit
 * user write retaining channel 0 makes that bit survive the final TMC unmap.
 * Caller holds the CTI lock and has checked the trigger index.
 */
static int cti_tmc_user_trigger_locked(struct cti_drvdata *drvdata,
				       enum cti_trig_dir dir, u32 trigger,
				       u32 value)
{
	struct cti_tmc_routes *routes = &drvdata->tmc_routes;
	unsigned int refs = dir == CTI_TRIG_IN ?
			    routes->in_refs[trigger] : routes->out_refs[trigger];

	if (!refs)
		return 0;
	if (!(value & BIT(0)))
		return -EBUSY;
	if (dir == CTI_TRIG_IN)
		routes->in_user |= BIT(trigger);
	else
		routes->out_user |= BIT(trigger);
	return 0;
}

int cti_sysfs_write_trigger(struct device *dev, enum cti_trig_dir dir, u32 value)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_config *config = &drvdata->config;
	struct cti_gpio_route *route;
	unsigned long flags;
	int index, ret;

	ret = cti_sysfs_prepare(dev);
	if (ret)
		return ret;
	mutex_lock(&drvdata->gpio_lock);
	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	index = config->ctiinout_sel;
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	if (index >= CTIINOUTEN_MAX ||
	    (drvdata->legacy && index >= config->nr_trig_max)) {
		ret = -EINVAL;
		goto unlock;
	}
	route = cti_gpio_for_trigger(drvdata, dir, index);
	if (value) {
		ret = cti_gpio_select(dev->parent, drvdata, route);
		if (ret)
			goto unlock;
	}
	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	ret = cti_tmc_user_trigger_locked(drvdata, dir, index, value);
	if (ret) {
		raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
		goto unlock;
	}
	if (dir == CTI_TRIG_IN)
		config->ctiinen[index] = value;
	else
		config->ctiouten[index] = value;
	if (cti_active(config))
		cti_write_single_reg(drvdata,
				    dir == CTI_TRIG_IN ? CTIINEN(index) : CTIOUTEN(index),
				    value);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	cti_gpio_release_if_unused(drvdata, route, dir);
	ret = 0;
unlock:
	mutex_unlock(&drvdata->gpio_lock);
	return ret;
}

int cti_sysfs_channel_trig_op(struct device *dev, enum cti_chan_op op,
			     enum cti_trig_dir dir, u32 channel, u32 trigger)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_gpio_route *route;
	int ret;

	if (channel >= 32 || trigger >= CTIINOUTEN_MAX)
		return -EINVAL;
	ret = cti_sysfs_prepare(dev);
	if (ret)
		return ret;
	if (channel >= drvdata->config.nr_ctm_channels ||
	    trigger >= drvdata->config.nr_trig_max)
		return -EINVAL;
	route = cti_gpio_for_trigger(drvdata, dir, trigger);
	if (!route)
		return cti_channel_trig_op(dev, op, dir, channel, trigger);
	mutex_lock(&drvdata->gpio_lock);
	if (op == CTI_CHAN_ATTACH) {
		ret = cti_gpio_select(dev->parent, drvdata, route);
		if (ret)
			goto unlock;
	}
	ret = cti_channel_trig_op(dev, op, dir, channel, trigger);
	cti_gpio_release_if_unused(drvdata, route, dir);
unlock:
	mutex_unlock(&drvdata->gpio_lock);
	return ret;
}

int cti_sysfs_reset(struct device *dev)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_config *config = &drvdata->config;
	unsigned long flags;
	int i, ret;

	ret = cti_sysfs_prepare(dev);
	if (ret)
		return ret;
	mutex_lock(&drvdata->gpio_lock);
	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	if (drvdata->tmc_routes.count) {
		raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
		mutex_unlock(&drvdata->gpio_lock);
		return -EBUSY;
	}
	for (i = 0; i < config->nr_trig_max; i++) {
		config->ctiinen[i] = 0;
		config->ctiouten[i] = 0;
	}
	config->ctigate = GENMASK(config->nr_ctm_channels - 1, 0);
	config->asicctl = 0;
	config->ctiappset = 0;
	config->ctiinout_sel = 0;
	config->xtrig_rchan_sel = 0;
	if (cti_active(config))
		cti_write_all_hw_regs(drvdata);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	cti_gpio_release(&drvdata->gpio_in);
	cti_gpio_release(&drvdata->gpio_out);
	mutex_unlock(&drvdata->gpio_lock);
	return 0;
}

/*
 * Add a connection entry to the list of connections for this
 * CTI device.
 */
int cti_add_connection_entry(struct device *dev, struct cti_drvdata *drvdata,
			     struct cti_trig_con *tc,
			     struct coresight_device *csdev,
			     const char *assoc_dev_name)
{
	struct cti_device *cti_dev = &drvdata->ctidev;

	tc->con_dev = csdev;
	/*
	 * Prefer actual associated CS device dev name to supplied value -
	 * which is likely to be node name / other conn name.
	 */
	if (csdev)
		tc->con_dev_name = dev_name(&csdev->dev);
	else if (assoc_dev_name != NULL) {
		tc->con_dev_name = devm_kstrdup(dev,
						assoc_dev_name, GFP_KERNEL);
		if (!tc->con_dev_name)
			return -ENOMEM;
	}
	list_add_tail(&tc->node, &cti_dev->trig_cons);
	cti_dev->nr_trig_con++;

	/* add connection usage bit info to overall info */
	drvdata->config.trig_in_use |= tc->con_in->used_mask;
	drvdata->config.trig_out_use |= tc->con_out->used_mask;

	return 0;
}

/* create a trigger connection with appropriately sized signal groups */
struct cti_trig_con *cti_allocate_trig_con(struct device *dev, int in_sigs,
					   int out_sigs)
{
	struct cti_trig_con *tc = NULL;
	struct cti_trig_grp *in = NULL, *out = NULL;

	tc = devm_kzalloc(dev, sizeof(struct cti_trig_con), GFP_KERNEL);
	if (!tc)
		return tc;

	in = devm_kzalloc(dev,
			  offsetof(struct cti_trig_grp, sig_types[in_sigs]),
			  GFP_KERNEL);
	if (!in)
		return NULL;

	out = devm_kzalloc(dev,
			   offsetof(struct cti_trig_grp, sig_types[out_sigs]),
			   GFP_KERNEL);
	if (!out)
		return NULL;

	tc->con_in = in;
	tc->con_out = out;
	tc->con_in->nr_sigs = in_sigs;
	tc->con_out->nr_sigs = out_sigs;
	return tc;
}

/*
 * Add a default connection if nothing else is specified.
 * single connection based on max in/out info, no assoc device
 */
int cti_add_default_connection(struct device *dev, struct cti_drvdata *drvdata)
{
	int ret = 0;
	int n_trigs = drvdata->deferred_hw ? CTIINOUTEN_MAX :
		      drvdata->config.nr_trig_max;
	u32 n_trig_mask = drvdata->deferred_hw ? 0 : GENMASK(n_trigs - 1, 0);
	struct cti_trig_con *tc = NULL;

	/*
	 * Assume max trigs for in and out,
	 * all used, default sig types allocated
	 */
	tc = cti_allocate_trig_con(dev, n_trigs, n_trigs);
	if (!tc)
		return -ENOMEM;

	if (drvdata->deferred_hw) {
		tc->con_in->nr_sigs = 0;
		tc->con_out->nr_sigs = 0;
		drvdata->deferred_con = tc;
	}
	tc->con_in->used_mask = n_trig_mask;
	tc->con_out->used_mask = n_trig_mask;
	ret = cti_add_connection_entry(dev, drvdata, tc, NULL, "default");
	return ret;
}

/** cti channel api **/
/* attach/detach channel from trigger - write through if enabled. */
int cti_channel_trig_op(struct device *dev, enum cti_chan_op op,
			enum cti_trig_dir direction, u32 channel_idx,
			u32 trigger_idx)
{
	unsigned long flags;
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_config *config = &drvdata->config;
	u32 trig_bitmask;
	u32 chan_bitmask;
	u32 reg_value;
	int reg_offset, ret = 0;

	if (!cti_hw_ready(drvdata))
		return -EAGAIN;

	/* ensure indexes in range */
	if ((channel_idx >= config->nr_ctm_channels) ||
	   (trigger_idx >= config->nr_trig_max))
		return -EINVAL;

	trig_bitmask = BIT(trigger_idx);

	/* ensure registered triggers and not out filtered */
	if (direction == CTI_TRIG_IN)	{
		if (!(trig_bitmask & config->trig_in_use))
			return -EINVAL;
	} else {
		if (!(trig_bitmask & config->trig_out_use))
			return -EINVAL;

		if ((config->trig_filter_enable) &&
		    (config->trig_out_filter & trig_bitmask))
			return -EINVAL;
	}

	/* A sleepable configuration wrapper must establish a GPIO route first. */
	if (op == CTI_CHAN_ATTACH) {
		struct cti_gpio_route *route =
			cti_gpio_for_trigger(drvdata, direction, trigger_idx);

		if (route && !READ_ONCE(route->pctrl))
			return -EAGAIN;
	}

	/* update the local register values */
	chan_bitmask = BIT(channel_idx);
	reg_offset = (direction == CTI_TRIG_IN ? CTIINEN(trigger_idx) :
		      CTIOUTEN(trigger_idx));

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);

	/* read - modify write - the trigger / channel enable value */
	reg_value = direction == CTI_TRIG_IN ? config->ctiinen[trigger_idx] :
		     config->ctiouten[trigger_idx];
	if (op == CTI_CHAN_ATTACH)
		reg_value |= chan_bitmask;
	else
		reg_value &= ~chan_bitmask;

	if (!channel_idx) {
		ret = cti_tmc_user_trigger_locked(drvdata, direction,
						 trigger_idx, reg_value);
		if (ret)
			goto out_unlock;
	}

	/* write local copy */
	if (direction == CTI_TRIG_IN)
		config->ctiinen[trigger_idx] = reg_value;
	else
		config->ctiouten[trigger_idx] = reg_value;

	/* write through if enabled */
	if (cti_active(config))
		cti_write_single_reg(drvdata, reg_offset, reg_value);
out_unlock:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return ret;
}

int cti_channel_gate_op(struct device *dev, enum cti_chan_gate_op op,
			u32 channel_idx)
{
	unsigned long flags;
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_config *config = &drvdata->config;
	u32 chan_bitmask;
	u32 reg_value;
	int err = 0;

	if (!cti_hw_ready(drvdata))
		return -EAGAIN;

	if (channel_idx >= config->nr_ctm_channels)
		return -EINVAL;

	chan_bitmask = BIT(channel_idx);

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	if (!channel_idx && drvdata->tmc_routes.count) {
		if (op == CTI_GATE_CHAN_DISABLE) {
			err = -EBUSY;
			goto out_unlock;
		}
		if (op == CTI_GATE_CHAN_ENABLE)
			drvdata->tmc_routes.gate_user = true;
	}
	reg_value = config->ctigate;
	switch (op) {
	case CTI_GATE_CHAN_ENABLE:
		reg_value |= chan_bitmask;
		break;

	case CTI_GATE_CHAN_DISABLE:
		reg_value &= ~chan_bitmask;
		break;

	default:
		err = -EINVAL;
		break;
	}
	if (err == 0) {
		config->ctigate = reg_value;
		if (cti_active(config))
			cti_write_single_reg(drvdata, CTIGATE, reg_value);
	}
out_unlock:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return err;
}

int cti_channel_setop(struct device *dev, enum cti_chan_set_op op,
		      u32 channel_idx)
{
	unsigned long flags;
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_config *config = &drvdata->config;
	u32 chan_bitmask;
	u32 reg_value;
	u32 reg_offset;
	int err = 0;

	if (!cti_hw_ready(drvdata))
		return -EAGAIN;

	if (channel_idx >= config->nr_ctm_channels)
		return -EINVAL;

	chan_bitmask = BIT(channel_idx);

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	reg_value = config->ctiappset;
	switch (op) {
	case CTI_CHAN_SET:
		config->ctiappset |= chan_bitmask;
		reg_value  = config->ctiappset;
		reg_offset = CTIAPPSET;
		break;

	case CTI_CHAN_CLR:
		config->ctiappset &= ~chan_bitmask;
		reg_value = chan_bitmask;
		reg_offset = CTIAPPCLEAR;
		break;

	case CTI_CHAN_PULSE:
		config->ctiappset &= ~chan_bitmask;
		reg_value = chan_bitmask;
		reg_offset = CTIAPPPULSE;
		break;

	default:
		err = -EINVAL;
		break;
	}

	if ((err == 0) && cti_active(config))
		cti_write_single_reg(drvdata, reg_offset, reg_value);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);

	return err;
}

static bool cti_add_sysfs_link(struct cti_drvdata *drvdata,
			       struct cti_trig_con *tc)
{
	struct coresight_sysfs_link link_info;
	int link_err = 0;

	link_info.orig = drvdata->csdev;
	link_info.orig_name = tc->con_dev_name;
	link_info.target = tc->con_dev;
	link_info.target_name = dev_name(&drvdata->csdev->dev);

	link_err = coresight_add_sysfs_link(&link_info);
	if (link_err)
		dev_warn(&drvdata->csdev->dev,
			 "Failed to set CTI sysfs link %s<=>%s\n",
			 link_info.orig_name, link_info.target_name);
	return !link_err;
}

static void cti_remove_sysfs_link(struct cti_drvdata *drvdata,
				  struct cti_trig_con *tc)
{
	struct coresight_sysfs_link link_info;

	link_info.orig = drvdata->csdev;
	link_info.orig_name = tc->con_dev_name;
	link_info.target = tc->con_dev;
	link_info.target_name = dev_name(&drvdata->csdev->dev);
	coresight_remove_sysfs_link(&link_info);
}

/*
 * Look for a matching connection device name in the list of connections.
 * If found then swap in the csdev name, set trig con association pointer
 * and return found.
 */
static bool
cti_match_fixup_csdev(struct cti_device *ctidev, const char *node_name,
		      struct coresight_device *csdev)
{
	struct cti_trig_con *tc;
	struct cti_drvdata *drvdata = container_of(ctidev, struct cti_drvdata,
						   ctidev);

	list_for_each_entry(tc, &ctidev->trig_cons, node) {
		if (tc->con_dev_name) {
			if (!strcmp(node_name, tc->con_dev_name)) {
				/* match: so swap in csdev name & dev */
				tc->con_dev_name = dev_name(&csdev->dev);
				tc->con_dev = csdev;
				/* try to set sysfs link */
				if (cti_add_sysfs_link(drvdata, tc))
					return true;
				/* link failed - remove CTI reference */
				tc->con_dev = NULL;
				break;
			}
		}
	}
	return false;
}

/*
 * Search the cti list to add an associated CTI into the supplied CS device
 * This will set the association if CTI declared before the CS device.
 * (called from coresight_register() without coresight_mutex locked).
 */
static void cti_add_assoc_to_csdev(struct coresight_device *csdev)
{
	struct cti_drvdata *ect_item;
	struct cti_device *ctidev;
	const char *node_name = NULL;

	/* protect the list */
	mutex_lock(&ect_mutex);

	/* exit if current is an ECT device.*/
	if ((csdev->type == CORESIGHT_DEV_TYPE_HELPER &&
	     csdev->subtype.helper_subtype ==
		     CORESIGHT_DEV_SUBTYPE_HELPER_ECT_CTI) ||
	    list_empty(&ect_net))
		goto cti_add_done;

	/* if we didn't find the csdev previously we used the fwnode name */
	node_name = cti_plat_get_node_name(dev_fwnode(csdev->dev.parent));
	if (!node_name)
		goto cti_add_done;

	/* for each CTI in list... */
	list_for_each_entry(ect_item, &ect_net, node) {
		ctidev = &ect_item->ctidev;
		if (cti_match_fixup_csdev(ctidev, node_name, csdev)) {
			/*
			 * if we found a matching csdev then update the ECT
			 * association pointer for the device with this CTI.
			 */
			coresight_add_helper(csdev, ect_item->csdev);
			break;
		}
	}
cti_add_done:
	mutex_unlock(&ect_mutex);
}

/*
 * Removing the associated devices is easier.
 */
static void cti_remove_assoc_from_csdev(struct coresight_device *csdev)
{
	struct cti_drvdata *ctidrv;
	struct cti_trig_con *tc;
	struct cti_device *ctidev;
	union coresight_dev_subtype cti_subtype = {
		.helper_subtype = CORESIGHT_DEV_SUBTYPE_HELPER_ECT_CTI
	};
	struct coresight_device *cti_csdev = coresight_find_output_type(
		csdev->pdata, CORESIGHT_DEV_TYPE_HELPER, cti_subtype);

	if (!cti_csdev)
		return;

	mutex_lock(&ect_mutex);
	ctidrv = csdev_to_cti_drvdata(cti_csdev);
	ctidev = &ctidrv->ctidev;
	list_for_each_entry(tc, &ctidev->trig_cons, node) {
		if (tc->con_dev == csdev) {
			cti_remove_sysfs_link(ctidrv, tc);
			tc->con_dev = NULL;
			break;
		}
	}
	mutex_unlock(&ect_mutex);
}

/*
 * Operations to add and remove associated CTI.
 * Register to coresight core driver as call back function.
 */
static struct cti_assoc_op cti_assoc_ops = {
	.add = cti_add_assoc_to_csdev,
	.remove = cti_remove_assoc_from_csdev
};

/*
 * Update the cross references where the associated device was found
 * while we were building the connection info. This will occur if the
 * assoc device was registered before the CTI.
 */
static void cti_update_conn_xrefs(struct cti_drvdata *drvdata)
{
	struct cti_trig_con *tc;
	struct cti_device *ctidev = &drvdata->ctidev;

	list_for_each_entry(tc, &ctidev->trig_cons, node) {
		if (tc->con_dev) {
			/* if we can set the sysfs link */
			if (cti_add_sysfs_link(drvdata, tc))
				/* set the CTI/csdev association */
				coresight_add_helper(tc->con_dev,
						     drvdata->csdev);
			else
				/* otherwise remove reference from CTI */
				tc->con_dev = NULL;
		}
	}
}

static void cti_remove_conn_xrefs(struct cti_drvdata *drvdata)
{
	struct cti_trig_con *tc;
	struct cti_device *ctidev = &drvdata->ctidev;

	list_for_each_entry(tc, &ctidev->trig_cons, node) {
		if (tc->con_dev) {
			cti_remove_sysfs_link(drvdata, tc);
			tc->con_dev = NULL;
		}
	}
}

/** cti PM callbacks **/
static int cti_cpu_pm_notify(struct notifier_block *nb, unsigned long cmd,
			     void *v)
{
	unsigned long flags;
	struct cti_drvdata *drvdata;
	struct coresight_device *csdev;
	unsigned int cpu = smp_processor_id();
	int notify_res = NOTIFY_OK;

	drvdata = READ_ONCE(cti_cpu_drvdata[cpu]);
	if (!drvdata)
		return NOTIFY_OK;

	csdev = drvdata->csdev;

	if (WARN_ON_ONCE(drvdata->ctidev.cpu != cpu))
		return NOTIFY_BAD;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);

	switch (cmd) {
	case CPU_PM_ENTER:
		/* CTI regs all static - we have a copy & nothing to save */
		drvdata->config.hw_powered = false;
		if (drvdata->config.hw_enabled)
			coresight_disclaim_device(csdev);
		break;

	case CPU_PM_ENTER_FAILED:
		drvdata->config.hw_powered = true;
		if (drvdata->config.hw_enabled) {
			if (coresight_claim_device(csdev))
				drvdata->config.hw_enabled = false;
		}
		break;

	case CPU_PM_EXIT:
		/* write hardware registers to re-enable. */
		drvdata->config.hw_powered = true;
		drvdata->config.hw_enabled = false;

		/* check enable reference count to enable HW */
		if (drvdata->config.enable_req_count) {
			/* check we can claim the device as we re-power */
			if (coresight_claim_device(csdev))
				goto cti_notify_exit;

			drvdata->config.hw_enabled = true;
			cti_write_all_hw_regs(drvdata);
		}
		break;

	default:
		notify_res = NOTIFY_DONE;
		break;
	}

cti_notify_exit:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return notify_res;
}

static struct notifier_block cti_cpu_pm_nb = {
	.notifier_call = cti_cpu_pm_notify,
};

/* CPU HP handlers */
static int cti_starting_cpu(unsigned int cpu)
{
	struct cti_drvdata *drvdata = READ_ONCE(cti_cpu_drvdata[cpu]);

	if (!drvdata)
		return 0;

	cti_cpuhp_enable_hw(drvdata);
	return 0;
}

static int cti_dying_cpu(unsigned int cpu)
{
	unsigned long flags;
	struct cti_drvdata *drvdata = READ_ONCE(cti_cpu_drvdata[cpu]);

	if (!drvdata)
		return 0;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	drvdata->config.hw_powered = false;
	if (drvdata->config.hw_enabled)
		coresight_disclaim_device(drvdata->csdev);
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	return 0;
}

struct cti_cpu_init_arg {
	struct device *dev;
	struct cti_drvdata *drvdata;
	u32 auth;
	int ret;
};

/*
 * Publish on the target CPU with interrupts disabled. Its CPU_PM callbacks
 * cannot miss an idle transition between marking the hardware powered and
 * making the per-CPU pointer visible.
 */
static void cti_cpu_publish(void *info)
{
	struct cti_drvdata *drvdata = info;

	drvdata->config.hw_powered = true;
	WRITE_ONCE(cti_cpu_drvdata[drvdata->ctidev.cpu], drvdata);
}

static void cti_legacy_cpu_init(void *info)
{
	struct cti_cpu_init_arg *arg = info;
	struct cti_drvdata *drvdata = arg->drvdata;
	struct csdev_access access = CSDEV_ACCESS_IOMEM(drvdata->base);
	u32 auth;

	/*
	 * AMBA holds the access clock/runtime PM reference and the IPI keeps
	 * the associated CPU awake. CTI authentication gates individual
	 * triggers, not all APB register access. Observe its state without
	 * changing the hardware authentication or trigger masks.
	 */
	auth = readl_relaxed(drvdata->base + CORESIGHT_AUTHSTATUS);
	arg->auth = auth;

	arg->ret = cti_set_default_config(arg->dev, drvdata);
	if (arg->ret)
		return;

	coresight_clear_self_claim_tag(&access);
	cti_cpu_publish(drvdata);
}

static void cti_cpu_unpublish(void *info)
{
	struct cti_drvdata *drvdata = info;
	unsigned long flags;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	WRITE_ONCE(cti_cpu_drvdata[drvdata->ctidev.cpu], NULL);
	drvdata->config.hw_powered = false;
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
}

static int cti_pm_setup(struct device *dev, struct cti_drvdata *drvdata)
{
	struct cti_cpu_init_arg arg = {
		.dev = dev,
		.drvdata = drvdata,
	};
	int cpu = drvdata->ctidev.cpu;
	bool first;
	int ret = 0;

	if (cpu == -1)
		return 0;

	mutex_lock(&cti_pm_mutex);
	cpus_read_lock();
	if (READ_ONCE(cti_cpu_drvdata[cpu])) {
		ret = -EEXIST;
		goto unlock;
	}
	if (drvdata->legacy && !cpu_online(cpu)) {
		ret = -EPROBE_DEFER;
		goto unlock;
	}

	first = !nr_cti_cpu;
	if (first) {
		ret = cpuhp_setup_state_nocalls_cpuslocked(
				CPUHP_AP_ARM_CORESIGHT_CTI_STARTING,
				"arm/coresight_cti:starting",
				cti_starting_cpu, cti_dying_cpu);
		if (ret)
			goto unlock;

		ret = cpu_pm_register_notifier(&cti_cpu_pm_nb);
		if (ret) {
			cpuhp_remove_state_nocalls_cpuslocked(
					CPUHP_AP_ARM_CORESIGHT_CTI_STARTING);
			goto unlock;
		}
	}

	if (drvdata->legacy) {
		ret = smp_call_function_single(cpu, cti_legacy_cpu_init, &arg, 1);
		if (!ret) {
			ret = arg.ret;
			dev_info(dev, "Legacy CTI AUTHSTATUS=%#x (hardware trigger gating)\n",
				 arg.auth);
		}
		if (ret)
			goto remove_callbacks;
	} else if (smp_call_function_single(cpu, cti_cpu_publish, drvdata, 1)) {
		/* An offline native CPU CTI is published without touching MMIO. */
		drvdata->config.hw_powered = false;
		WRITE_ONCE(cti_cpu_drvdata[cpu], drvdata);
	}

	nr_cti_cpu++;
	drvdata->pm_registered = true;
	goto unlock;

remove_callbacks:
	if (first) {
		cpu_pm_unregister_notifier(&cti_cpu_pm_nb);
		cpuhp_remove_state_nocalls_cpuslocked(
				CPUHP_AP_ARM_CORESIGHT_CTI_STARTING);
	}
unlock:
	cpus_read_unlock();
	mutex_unlock(&cti_pm_mutex);
	return ret;
}

/* Withdraw on the target CPU so an in-flight CPU_PM callback cannot outlive it. */
static void cti_pm_release(struct cti_drvdata *drvdata)
{
	int cpu = drvdata->ctidev.cpu;

	if (!drvdata->pm_registered)
		return;

	mutex_lock(&cti_pm_mutex);
	cpus_read_lock();
	if (smp_call_function_single(cpu, cti_cpu_unpublish, drvdata, 1))
		cti_cpu_unpublish(drvdata);
	drvdata->pm_registered = false;
	if (--nr_cti_cpu == 0) {
		cpu_pm_unregister_notifier(&cti_cpu_pm_nb);
		cpuhp_remove_state_nocalls_cpuslocked(
				CPUHP_AP_ARM_CORESIGHT_CTI_STARTING);
	}
	cpus_read_unlock();
	mutex_unlock(&cti_pm_mutex);
}

/** cti ect operations **/
int cti_enable(struct coresight_device *csdev, enum cs_mode mode, void *data)
{
	struct cti_drvdata *drvdata = csdev_to_cti_drvdata(csdev);
	struct device *dev = csdev->dev.parent;
	int ret;

	if (!drvdata->deferred_hw)
		return cti_enable_hw(dev, drvdata);

	/*
	 * CoreSight's path builder may have ignored a PM resume error. Take
	 * a reference only if the AMBA parent is active; do not sleep here.
	 */
	ret = pm_runtime_get_if_active(dev);
	if (ret <= 0)
		return ret < 0 ? ret : -EHOSTDOWN;
	ret = cti_enable_hw(dev, drvdata);
	pm_runtime_put(dev);
	return ret;
}

int cti_disable(struct coresight_device *csdev, void *data)
{
	struct cti_drvdata *drvdata = csdev_to_cti_drvdata(csdev);

	return cti_disable_hw(drvdata);
}

static const struct coresight_ops_helper cti_ops_ect = {
	.enable = cti_enable,
	.disable = cti_disable,
};

static const struct coresight_ops cti_ops = {
	.helper_ops = &cti_ops_ect,
};

/*
 * These APIs run under a TMC/perf lock. The caller owns the native path's
 * CTI module/device/PM and helper-enable references for the entire mapping.
 * A short active-only PM reference additionally checks the access state
 * without resuming or sleeping in this atomic path.
 */
static struct cti_drvdata *cti_tmc_drvdata(struct coresight_device *csdev)
{
	struct cti_drvdata *drvdata;

	/* Validate this driver's ops before interpreting provider drvdata. */
	if (!csdev || csdev->type != CORESIGHT_DEV_TYPE_HELPER ||
	    csdev->ops != &cti_ops || !csdev->dev.parent)
		return NULL;
	drvdata = csdev_to_cti_drvdata(csdev);
	if (!drvdata || drvdata->csdev != csdev)
		return NULL;
	return drvdata;
}

int coresight_cti_tmc_map(struct coresight_device *csdev, bool output, u32 trigger)
{
	struct cti_drvdata *drvdata = cti_tmc_drvdata(csdev);
	struct cti_tmc_routes *routes;
	struct cti_config *config;
	struct device *parent;
	unsigned int *refs;
	unsigned long flags;
	u32 *user, *reg;
	u32 trig_bit;
	int ret, offset;

	if (!drvdata)
		return -EINVAL;
	/* The legacy TMC links refer to system CTIs, not CPU-local registers. */
	if (drvdata->ctidev.cpu >= 0)
		return -EOPNOTSUPP;
	if (trigger >= CTIINOUTEN_MAX)
		return -EINVAL;
	if (cti_gpio_for_trigger(drvdata,
				 output ? CTI_TRIG_OUT : CTI_TRIG_IN, trigger))
		return -EOPNOTSUPP;

	parent = csdev->dev.parent;
	ret = pm_runtime_get_if_active(parent);
	if (ret <= 0)
		return ret < 0 ? ret : -EHOSTDOWN;

	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	config = &drvdata->config;
	routes = &drvdata->tmc_routes;
	if (!cti_hw_ready(drvdata)) {
		ret = -EAGAIN;
		goto out_unlock;
	}
	if (!cti_active(config) || !config->enable_req_count) {
		ret = -EHOSTDOWN;
		goto out_unlock;
	}
	if (trigger >= config->nr_trig_max || config->nr_ctm_channels < 1) {
		ret = -EINVAL;
		goto out_unlock;
	}
	trig_bit = BIT(trigger);
	if (!(trig_bit & (output ? config->trig_out_use : config->trig_in_use)) ||
	    (output && config->trig_filter_enable &&
	     (config->trig_out_filter & trig_bit))) {
		ret = -EINVAL;
		goto out_unlock;
	}

	refs = output ? &routes->out_refs[trigger] : &routes->in_refs[trigger];
	user = output ? &routes->out_user : &routes->in_user;
	reg = output ? &config->ctiouten[trigger] : &config->ctiinen[trigger];
	offset = output ? CTIOUTEN(trigger) : CTIINEN(trigger);
	if (*refs == UINT_MAX || routes->count == UINT_MAX) {
		ret = -EOVERFLOW;
		goto out_unlock;
	}

	if (!routes->count) {
		routes->gate_user = !!(config->ctigate & BIT(0));
		config->ctigate |= BIT(0);
		cti_write_single_reg(drvdata, CTIGATE, config->ctigate);
	}
	if (!*refs) {
		if (*reg & BIT(0))
			*user |= trig_bit;
		else
			*user &= ~trig_bit;
		*reg |= BIT(0);
		cti_write_single_reg(drvdata, offset, *reg);
	}
	(*refs)++;
	routes->count++;
	ret = 0;
out_unlock:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	pm_runtime_put(parent);
	return ret;
}
EXPORT_SYMBOL_GPL(coresight_cti_tmc_map);

void coresight_cti_tmc_unmap(struct coresight_device *csdev, bool output, u32 trigger)
{
	struct cti_drvdata *drvdata = cti_tmc_drvdata(csdev);
	struct cti_tmc_routes *routes;
	struct cti_config *config;
	struct device *parent;
	unsigned int *refs;
	unsigned long flags;
	u32 *user, *reg;
	u32 trig_bit;
	int pm_ret, offset;
	bool accessible;

	if (!drvdata || trigger >= CTIINOUTEN_MAX)
		return;
	parent = csdev->dev.parent;
	pm_ret = pm_runtime_get_if_active(parent);
	raw_spin_lock_irqsave(&drvdata->spinlock, flags);
	config = &drvdata->config;
	routes = &drvdata->tmc_routes;
	refs = output ? &routes->out_refs[trigger] : &routes->in_refs[trigger];
	if (!*refs)
		goto out_unlock;

	user = output ? &routes->out_user : &routes->in_user;
	reg = output ? &config->ctiouten[trigger] : &config->ctiinen[trigger];
	offset = output ? CTIOUTEN(trigger) : CTIINEN(trigger);
	trig_bit = BIT(trigger);
	accessible = pm_ret > 0 && cti_active(config);
	if (!--(*refs)) {
		if (!(*user & trig_bit))
			*reg &= ~BIT(0);
		*user &= ~trig_bit;
		if (accessible)
			cti_write_single_reg(drvdata, offset, *reg);
	}
	if (!--routes->count) {
		if (!routes->gate_user)
			config->ctigate &= ~BIT(0);
		routes->gate_user = false;
		if (accessible)
			cti_write_single_reg(drvdata, CTIGATE, config->ctigate);
	}
out_unlock:
	raw_spin_unlock_irqrestore(&drvdata->spinlock, flags);
	if (pm_ret > 0)
		pm_runtime_put(parent);
}
EXPORT_SYMBOL_GPL(coresight_cti_tmc_unmap);

/*
 * Free up CTI specific resources
 * called by dev->release, need to call down to underlying csdev release.
 */
static void cti_device_release(struct device *dev)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(dev->parent);
	struct cti_drvdata *ect_item, *ect_tmp;

	mutex_lock(&ect_mutex);
	cti_pm_release(drvdata);

	/* remove from the list */
	list_for_each_entry_safe(ect_item, ect_tmp, &ect_net, node) {
		if (ect_item == drvdata) {
			list_del(&ect_item->node);
			break;
		}
	}
	mutex_unlock(&ect_mutex);

	if (drvdata->csdev_release)
		drvdata->csdev_release(dev);
}
static void cti_remove(struct amba_device *adev)
{
	struct cti_drvdata *drvdata = dev_get_drvdata(&adev->dev);

	mutex_lock(&ect_mutex);
	cti_remove_conn_xrefs(drvdata);
	mutex_unlock(&ect_mutex);

	coresight_unregister(drvdata->csdev);
}

/*
 * CPU CTIs initialize on their associated CPU. Remote CTIs register software
 * first and defer register accesses until a real request holds the AMBA vote.
 */
static int cti_legacy_configure(struct device *dev, struct cti_drvdata *drvdata)
{
	static const struct of_device_id legacy_fuse_match[] = {
		{ .compatible = "arm,coresight-fuse" },
		{ .compatible = "arm,coresight-fuse-v2" },
		{ .compatible = "arm,coresight-fuse-v3" },
		{}
	};
	struct device_node *node;
	int cpu;

	for_each_matching_node(node, legacy_fuse_match) {
		if (of_device_is_available(node)) {
			of_node_put(node);
			return dev_err_probe(dev, -EOPNOTSUPP,
					     "Legacy CTI fuse policy needs an adapter\n");
		}
	}
	cpu = cti_plat_get_cpu_affinity(dev);
	if (cpu == -ENODEV) {
		/* The legacy binding uses one generic, software-only connection. */
		if (device_get_child_node_count(dev))
			return dev_err_probe(dev, -EOPNOTSUPP,
					     "Deferred CTI connection metadata needs an adapter\n");
		drvdata->deferred_hw = true;
		cpu = -1;
	} else if (cpu < 0) {
		return cpu;
	}

	if (device_property_present(dev, "qcom,cti-hwclk"))
		return dev_err_probe(dev, -EOPNOTSUPP,
				     "Legacy CTI hardware-clock policy needs an adapter\n");
	drvdata->ctidev.cpu = cpu;
	return 0;
}

static int cti_probe(struct amba_device *adev, const struct amba_id *id)
{
	int ret = 0;
	void __iomem *base;
	struct device *dev = &adev->dev;
	struct cti_drvdata *drvdata = NULL;
	struct coresight_desc cti_desc;
	struct coresight_platform_data *pdata = NULL;
	struct resource *res = &adev->res;

	/* driver data*/
	drvdata = devm_kzalloc(dev, sizeof(*drvdata), GFP_KERNEL);
	if (!drvdata)
		return -ENOMEM;

	drvdata->legacy = id->id == CTI_LEGACY_PERIPHID;
	drvdata->ctidev.cpu = -1;
	if (drvdata->legacy) {
		ret = cti_legacy_configure(dev, drvdata);
		if (ret)
			return ret;
	}

	/* Validity for the resource is already checked by the AMBA core */
	base = devm_ioremap_resource(dev, res);
	if (IS_ERR(base))
		return PTR_ERR(base);

	drvdata->base = base;
	cti_desc.access = CSDEV_ACCESS_IOMEM(base);

	dev_set_drvdata(dev, drvdata);

	/* default CTI device info  */
	drvdata->ctidev.nr_trig_con = 0;
	drvdata->ctidev.ctm_id = 0;
	INIT_LIST_HEAD(&drvdata->ctidev.trig_cons);

	raw_spin_lock_init(&drvdata->spinlock);
	mutex_init(&drvdata->gpio_lock);
	ret = cti_parse_legacy_gpio(dev, drvdata);
	if (ret)
		return ret;

	/*
	 * Legacy CPU capability/claim accesses must run on the associated CPU,
	 * with CPU_PM observation installed before publishing its powered state.
	 */
	if (drvdata->legacy) {
		if (!drvdata->deferred_hw)
			ret = cti_pm_setup(dev, drvdata);
	} else {
		ret = cti_set_default_config(dev, drvdata);
	}
	if (ret)
		return dev_err_probe(dev, ret, "CTI hardware initialization failed\n");

	pdata = coresight_cti_get_platform_data(dev);
	if (IS_ERR(pdata)) {
		ret = PTR_ERR(pdata);
		goto pm_release;
	}

	/* CPU state comes from the target CPU, not from an online-mask sample. */
	if (!drvdata->legacy || drvdata->deferred_hw)
		drvdata->config.hw_powered = drvdata->ctidev.cpu < 0;

	/* set up device name - will depend if cpu bound or otherwise */
	if (drvdata->ctidev.cpu >= 0)
		cti_desc.name = devm_kasprintf(dev, GFP_KERNEL, "cti_cpu%d",
					       drvdata->ctidev.cpu);
	else
		cti_desc.name = coresight_alloc_device_name(&cti_sys_devs, dev);
	if (!cti_desc.name) {
		ret = -ENOMEM;
		goto pm_release;
	}

	/* Legacy CPU PM was installed before the first hardware access. */
	if (!drvdata->legacy) {
		ret = cti_pm_setup(dev, drvdata);
		if (ret)
			goto pm_release;
	}

	/* create dynamic attributes for connections */
	ret = cti_create_cons_sysfs(dev, drvdata);
	if (ret) {
		dev_err(dev, "%s: create dynamic sysfs entries failed\n",
			cti_desc.name);
		goto pm_release;
	}

	/* set up coresight component description */
	cti_desc.pdata = pdata;
	cti_desc.type = CORESIGHT_DEV_TYPE_HELPER;
	cti_desc.subtype.helper_subtype = CORESIGHT_DEV_SUBTYPE_HELPER_ECT_CTI;
	cti_desc.ops = &cti_ops;
	cti_desc.groups = drvdata->ctidev.con_groups;
	cti_desc.dev = dev;

	if (!drvdata->legacy)
		coresight_clear_self_claim_tag(&cti_desc.access);
	drvdata->csdev = coresight_register(&cti_desc);
	if (IS_ERR(drvdata->csdev)) {
		ret = PTR_ERR(drvdata->csdev);
		goto pm_release;
	}

	/* add to list of CTI devices */
	mutex_lock(&ect_mutex);
	list_add(&drvdata->node, &ect_net);
	/* set any cross references */
	cti_update_conn_xrefs(drvdata);
	mutex_unlock(&ect_mutex);

	/* set up release chain */
	drvdata->csdev_release = drvdata->csdev->dev.release;
	drvdata->csdev->dev.release = cti_device_release;

	/* all done - dec pm refcount */
	pm_runtime_put(&adev->dev);
	if (drvdata->deferred_hw)
		dev_info(&drvdata->csdev->dev,
			 "CTI registered; hardware initialization awaits a request\n");
	else
		dev_info(&drvdata->csdev->dev, "CTI initialized\n");
	return 0;

pm_release:
	cti_pm_release(drvdata);
	return ret;
}

static struct amba_cs_uci_id uci_id_cti[] = {
	{
		/*  CTI UCI data */
		.devarch	= 0x47701a14, /* CTI v2 */
		.devarch_mask	= 0xfff0ffff,
		.devtype	= 0x00000014, /* maj(0x4-debug) min(0x1-ECT) */
	}
};

static const struct amba_id cti_ids[] = {
	/* Legacy entries are power-policy checked before any MMIO. */
	{ .id = CTI_LEGACY_PERIPHID, .mask = CTI_LEGACY_PERIPHID_MASK },
	CS_AMBA_ID(0x000bb906), /* Coresight CTI (SoC 400), C-A72, C-A57 */
	CS_AMBA_ID(0x000bb922), /* CTI - C-A8 */
	CS_AMBA_ID(0x000bb9a8), /* CTI - C-A53 */
	CS_AMBA_ID(0x000bb9aa), /* CTI - C-A73 */
	CS_AMBA_UCI_ID(0x000bb9da, uci_id_cti), /* CTI - C-A35 */
	CS_AMBA_UCI_ID(0x000bb9ed, uci_id_cti), /* Coresight CTI (SoC 600) */
	{ 0, 0, NULL },
};

MODULE_DEVICE_TABLE(amba, cti_ids);

static struct amba_driver cti_driver = {
	.drv = {
		.name	= "coresight-cti",
		.suppress_bind_attrs = true,
	},
	.probe		= cti_probe,
	.remove		= cti_remove,
	.id_table	= cti_ids,
};

static int __init cti_init(void)
{
	int ret;

	ret = amba_driver_register(&cti_driver);
	if (ret)
		pr_info("Error registering cti driver\n");
	coresight_set_cti_ops(&cti_assoc_ops);
	return ret;
}

static void __exit cti_exit(void)
{
	coresight_remove_cti_ops();
	amba_driver_unregister(&cti_driver);
}

module_init(cti_init);
module_exit(cti_exit);

MODULE_AUTHOR("Mike Leach <mike.leach@linaro.org>");
MODULE_DESCRIPTION("Arm CoreSight CTI Driver");
MODULE_LICENSE("GPL v2");
