// SPDX-License-Identifier: GPL-2.0-only
#ifndef _LINUX_MI_MTMR_H
#define _LINUX_MI_MTMR_H
#include <linux/types.h>
struct folio;
enum mi_mtmr_kind { MI_MTMR_RA, MI_MTMR_NOMAP, MI_MTMR_KINDS };
#ifdef CONFIG_XIAOMI_MI_MTMR
void mi_mtmr_track(struct folio *folio, enum mi_mtmr_kind kind);
void mi_mtmr_access(struct folio *folio, bool classic_lru);
bool mi_mtmr_scene_file_first(void);
void mi_mtmr_direct_reclaim_done(unsigned long pages);
void mi_mtmr_zram_sample(bool incompressible);
u64 mi_mtmr_zram_resident_huge(void);
#else
static inline void mi_mtmr_track(struct folio *folio, enum mi_mtmr_kind kind) {}
static inline void mi_mtmr_access(struct folio *folio, bool classic_lru) {}
static inline bool mi_mtmr_scene_file_first(void) { return false; }
static inline void mi_mtmr_direct_reclaim_done(unsigned long pages) {}
static inline void mi_mtmr_zram_sample(bool incompressible) {}
#endif
#endif
