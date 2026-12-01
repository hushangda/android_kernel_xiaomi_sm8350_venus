/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_XIAOMI_MEMSW_STATE_H
#define _UAPI_LINUX_XIAOMI_MEMSW_STATE_H

#include <linux/ioctl.h>
#include <linux/types.h>

/*
 * Original Xiaomi OCTVM ABI uses _IO commands with pointer arguments.
 * Values and event fields are native unsigned long, measured in KiB.
 * The two flags occupy bytes 0 and 1; alignment gives a 40-byte LP64
 * event and a 20-byte ILP32 event.
 */
struct xiaomi_memsw_state_data {
	__u8 low_mem_triggered;
	__u8 low_swap_triggered;
	unsigned long mem_threshold;
	unsigned long swap_threshold;
	unsigned long current_freeram;
	unsigned long current_freeswap;
};

#define XIAOMI_MEMSW_IO_MAGIC 0xae
#define XIAOMI_MEMSW_GET_MEM	_IO(XIAOMI_MEMSW_IO_MAGIC, 0x11)
#define XIAOMI_MEMSW_SET_MEM	_IO(XIAOMI_MEMSW_IO_MAGIC, 0x12)
#define XIAOMI_MEMSW_GET_SWAP	_IO(XIAOMI_MEMSW_IO_MAGIC, 0x13)
#define XIAOMI_MEMSW_SET_SWAP	_IO(XIAOMI_MEMSW_IO_MAGIC, 0x14)
#define XIAOMI_MEMSW_GET_VERSION	_IO(XIAOMI_MEMSW_IO_MAGIC, 0x15)
#define XIAOMI_MEMSW_SET_VERSION	_IO(XIAOMI_MEMSW_IO_MAGIC, 0x16)

#endif
