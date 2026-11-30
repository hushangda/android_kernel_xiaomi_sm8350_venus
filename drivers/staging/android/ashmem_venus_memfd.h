/* SPDX-License-Identifier: GPL-2.0 */
#ifndef ASHMEM_VENUS_MEMFD_H
#define ASHMEM_VENUS_MEMFD_H

#include <linux/capability.h>
#include <linux/dcache.h>
#include <linux/fs.h>
#include <linux/memfd.h>
#include <linux/mman.h>
#include <linux/uaccess.h>

#include "ashmem.h"

static long ashmem_memfd_get_name(struct file *file, void __user *arg)
{
	static const char prefix[] = "memfd:";
	struct name_snapshot snapshot;
	const unsigned char *name;
	char buf[ASHMEM_NAME_LEN];
	size_t len;

	take_dentry_name_snapshot(&snapshot, file->f_path.dentry);
	name = snapshot.name.name;
	len = snapshot.name.len;
	if (len >= sizeof(prefix) - 1 && !memcmp(name, prefix, sizeof(prefix) - 1)) {
		name += sizeof(prefix) - 1;
		len -= sizeof(prefix) - 1;
	}
	len = min(len, sizeof(buf) - 1);
	memcpy(buf, name, len);
	buf[len] = '\0';
	release_dentry_name_snapshot(&snapshot);

	return copy_to_user(arg, buf, len + 1) ? -EFAULT : 0;
}

long ashmem_memfd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	const unsigned int write_seals = F_SEAL_WRITE | F_SEAL_FUTURE_WRITE;
	struct inode *inode = file_inode(file);
	long seals;

	switch (cmd) {
	case ASHMEM_GET_NAME:
		return ashmem_memfd_get_name(file, (void __user *)arg);
	case ASHMEM_GET_SIZE:
		return i_size_read(inode);
	case ASHMEM_SET_PROT_MASK:
#ifdef CONFIG_COMPAT
	case COMPAT_ASHMEM_SET_PROT_MASK:
#endif
		seals = memfd_fcntl(file, F_GET_SEALS, 0);
		if (seals < 0)
			return seals;
		if (seals & write_seals)
			return (arg & PROT_WRITE) ? -EINVAL : 0;
		if (!(arg & PROT_WRITE))
			return memfd_fcntl(file, F_ADD_SEALS, F_SEAL_FUTURE_WRITE);
		return 0;
	case ASHMEM_GET_PROT_MASK:
		seals = memfd_fcntl(file, F_GET_SEALS, 0);
		if (seals < 0)
			return seals;
		return PROT_READ | PROT_EXEC | ((seals & write_seals) ? 0 : PROT_WRITE);
	case ASHMEM_GET_FILE_ID:
		return put_user(inode->i_ino, (unsigned long __user *)arg);
#ifdef CONFIG_COMPAT
	case COMPAT_ASHMEM_GET_FILE_ID:
		return put_user((compat_ulong_t)inode->i_ino,
				(compat_ulong_t __user *)compat_ptr(arg));
#endif
	case ASHMEM_PIN:
		return ASHMEM_NOT_PURGED;
	case ASHMEM_UNPIN:
		return 0;
	case ASHMEM_GET_PIN_STATUS:
		return ASHMEM_IS_PINNED;
	case ASHMEM_PURGE_ALL_CACHES:
		return capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
	case ASHMEM_SET_NAME:
	case ASHMEM_SET_SIZE:
#ifdef CONFIG_COMPAT
	case COMPAT_ASHMEM_SET_SIZE:
#endif
		return -EINVAL;
	default:
		return -ENOTTY;
	}
}

#endif /* ASHMEM_VENUS_MEMFD_H */
