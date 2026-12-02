/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KGSL_POWERINSIGHT_H
#define _KGSL_POWERINSIGHT_H

struct device;

#ifdef CONFIG_VENUS_POWERINSIGHT_GPU
void kgsl_powerinsight_bind(struct device *dev);
void kgsl_powerinsight_unbind(struct device *dev);
#else
static inline void kgsl_powerinsight_bind(struct device *dev) {}
static inline void kgsl_powerinsight_unbind(struct device *dev) {}
#endif

#endif
