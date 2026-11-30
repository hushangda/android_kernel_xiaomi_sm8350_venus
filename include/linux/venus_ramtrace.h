/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_VENUS_RAMTRACE_H
#define _LINUX_VENUS_RAMTRACE_H
#include <linux/types.h>
#ifdef CONFIG_VENUS_EARLY_RAM_TRACE
void venus_ramtrace_mark(u16 stage, unsigned long detail);
void venus_ramtrace_map(void);
void venus_ramtrace_panic(void);
void venus_ramtrace_handoff(phys_addr_t base, unsigned long size);
bool venus_ramtrace_in_handoff(void);
#else
static inline void venus_ramtrace_mark(u16 stage, unsigned long detail) { }
static inline void venus_ramtrace_map(void) { }
static inline void venus_ramtrace_panic(void) { }
static inline void venus_ramtrace_handoff(phys_addr_t base, unsigned long size) { }
static inline bool venus_ramtrace_in_handoff(void) { return false; }
#endif
#endif
