/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ADRENO_WORK_PERIOD_H
#define ADRENO_WORK_PERIOD_H

bool adreno_work_period_enabled(void);
void adreno_work_period_record(struct adreno_device *adreno_dev,
		struct kgsl_drawobj_cmd *cmdobj, u64 start, u64 end, u64 active);
void adreno_work_period_init(struct adreno_dispatcher *dispatcher);
void adreno_work_period_close(struct adreno_dispatcher *dispatcher);

#endif
