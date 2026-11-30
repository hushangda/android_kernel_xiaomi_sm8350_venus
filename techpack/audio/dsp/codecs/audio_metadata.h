/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _Q6_AUDIO_METADATA_H
#define _Q6_AUDIO_METADATA_H

#include <linux/types.h>

struct timestamp {
	u32 lowpart;
	u32 highpart;
} __packed;

struct meta_out_dsp {
	u32 offset_to_frame;
	u32 frame_size;
	u32 encoded_pcm_samples;
	u32 msw_ts;
	u32 lsw_ts;
	u32 nflags;
} __packed;

#endif
