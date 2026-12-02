// SPDX-License-Identifier: GPL-2.0-only
#ifndef _MI_EXTENT_POOL_H
#define _MI_EXTENT_POOL_H

struct page;
#ifdef CONFIG_XIAOMI_DMA_EXTENT_POOL
struct page *mi_extent_take(unsigned int order);
#else
static inline struct page *mi_extent_take(unsigned int order) { return NULL; }
#endif
#ifdef CONFIG_XIAOMI_DMABUF_HUGETLB
bool mi_dma_large_enabled(void);
void mi_dma_large_account(unsigned int order, bool success);
#else
static inline bool mi_dma_large_enabled(void) { return false; }
static inline void mi_dma_large_account(unsigned int order, bool success) {}
#endif
#endif
