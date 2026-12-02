/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_MI_SMART_CACHE_H
#define _LINUX_MI_SMART_CACHE_H

#include <linux/types.h>
#include <linux/err.h>
#include <linux/kconfig.h>

struct inode;
struct file;
struct page;
struct folio;
struct address_space;
struct mem_cgroup;

#ifdef CONFIG_XIAOMI_SMART_CACHE
void mi_smart_cache_inode_free(struct inode *inode);
void mi_smart_cache_offline(struct mem_cgroup *memcg);
struct mem_cgroup *mi_smart_cache_charge_target(struct address_space *mapping,
					       struct folio *folio);
int mi_smart_cache_charge(struct address_space *mapping, struct folio *folio,
			  gfp_t gfp);
bool mi_smart_cache_protect(struct folio *folio, int priority);
void mi_smart_cache_account_charge(unsigned int pages, bool success);
#if IS_REACHABLE(CONFIG_OVERLAY_FS)
struct file *ovl_smart_cache_real_file(struct file *file);
#else
static inline struct file *ovl_smart_cache_real_file(struct file *file)
{
	return ERR_PTR(-EOPNOTSUPP);
}
#endif
#else
static inline void mi_smart_cache_inode_free(struct inode *inode) { }
static inline void mi_smart_cache_offline(struct mem_cgroup *memcg) { }
static inline bool mi_smart_cache_protect(struct folio *folio, int priority)
{
	return false;
}
#endif
#endif
