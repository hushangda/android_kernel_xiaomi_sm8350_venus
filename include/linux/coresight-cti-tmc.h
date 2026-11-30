/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_CORESIGHT_CTI_TMC_H
#define _LINUX_CORESIGHT_CTI_TMC_H

#include <linux/errno.h>
#include <linux/kconfig.h>
#include <linux/types.h>

struct coresight_device;

/*
 * Legacy TMC flush/reset routes use channel 0. The caller must hold the
 * native CoreSight path's CTI module/device/runtime-PM and helper-enable
 * references until unmap. Both functions are atomic and never resume a
 * device. Each successful map requires one matching unmap.
 */
#if IS_REACHABLE(CONFIG_CORESIGHT_CTI)
int coresight_cti_tmc_map(struct coresight_device *cti, bool output, u32 trigger);
void coresight_cti_tmc_unmap(struct coresight_device *cti, bool output, u32 trigger);
#else
static inline int
coresight_cti_tmc_map(struct coresight_device *cti, bool output, u32 trigger)
{
	return -EOPNOTSUPP;
}

static inline void
coresight_cti_tmc_unmap(struct coresight_device *cti, bool output, u32 trigger)
{
}
#endif

#endif /* _LINUX_CORESIGHT_CTI_TMC_H */
