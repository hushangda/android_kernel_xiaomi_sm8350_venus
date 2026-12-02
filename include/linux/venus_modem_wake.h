/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_VENUS_MODEM_WAKE_H
#define _LINUX_VENUS_MODEM_WAKE_H

#include <linux/types.h>

struct rpmsg_endpoint;
struct powerinsight_modem_event;
bool pm_system_wakeup_first(void);
u64 venus_glink_modem_wake_time(const struct rpmsg_endpoint *ept);
void venus_modem_wake_record(const struct powerinsight_modem_event *event);
int venus_modem_wake_read(void __user *arg, bool compat_layout);

#endif
