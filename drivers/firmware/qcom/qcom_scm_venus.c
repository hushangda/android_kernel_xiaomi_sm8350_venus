// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm Lahaina firmware commands retained from the Venus BSP.
 * The SCM device, transport locks and argument allocation belong to the ACK driver.
 */
#include <linux/arm-smccc.h>
#include <linux/cpumask.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/qcom_scm.h>
#include <soc/qcom/qseecom_scm.h>
#include "../qcom_scm.h"
#include "qcom_scm_venus.h"

enum qcom_scm_arg_types {
	QCOM_SCM_VAL,
	QCOM_SCM_RO,
	QCOM_SCM_RW,
	QCOM_SCM_BUFVAL,
};

#define QCOM_SCM_ARGS_IMPL(num, a, b, c, d, e, f, g, h, i, j, ...) (\
			   (((a) & 0x3) << 4) | \
			   (((b) & 0x3) << 6) | \
			   (((c) & 0x3) << 8) | \
			   (((d) & 0x3) << 10) | \
			   (((e) & 0x3) << 12) | \
			   (((f) & 0x3) << 14) | \
			   (((g) & 0x3) << 16) | \
			   (((h) & 0x3) << 18) | \
			   (((i) & 0x3) << 20) | \
			   (((j) & 0x3) << 22) | \
			   ((num) & 0xf))

#define QCOM_SCM_ARGS(...) QCOM_SCM_ARGS_IMPL(__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)

#define QCOM_SCM_FLAG_COLDBOOT_CPU0	0x00
#define QCOM_SCM_FLAG_COLDBOOT_CPU1	0x01
#define QCOM_SCM_FLAG_COLDBOOT_CPU2	0x08
#define QCOM_SCM_FLAG_COLDBOOT_CPU3	0x20

#define QCOM_SCM_FLAG_WARMBOOT_CPU0	0x04
#define QCOM_SCM_FLAG_WARMBOOT_CPU1	0x02
#define QCOM_SCM_FLAG_WARMBOOT_CPU2	0x10
#define QCOM_SCM_FLAG_WARMBOOT_CPU3	0x40

struct qcom_scm_entry {
	int flag;
	void *entry;
};

static struct qcom_scm_entry qcom_scm_wb[] = {
	{ .flag = QCOM_SCM_FLAG_WARMBOOT_CPU0 },
	{ .flag = QCOM_SCM_FLAG_WARMBOOT_CPU1 },
	{ .flag = QCOM_SCM_FLAG_WARMBOOT_CPU2 },
	{ .flag = QCOM_SCM_FLAG_WARMBOOT_CPU3 },
};


static int venus_do_assign_mem(struct device *dev, phys_addr_t mem_region,
			  size_t mem_sz, phys_addr_t src, size_t src_sz,
			  phys_addr_t dest, size_t dest_sz)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MP_ASSIGN,
		.owner = ARM_SMCCC_OWNER_SIP,
	};

	desc.args[0] = mem_region;
	desc.args[1] = mem_sz;
	desc.args[2] = src;
	desc.args[3] = src_sz;
	desc.args[4] = dest;
	desc.args[5] = dest_sz;
	desc.args[6] = 0;

	desc.arginfo = QCOM_SCM_ARGS(7, QCOM_SCM_RO, QCOM_SCM_VAL,
				     QCOM_SCM_RO, QCOM_SCM_VAL, QCOM_SCM_RO,
				     QCOM_SCM_VAL, QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	return ret ? : desc.res[0];
}

static int venus_do_camera_protect_phy_lanes(struct device *dev, bool protect,
					 u64 regmask)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_CAMERA,
		.cmd = QCOM_SCM_CAMERA_PROTECT_PHY_LANES,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = protect;
	desc.args[1] = regmask;
	desc.arginfo = QCOM_SCM_ARGS(2);

	return venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
}

static int venus_do_create_shm_bridge(struct device *dev, u64 pfn_and_ns_perm_flags,
			u64 ipfn_and_s_perm_flags, u64 size_and_flags,
			u64 ns_vmids, u64 *handle)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MEMP_SHM_BRDIGE_CREATE,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = pfn_and_ns_perm_flags;
	desc.args[1] = ipfn_and_s_perm_flags;
	desc.args[2] = size_and_flags;
	desc.args[3] = ns_vmids;

	desc.arginfo = QCOM_SCM_ARGS(4, QCOM_SCM_VAL, QCOM_SCM_VAL,
					QCOM_SCM_VAL, QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	if (handle)
		*handle = desc.res[1];

	return ret ? : desc.res[0];
}

static bool venus_do_dcvs_ca_available(struct device *dev)
{
	return venus_scm_available(dev, QCOM_SCM_SVC_DCVS,
					    QCOM_SCM_DCVS_INIT_CA_V2) &&
	       venus_scm_available(dev, QCOM_SCM_SVC_DCVS,
					    QCOM_SCM_DCVS_UPDATE_CA_V2);
}

static bool venus_do_dcvs_core_available(struct device *dev)
{
	return venus_scm_available(dev, QCOM_SCM_SVC_DCVS,
					    QCOM_SCM_DCVS_INIT) &&
	       venus_scm_available(dev, QCOM_SCM_SVC_DCVS,
					    QCOM_SCM_DCVS_UPDATE) &&
	       venus_scm_available(dev, QCOM_SCM_SVC_DCVS,
					    QCOM_SCM_DCVS_RESET);
}

static int venus_do_dcvs_init_ca_v2(struct device *dev, phys_addr_t addr,
			       size_t size)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_DCVS,
		.cmd = QCOM_SCM_DCVS_INIT_CA_V2,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = addr;
	desc.args[1] = size;
	desc.arginfo = QCOM_SCM_ARGS(2, QCOM_SCM_RW, QCOM_SCM_VAL);

	return venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
}

static int venus_do_dcvs_init_v2(struct device *dev, phys_addr_t addr, size_t size,
			    int *version)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_DCVS,
		.cmd = QCOM_SCM_DCVS_INIT_V2,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = addr;
	desc.args[1] = size;
	desc.arginfo = QCOM_SCM_ARGS(2, QCOM_SCM_RW, QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	if (ret >= 0)
		*version = desc.res[0];
	return ret;
}

static int venus_do_dcvs_reset(struct device *dev)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_DCVS,
		.cmd = QCOM_SCM_DCVS_RESET,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	return venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
}

static int venus_do_dcvs_update(struct device *dev, int level, s64 total_time,
			   s64 busy_time)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_DCVS,
		.cmd = QCOM_SCM_DCVS_UPDATE,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = level;
	desc.args[1] = total_time;
	desc.args[2] = busy_time;
	desc.arginfo = QCOM_SCM_ARGS(3);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_ATOMIC);

	return ret ? : desc.res[0];
}

static int venus_do_dcvs_update_ca_v2(struct device *dev, int level, s64 total_time,
				 s64 busy_time, int context_count)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_DCVS,
		.cmd = QCOM_SCM_DCVS_UPDATE_CA_V2,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = level;
	desc.args[1] = total_time;
	desc.args[2] = busy_time;
	desc.args[3] = context_count;
	desc.arginfo = QCOM_SCM_ARGS(4);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
	return ret ? : desc.res[0];
}

static int venus_do_dcvs_update_v2(struct device *dev, int level, s64 total_time,
			     s64 busy_time)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_DCVS,
		.cmd = QCOM_SCM_DCVS_UPDATE_V2,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = level;
	desc.args[1] = total_time;
	desc.args[2] = busy_time;
	desc.arginfo = QCOM_SCM_ARGS(3);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
	return ret ? : desc.res[0];
}

static int venus_do_delete_shm_bridge(struct device *dev, u64 handle)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MEMP_SHM_BRIDGE_DELETE,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = handle;
	desc.arginfo = QCOM_SCM_ARGS(1, QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	return ret;
}

static void venus_do_disable_sdi(struct device *dev)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_BOOT,
		.cmd = QCOM_SCM_BOOT_WDOG_DEBUG_PART,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = 1;
	desc.args[1] = 0;
	desc.arginfo = QCOM_SCM_ARGS(2);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_ATOMIC);
	if (ret)
		pr_err("Failed to disable secure wdog debug: %d\n", ret);
}

static int venus_do_enable_shm_bridge(struct device *dev)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MEMP_SHM_BRIDGE_ENABLE,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	return ret ? : desc.res[0];
}

static int venus_do_get_sec_dump_state(struct device *dev, u32 *dump_state)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_UTIL,
		.cmd = QCOM_SCM_UTIL_GET_SEC_DUMP_STATE,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	if (dump_state)
		*dump_state = desc.res[0];

	return ret;
}

static int venus_do_invoke_callback_response(struct device *dev, phys_addr_t out_buf,
	size_t out_buf_size, int32_t *result, u64 *response_type,
	unsigned int *data)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_SMCINVOKE,
		.cmd = QCOM_SCM_SMCINVOKE_CB_RSP,
		.owner = ARM_SMCCC_OWNER_TRUSTED_OS
	};

	desc.args[0] = out_buf;
	desc.args[1] = out_buf_size;
	desc.arginfo = QCOM_SCM_ARGS(2, QCOM_SCM_RW, QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORETRY);

	if (result)
		*result = desc.res[1];

	if (response_type)
		*response_type = desc.res[0];

	if (data)
		*data = desc.res[2];

	return ret;
}

static int venus_do_invoke_smc(struct device *dev, phys_addr_t in_buf,
	size_t in_buf_size, phys_addr_t out_buf, size_t out_buf_size,
	int32_t *result, u64 *response_type, unsigned int *data)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_SMCINVOKE,
		.cmd = QCOM_SCM_SMCINVOKE_INVOKE,
		.owner = ARM_SMCCC_OWNER_TRUSTED_OS
	};

	desc.args[0] = in_buf;
	desc.args[1] = in_buf_size;
	desc.args[2] = out_buf;
	desc.args[3] = out_buf_size;
	desc.arginfo = QCOM_SCM_ARGS(4, QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_RW,
					QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORETRY);

	if (result)
		*result = desc.res[1];

	if (response_type)
		*response_type = desc.res[0];

	if (data)
		*data = desc.res[2];

	return ret;
}

static int venus_do_invoke_smc_legacy(struct device *dev, phys_addr_t in_buf,
        size_t in_buf_size, phys_addr_t out_buf, size_t out_buf_size,
        int32_t *result, u64 *response_type, unsigned int *data)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_SMCINVOKE,
		.cmd = QCOM_SCM_SMCINVOKE_INVOKE_LEGACY,
		.owner = ARM_SMCCC_OWNER_TRUSTED_OS
	};

	desc.args[0] = in_buf;
	desc.args[1] = in_buf_size;
	desc.args[2] = out_buf;
	desc.args[3] = out_buf_size;
	desc.arginfo = QCOM_SCM_ARGS(4, QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_RW,
					QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORETRY);

	if (result)
		*result = desc.res[1];

	if (response_type)
		*response_type = desc.res[0];

	if (data)
		*data = desc.res[2];

	return ret;
}

static int venus_do_io_reset(struct device *dev)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_IO,
		.cmd = QCOM_SCM_IO_RESET,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.arginfo = QCOM_SCM_ARGS(2);

	return venus_scm_call(dev, &desc, VENUS_SCM_ATOMIC);
}

static int venus_do_io_writel(struct device *dev, phys_addr_t addr, unsigned int val)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_IO,
		.cmd = QCOM_SCM_IO_WRITE,
		.owner = ARM_SMCCC_OWNER_SIP,
	};

	desc.args[0] = addr;
	desc.args[1] = val;
	desc.arginfo = QCOM_SCM_ARGS(2);

	return venus_scm_call(dev, &desc, VENUS_SCM_ATOMIC);
}

static int venus_do_kgsl_set_smmu_aperture(struct device *dev,
					unsigned int num_context_bank)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MP_CP_SMMU_APERTURE_ID,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = 0xffff0000 | ((QCOM_SCM_CP_APERTURE_REG & 0xff) << 8) |
			(num_context_bank & 0xff);
	desc.args[1] = 0xffffffff;
	desc.args[2] = 0xffffffff;
	desc.args[3] = 0xffffffff;
	desc.arginfo = QCOM_SCM_ARGS(4);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	return ret;
}

static int venus_do_mem_protect_region_id(struct device *dev, phys_addr_t paddr,
					size_t size)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MP_MEM_PROTECT_REGION_ID,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = paddr;
	desc.args[1] = size;
	desc.arginfo = QCOM_SCM_ARGS(2, QCOM_SCM_RO, QCOM_SCM_VAL);

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	return ret;
}

static int venus_do_mem_protect_sd_ctrl(struct device *dev, u32 devid,
				phys_addr_t mem_addr, u64 mem_size, u32 vmid)
{
	int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MP_CMD_SD_CTRL,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = devid;
	desc.args[1] = mem_addr;
	desc.args[2] = mem_size;
	desc.args[3] = vmid;
	desc.arginfo = QCOM_SCM_ARGS(4, QCOM_SCM_VAL,
				     QCOM_SCM_RW, QCOM_SCM_VAL, QCOM_SCM_VAL);
	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);

	return ret ? : desc.res[0];
}

static int venus_do_mem_protect_video(struct device *dev,
				u32 cp_start, u32 cp_size,
				u32 cp_nonpixel_start, u32 cp_nonpixel_size)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_MP,
		.cmd = QCOM_SCM_MP_MEM_PROTECT_VIDEO,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = cp_start;
	desc.args[1] = cp_size;
	desc.args[2] = cp_nonpixel_start;
	desc.args[3] = cp_nonpixel_size;
	desc.arginfo = QCOM_SCM_ARGS(4);

	return venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
}

static int venus_do_qseecom_do(struct device *dev, u32 cmd_id, struct scm_desc *desc,
			  bool retry)
{
	int _ret;
	struct venus_scm_desc _desc = {};

	memcpy(&_desc.args, desc->args, sizeof(_desc.args));
	_desc.owner = (cmd_id & 0x3f000000) >> 24;
	_desc.svc = (cmd_id & 0xff00) >> 8;
	_desc.cmd = (cmd_id & 0xff);
	_desc.arginfo = desc->arginfo;

	if (retry)
		_ret = venus_scm_call(dev, &_desc, VENUS_SCM_NORMAL);
	else
		_ret = venus_scm_call(dev, &_desc, VENUS_SCM_NORETRY);

	memcpy(desc->ret, &_desc.res, sizeof(_desc.res));

	return _ret;
}

static int venus_do_sec_wdog_deactivate(struct device *dev)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_BOOT,
		.cmd = QCOM_SCM_BOOT_SEC_WDOG_DIS,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = 1;
	desc.arginfo = QCOM_SCM_ARGS(1);

	return venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
}

static int venus_do_set_cold_boot_addr(struct device *dev, void *entry,
				  const cpumask_t *cpus)
{
	int flags = 0;
	int cpu;
	int scm_cb_flags[] = {
		QCOM_SCM_FLAG_COLDBOOT_CPU0,
		QCOM_SCM_FLAG_COLDBOOT_CPU1,
		QCOM_SCM_FLAG_COLDBOOT_CPU2,
		QCOM_SCM_FLAG_COLDBOOT_CPU3,
	};
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_BOOT,
		.cmd = QCOM_SCM_BOOT_SET_ADDR,
		.owner = ARM_SMCCC_OWNER_SIP,
	};

	if (!cpus || (cpus && cpumask_empty(cpus)))
		return -EINVAL;

	for_each_cpu(cpu, cpus) {
		if (cpu < ARRAY_SIZE(scm_cb_flags))
			flags |= scm_cb_flags[cpu];
		else
			return -EINVAL;
	}

	desc.args[0] = flags;
	desc.args[1] = virt_to_phys(entry);
	desc.arginfo = QCOM_SCM_ARGS(2);

	return venus_scm_call(dev, &desc, VENUS_SCM_ATOMIC);
}

static int venus_do_set_dload_mode(struct device *dev, enum qcom_download_mode mode)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_BOOT,
		.cmd = QCOM_SCM_BOOT_SET_DLOAD_MODE,
		.owner = ARM_SMCCC_OWNER_SIP,
	};

	desc.args[0] = mode;
	desc.args[1] = 0;
	desc.arginfo = QCOM_SCM_ARGS(2);

	return venus_scm_call(dev, &desc, VENUS_SCM_ATOMIC);
}

static int venus_do_set_warm_boot_addr(struct device *dev, void *entry,
				  const cpumask_t *cpus)
{
	int ret;
	int flags = 0;
	int cpu;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_BOOT,
		.cmd = QCOM_SCM_BOOT_SET_ADDR,
		.owner = ARM_SMCCC_OWNER_SIP,
	};

	/*
	 * Reassign only if we are switching from hotplug entry point
	 * to cpuidle entry point or vice versa.
	 */
	for_each_cpu(cpu, cpus) {
		if (cpu >= ARRAY_SIZE(qcom_scm_wb))
			return -EINVAL;
		if (entry == qcom_scm_wb[cpu].entry)
			continue;
		flags |= qcom_scm_wb[cpu].flag;
	}

	/* No change in entry function */
	if (!flags)
		return 0;

	desc.args[0] = virt_to_phys(entry);
	desc.args[1] = flags;
	desc.arginfo = QCOM_SCM_ARGS(2);
	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
	if (!ret) {
		for_each_cpu(cpu, cpus)
			qcom_scm_wb[cpu].entry = entry;
	}

	return ret;
}

static int venus_do_smmu_notify_secure_lut(struct device *dev, u64 dev_id,
				      bool secure)
{
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_SMMU_PROGRAM,
		.cmd = QCOM_SCM_SMMU_SECURE_LUT,
		.owner = ARM_SMCCC_OWNER_SIP
	};

	desc.args[0] = dev_id;
	desc.args[1] = secure;
	desc.arginfo = QCOM_SCM_ARGS(2);

	return venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
}

static int venus_do_tsens_reinit(struct device *dev, int *tsens_ret)
{
	unsigned int ret;
	struct venus_scm_desc desc = {
		.svc = QCOM_SCM_SVC_TSENS,
		.cmd = QCOM_SCM_TSENS_INIT_ID,
	};

	ret = venus_scm_call(dev, &desc, VENUS_SCM_NORMAL);
	if (tsens_ret)
		*tsens_ret = desc.res[0];

	return ret;
}

int qcom_scm_assign_mem_regions(struct qcom_scm_mem_map_info *mem_regions,
				size_t mem_regions_sz, u32 *srcvms,
				size_t src_sz,
				struct qcom_scm_current_perm_info *newvms,
				size_t newvms_sz)
{
	return venus_do_assign_mem(venus_scm_device(),
				     virt_to_phys(mem_regions), mem_regions_sz,
				     virt_to_phys(srcvms), src_sz,
				     virt_to_phys(newvms), newvms_sz);
}
EXPORT_SYMBOL(qcom_scm_assign_mem_regions);

int qcom_scm_camera_protect_phy_lanes(bool protect, u64 regmask)
{
	return venus_do_camera_protect_phy_lanes(venus_scm_device(), protect,
						    regmask);
}
EXPORT_SYMBOL(qcom_scm_camera_protect_phy_lanes);

int qcom_scm_create_shm_bridge(u64 pfn_and_ns_perm_flags,
	u64 ipfn_and_s_perm_flags, u64 size_and_flags, u64 ns_vmids,
	u64 *handle)
{
	return venus_do_create_shm_bridge(venus_scm_device(),
				pfn_and_ns_perm_flags, ipfn_and_s_perm_flags,
				size_and_flags, ns_vmids, handle);
}
EXPORT_SYMBOL(qcom_scm_create_shm_bridge);

bool qcom_scm_dcvs_ca_available(void)
{
	return venus_do_dcvs_ca_available(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_dcvs_ca_available);

bool qcom_scm_dcvs_core_available(void)
{
	return venus_do_dcvs_core_available(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_dcvs_core_available);

int qcom_scm_dcvs_init_ca_v2(phys_addr_t addr, size_t size)
{
	return venus_do_dcvs_init_ca_v2(venus_scm_device(), addr, size);
}
EXPORT_SYMBOL(qcom_scm_dcvs_init_ca_v2);

int qcom_scm_dcvs_init_v2(phys_addr_t addr, size_t size, int *version)
{
	return venus_do_dcvs_init_v2(venus_scm_device(), addr, size, version);
}
EXPORT_SYMBOL(qcom_scm_dcvs_init_v2);

int qcom_scm_dcvs_reset(void)
{
	return venus_do_dcvs_reset(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_dcvs_reset);

int qcom_scm_dcvs_update(int level, s64 total_time, s64 busy_time)
{
	return venus_do_dcvs_update(venus_scm_device(), level, total_time, busy_time);
}
EXPORT_SYMBOL(qcom_scm_dcvs_update);

int qcom_scm_dcvs_update_ca_v2(int level, s64 total_time, s64 busy_time,
			       int context_count)
{
	return venus_do_dcvs_update_ca_v2(venus_scm_device(), level, total_time,
					    busy_time, context_count);
}
EXPORT_SYMBOL(qcom_scm_dcvs_update_ca_v2);

int qcom_scm_dcvs_update_v2(int level, s64 total_time, s64 busy_time)
{
	return venus_do_dcvs_update_v2(venus_scm_device(), level, total_time,
					 busy_time);
}
EXPORT_SYMBOL(qcom_scm_dcvs_update_v2);

int qcom_scm_delete_shm_bridge(u64 handle)
{
	return venus_do_delete_shm_bridge(venus_scm_device(), handle);
}
EXPORT_SYMBOL(qcom_scm_delete_shm_bridge);

void qcom_scm_disable_sdi(void)
{
	venus_do_disable_sdi(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_disable_sdi);

int qcom_scm_enable_shm_bridge(void)
{
	return venus_do_enable_shm_bridge(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_enable_shm_bridge);

int qcom_scm_get_sec_dump_state(u32 *dump_state)
{
	return venus_do_get_sec_dump_state(venus_scm_device(),
						dump_state);
}
EXPORT_SYMBOL(qcom_scm_get_sec_dump_state);

int qcom_scm_invoke_callback_response(phys_addr_t out_buf,
	size_t out_buf_size, int32_t *result, u64 *response_type,
	unsigned int *data)
{
	return venus_do_invoke_callback_response(venus_scm_device(), out_buf,
			out_buf_size, result, response_type, data);
}
EXPORT_SYMBOL(qcom_scm_invoke_callback_response);

int qcom_scm_invoke_smc(phys_addr_t in_buf, size_t in_buf_size,
		phys_addr_t out_buf, size_t out_buf_size, int32_t *result,
		u64 *response_type, unsigned int *data)
{
	return venus_do_invoke_smc(venus_scm_device(), in_buf, in_buf_size, out_buf,
			out_buf_size, result, response_type, data);
}
EXPORT_SYMBOL(qcom_scm_invoke_smc);

int qcom_scm_invoke_smc_legacy(phys_addr_t in_buf, size_t in_buf_size,
		phys_addr_t out_buf, size_t out_buf_size, int32_t *result,
		u64 *response_type, unsigned int *data)
{
	return venus_do_invoke_smc_legacy(venus_scm_device(), in_buf, in_buf_size, out_buf,
		out_buf_size, result, response_type, data);
}
EXPORT_SYMBOL(qcom_scm_invoke_smc_legacy);

int qcom_scm_io_reset(void)
{
	return venus_do_io_reset(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_io_reset);

int qcom_scm_kgsl_set_smmu_aperture(unsigned int num_context_bank)
{
	return venus_do_kgsl_set_smmu_aperture(venus_scm_device(),
						num_context_bank);
}
EXPORT_SYMBOL(qcom_scm_kgsl_set_smmu_aperture);

int qcom_scm_mem_protect_region_id(phys_addr_t paddr, size_t size)
{
	return venus_do_mem_protect_region_id(venus_scm_device(),
								paddr, size);
}
EXPORT_SYMBOL(qcom_scm_mem_protect_region_id);

int qcom_scm_mem_protect_sd_ctrl(u32 devid, phys_addr_t mem_addr, u64 mem_size,
				u32 vmid)
{
	return venus_do_mem_protect_sd_ctrl(venus_scm_device(), devid, mem_addr,
						mem_size, vmid);
}
EXPORT_SYMBOL(qcom_scm_mem_protect_sd_ctrl);

int qcom_scm_mem_protect_video(u32 cp_start, u32 cp_size,
			       u32 cp_nonpixel_start, u32 cp_nonpixel_size)
{
	return venus_do_mem_protect_video(venus_scm_device(), cp_start, cp_size,
					cp_nonpixel_start, cp_nonpixel_size);
}
EXPORT_SYMBOL(qcom_scm_mem_protect_video);

int qcom_scm_qseecom_call(u32 cmd_id, struct scm_desc *desc)
{
	return venus_do_qseecom_do(venus_scm_device(), cmd_id, desc,
				     true);
}
EXPORT_SYMBOL(qcom_scm_qseecom_call);

int qcom_scm_qseecom_call_noretry(u32 cmd_id, struct scm_desc *desc)
{
	return venus_do_qseecom_do(venus_scm_device(), cmd_id, desc,
				     false);
}
EXPORT_SYMBOL(qcom_scm_qseecom_call_noretry);

int qcom_scm_sec_wdog_deactivate(void)
{
	return venus_do_sec_wdog_deactivate(venus_scm_device());
}
EXPORT_SYMBOL(qcom_scm_sec_wdog_deactivate);

void qcom_scm_set_download_mode(enum qcom_download_mode mode,
				phys_addr_t tcsr_boot_misc)
{
	int ret = -EINVAL;
	struct device *dev = venus_scm_device();

	if (tcsr_boot_misc || venus_scm_dload_address()) {
		ret = venus_do_io_writel(dev,
				tcsr_boot_misc ? : venus_scm_dload_address(),
				mode);
	} else
		ret = venus_do_set_dload_mode(dev, mode);

	if (ret)
		dev_err(dev, "failed to set download mode: %d\n", ret);
}
EXPORT_SYMBOL(qcom_scm_set_download_mode);

int qcom_scm_smmu_notify_secure_lut(u64 dev_id, bool secure)
{
	return venus_do_smmu_notify_secure_lut(venus_scm_device(), dev_id, secure);
}
EXPORT_SYMBOL(qcom_scm_smmu_notify_secure_lut);

int qcom_scm_tsens_reinit(int *tsens_ret)
{
	return venus_do_tsens_reinit(venus_scm_device(), tsens_ret);
}
EXPORT_SYMBOL(qcom_scm_tsens_reinit);

int qcom_scm_set_cold_boot_addr(void *entry, const cpumask_t *cpus)
{
	return venus_do_set_cold_boot_addr(venus_scm_device(), entry,
					     cpus);
}
EXPORT_SYMBOL(qcom_scm_set_cold_boot_addr);

int qcom_scm_set_warm_boot_addr(void *entry, const cpumask_t *cpus)
{
	return venus_do_set_warm_boot_addr(venus_scm_device(), entry, cpus);
}
EXPORT_SYMBOL(qcom_scm_set_warm_boot_addr);
