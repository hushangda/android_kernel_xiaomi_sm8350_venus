// SPDX-License-Identifier: GPL-2.0-only
/* QTI CE 32-bit compatibility syscall support for 64-bit systems. */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include <linux/qcedev.h>
#include <linux/compat.h>
#include "compat_qcedev.h"

static void compat_pmem_to_native(struct qcedev_pmem_info *dst,
				  const struct compat_qcedev_pmem_info *src)
{
	int i;

	dst->fd_src = src->fd_src;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		dst->src[i].offset = src->src[i].offset;
		dst->src[i].len = src->src[i].len;
	}
	dst->fd_dst = src->fd_dst;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		dst->dst[i].offset = src->dst[i].offset;
		dst->dst[i].len = src->dst[i].len;
	}
}

static void native_pmem_to_compat(struct compat_qcedev_pmem_info *dst,
				  const struct qcedev_pmem_info *src)
{
	int i;

	dst->fd_src = src->fd_src;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		dst->src[i].offset = src->src[i].offset;
		dst->src[i].len = src->src[i].len;
	}
	dst->fd_dst = src->fd_dst;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		dst->dst[i].offset = src->dst[i].offset;
		dst->dst[i].len = src->dst[i].len;
	}
}

static void compat_vbuf_to_native(struct qcedev_vbuf_info *dst,
				  const struct compat_qcedev_vbuf_info *src)
{
	int i;

	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		dst->src[i].vaddr = (u8 __user *)compat_ptr(src->src[i].vaddr);
		dst->src[i].len = src->src[i].len;
		dst->dst[i].vaddr = (u8 __user *)compat_ptr(src->dst[i].vaddr);
		dst->dst[i].len = src->dst[i].len;
	}
}

static void native_vbuf_to_compat(struct compat_qcedev_vbuf_info *dst,
				  const struct qcedev_vbuf_info *src)
{
	int i;

	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		dst->src[i].vaddr = ptr_to_compat(src->src[i].vaddr);
		dst->src[i].len = src->src[i].len;
		dst->dst[i].vaddr = ptr_to_compat(src->dst[i].vaddr);
		dst->dst[i].len = src->dst[i].len;
	}
}

static int compat_get_cipher_req(struct compat_qcedev_cipher_op_req __user *uarg,
				 struct qcedev_cipher_op_req *req)
{
	struct compat_qcedev_cipher_op_req in = {};

	if (copy_from_user(&in, uarg, sizeof(in)))
		return -EFAULT;

	memset(req, 0, sizeof(*req));
	req->use_pmem = in.use_pmem;
	if (in.use_pmem)
		compat_pmem_to_native(&req->pmem, &in.pmem);
	else
		compat_vbuf_to_native(&req->vbuf, &in.vbuf);
	req->entries = in.entries;
	req->data_len = in.data_len;
	req->in_place_op = in.in_place_op;
	memcpy(req->enckey, in.enckey, sizeof(req->enckey));
	req->encklen = in.encklen;
	memcpy(req->iv, in.iv, sizeof(req->iv));
	req->ivlen = in.ivlen;
	req->byteoffset = in.byteoffset;
	req->alg = in.alg;
	req->mode = in.mode;
	req->op = in.op;
	return 0;
}

static int compat_put_cipher_req(struct compat_qcedev_cipher_op_req __user *uarg,
				 const struct qcedev_cipher_op_req *req)
{
	struct compat_qcedev_cipher_op_req out = {};

	out.use_pmem = req->use_pmem;
	if (req->use_pmem)
		native_pmem_to_compat(&out.pmem, &req->pmem);
	else
		native_vbuf_to_compat(&out.vbuf, &req->vbuf);
	out.entries = req->entries;
	out.data_len = req->data_len;
	out.in_place_op = req->in_place_op;
	memcpy(out.enckey, req->enckey, sizeof(out.enckey));
	out.encklen = req->encklen;
	memcpy(out.iv, req->iv, sizeof(out.iv));
	out.ivlen = req->ivlen;
	out.byteoffset = req->byteoffset;
	out.alg = req->alg;
	out.mode = req->mode;
	out.op = req->op;
	return copy_to_user(uarg, &out, sizeof(out)) ? -EFAULT : 0;
}

static int compat_get_sha_req(struct compat_qcedev_sha_op_req __user *uarg,
			      struct qcedev_sha_op_req *req)
{
	struct compat_qcedev_sha_op_req in = {};
	int i;

	if (copy_from_user(&in, uarg, sizeof(in)))
		return -EFAULT;

	memset(req, 0, sizeof(*req));
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		req->data[i].vaddr = (u8 __user *)compat_ptr(in.data[i].vaddr);
		req->data[i].len = in.data[i].len;
	}
	req->entries = in.entries;
	req->data_len = in.data_len;
	memcpy(req->digest, in.digest, sizeof(req->digest));
	req->diglen = in.diglen;
	req->authkey = (u8 __user *)compat_ptr(in.authkey);
	req->authklen = in.authklen;
	req->alg = in.alg;
	return 0;
}

static int compat_put_sha_req(struct compat_qcedev_sha_op_req __user *uarg,
			      const struct qcedev_sha_op_req *req)
{
	struct compat_qcedev_sha_op_req out = {};
	int i;

	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		out.data[i].vaddr = ptr_to_compat(req->data[i].vaddr);
		out.data[i].len = req->data[i].len;
	}
	out.entries = req->entries;
	out.data_len = req->data_len;
	memcpy(out.digest, req->digest, sizeof(out.digest));
	out.diglen = req->diglen;
	out.authkey = ptr_to_compat(req->authkey);
	out.authklen = req->authklen;
	out.alg = req->alg;
	return copy_to_user(uarg, &out, sizeof(out)) ? -EFAULT : 0;
}

static int compat_get_map_req(struct compat_qcedev_map_buf_req __user *uarg,
			      struct qcedev_map_buf_req *req)
{
	struct compat_qcedev_map_buf_req in = {};
	int i;

	if (copy_from_user(&in, uarg, sizeof(in)))
		return -EFAULT;
	memset(req, 0, sizeof(*req));
	req->num_fds = in.num_fds;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		req->fd[i] = in.fd[i];
		req->fd_size[i] = in.fd_size[i];
		req->fd_offset[i] = in.fd_offset[i];
		req->buf_vaddr[i] = in.buf_vaddr[i];
	}
	return 0;
}

static int compat_put_map_req(struct compat_qcedev_map_buf_req __user *uarg,
			      const struct qcedev_map_buf_req *req)
{
	struct compat_qcedev_map_buf_req out = {};
	int i;

	out.num_fds = req->num_fds;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++) {
		out.fd[i] = req->fd[i];
		out.fd_size[i] = req->fd_size[i];
		out.fd_offset[i] = req->fd_offset[i];
		out.buf_vaddr[i] = req->buf_vaddr[i];
	}
	return copy_to_user(uarg, &out, sizeof(out)) ? -EFAULT : 0;
}

static int compat_get_unmap_req(struct compat_qcedev_unmap_buf_req __user *uarg,
				struct qcedev_unmap_buf_req *req)
{
	struct compat_qcedev_unmap_buf_req in = {};
	int i;

	if (copy_from_user(&in, uarg, sizeof(in)))
		return -EFAULT;
	memset(req, 0, sizeof(*req));
	req->num_fds = in.num_fds;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++)
		req->fd[i] = in.fd[i];
	return 0;
}

static int compat_put_unmap_req(struct compat_qcedev_unmap_buf_req __user *uarg,
				const struct qcedev_unmap_buf_req *req)
{
	struct compat_qcedev_unmap_buf_req out = {};
	int i;

	out.num_fds = req->num_fds;
	for (i = 0; i < QCEDEV_MAX_BUFFERS; i++)
		out.fd[i] = req->fd[i];
	return copy_to_user(uarg, &out, sizeof(out)) ? -EFAULT : 0;
}

static unsigned int convert_cmd(unsigned int cmd)
{
	switch (cmd) {
	case COMPAT_QCEDEV_IOCTL_ENC_REQ:
		return QCEDEV_IOCTL_ENC_REQ;
	case COMPAT_QCEDEV_IOCTL_DEC_REQ:
		return QCEDEV_IOCTL_DEC_REQ;
	case COMPAT_QCEDEV_IOCTL_SHA_INIT_REQ:
		return QCEDEV_IOCTL_SHA_INIT_REQ;
	case COMPAT_QCEDEV_IOCTL_SHA_UPDATE_REQ:
		return QCEDEV_IOCTL_SHA_UPDATE_REQ;
	case COMPAT_QCEDEV_IOCTL_SHA_FINAL_REQ:
		return QCEDEV_IOCTL_SHA_FINAL_REQ;
	case COMPAT_QCEDEV_IOCTL_GET_SHA_REQ:
		return QCEDEV_IOCTL_GET_SHA_REQ;
	case COMPAT_QCEDEV_IOCTL_GET_CMAC_REQ:
		return QCEDEV_IOCTL_GET_CMAC_REQ;
	case COMPAT_QCEDEV_IOCTL_MAP_BUF_REQ:
		return QCEDEV_IOCTL_MAP_BUF_REQ;
	case COMPAT_QCEDEV_IOCTL_UNMAP_BUF_REQ:
		return QCEDEV_IOCTL_UNMAP_BUF_REQ;
	default:
		return cmd;
	}
}

long compat_qcedev_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	long ret;
	int err;

	switch (cmd) {
	case COMPAT_QCEDEV_IOCTL_ENC_REQ:
	case COMPAT_QCEDEV_IOCTL_DEC_REQ: {
		struct compat_qcedev_cipher_op_req __user *uarg = compat_ptr(arg);
		struct qcedev_cipher_op_req req;

		err = compat_get_cipher_req(uarg, &req);
		if (err)
			return err;
		ret = qcedev_ioctl_kernel(file, convert_cmd(cmd), &req);
		err = compat_put_cipher_req(uarg, &req);
		return ret ? ret : err;
	}
	case COMPAT_QCEDEV_IOCTL_SHA_INIT_REQ:
	case COMPAT_QCEDEV_IOCTL_SHA_UPDATE_REQ:
	case COMPAT_QCEDEV_IOCTL_SHA_FINAL_REQ:
	case COMPAT_QCEDEV_IOCTL_GET_CMAC_REQ:
	case COMPAT_QCEDEV_IOCTL_GET_SHA_REQ: {
		struct compat_qcedev_sha_op_req __user *uarg = compat_ptr(arg);
		struct qcedev_sha_op_req req;

		err = compat_get_sha_req(uarg, &req);
		if (err)
			return err;
		ret = qcedev_ioctl_kernel(file, convert_cmd(cmd), &req);
		err = compat_put_sha_req(uarg, &req);
		return ret ? ret : err;
	}
	case COMPAT_QCEDEV_IOCTL_MAP_BUF_REQ: {
		struct compat_qcedev_map_buf_req __user *uarg = compat_ptr(arg);
		struct qcedev_map_buf_req req;

		err = compat_get_map_req(uarg, &req);
		if (err)
			return err;
		ret = qcedev_ioctl_kernel(file, convert_cmd(cmd), &req);
		err = compat_put_map_req(uarg, &req);
		return ret ? ret : err;
	}
	case COMPAT_QCEDEV_IOCTL_UNMAP_BUF_REQ: {
		struct compat_qcedev_unmap_buf_req __user *uarg = compat_ptr(arg);
		struct qcedev_unmap_buf_req req;

		err = compat_get_unmap_req(uarg, &req);
		if (err)
			return err;
		ret = qcedev_ioctl_kernel(file, convert_cmd(cmd), &req);
		err = compat_put_unmap_req(uarg, &req);
		return ret ? ret : err;
	}
	default:
		return -ENOIOCTLCMD;
	}
}
