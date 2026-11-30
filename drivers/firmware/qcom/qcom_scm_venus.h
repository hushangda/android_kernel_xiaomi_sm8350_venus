/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_SCM_VENUS_H
#define QCOM_SCM_VENUS_H

#include <linux/types.h>
struct device;

/* Qualcomm Lahaina BSP descriptor, including the three returned registers. */
struct venus_scm_desc {
	u32 svc;
	u32 cmd;
	u32 arginfo;
	u64 args[10];
	u64 res[3];
	u32 owner;
};

enum venus_scm_call_mode { VENUS_SCM_NORMAL, VENUS_SCM_ATOMIC, VENUS_SCM_NORETRY };
struct device *venus_scm_device(void);
phys_addr_t venus_scm_dload_address(void);
bool venus_scm_available(struct device *dev, u32 svc, u32 cmd);
int venus_scm_call(struct device *dev, struct venus_scm_desc *request,
		   enum venus_scm_call_mode mode);
#endif
