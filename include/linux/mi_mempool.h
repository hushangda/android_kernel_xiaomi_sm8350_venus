// SPDX-License-Identifier: GPL-2.0-only
#ifndef _LINUX_MI_MEMPOOL_H
#define _LINUX_MI_MEMPOOL_H

#include <linux/types.h>

#ifdef CONFIG_XIAOMI_MI_MEMPOOL
struct page;
void mi_mempool_free_for_retry(struct page *page, unsigned int order);
bool mi_mempool_release_for_alloc(gfp_t gfp, unsigned int order);
void mi_mempool_retry_result(unsigned int order, bool success);
void mi_mempool_set_scene(unsigned int scene);
#else
static inline bool mi_mempool_release_for_alloc(gfp_t gfp, unsigned int order)
{
	return false;
}
static inline void mi_mempool_retry_result(unsigned int order, bool success) {}
static inline void mi_mempool_set_scene(unsigned int scene) {}
#endif
#endif
