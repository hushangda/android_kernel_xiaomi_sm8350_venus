// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019-2020, The Linux Foundation. All rights reserved.
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/irq.h>
#include <linux/of_irq.h>
#include <soc/qcom/tgu.h>
#define CREATE_TRACE_POINTS
#include "trace/events/tgu.h"
#include "apss_tgu.h"

static struct tgu_test_notifier tgu_notify;
int register_tgu_notifier(struct tgu_test_notifier *tgu_test)
{
	tgu_notify.cb = tgu_test->cb;
	return 0;
}
EXPORT_SYMBOL(register_tgu_notifier);

int unregister_tgu_notifier(struct tgu_test_notifier *tgu_test)
{
	if (tgu_test->cb == tgu_notify.cb)
		tgu_notify.cb = NULL;
	return 0;
}
EXPORT_SYMBOL(unregister_tgu_notifier);

static irqreturn_t tgu_irq_thread_handler(int irq, void *dev_id)
{
	if (tgu_notify.cb)
		tgu_notify.cb();
	return IRQ_HANDLED;
}

static irqreturn_t tgu_irq_handler(int irq, void *data)
{
	trace_tgu_interrupt(irq);
	return IRQ_WAKE_THREAD;
}

static void tgu_clear_irq_wake(void *data)
{
	irq_set_irq_wake((unsigned long)data, false);
}

int register_interrupt_handler(struct device *dev)
{
	struct device_node *node = dev->of_node;
	int irq, ret, i, n;

	n = of_irq_count(node);
	if (n <= 0)
		return dev_err_probe(dev, n ?: -EINVAL, "no APSS TGU interrupts\n");

	for (i = 0; i < n; i++) {
		irq = of_irq_get(node, i);
		if (irq <= 0)
			return dev_err_probe(dev, irq ?: -EINVAL,
					     "invalid APSS TGU interrupt %d\n", i);

		ret = devm_request_threaded_irq(dev, irq, tgu_irq_handler,
				tgu_irq_thread_handler, IRQF_TRIGGER_RISING,
				"apps-tgu", dev);
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot register APSS TGU IRQ %d\n", irq);

		ret = irq_set_irq_wake(irq, true);
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot enable APSS TGU IRQ %d wake\n", irq);

		/* Reverse order: clear wake before the managed IRQ is released. */
		ret = devm_add_action_or_reset(dev, tgu_clear_irq_wake,
					      (void *)(unsigned long)irq);
		if (ret)
			return ret;
	}
	return 0;
}
