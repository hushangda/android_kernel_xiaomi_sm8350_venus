// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm Venus SCMI MEMLAT vendor protocol (0x80), ACK 6.1 API. */
#include <linux/module.h>
#include <linux/scmi_qcom_protocol.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "protocols.h"

#define MAX_MAP_ENTRIES 14
#define MAX_PMU_ENTRIES 24
#define SCMI_VENDOR_MSG_START 3
#define SCMI_VENDOR_MSG_MODULE_START 16
#define SCMI_MAX_RX_SIZE 128
#define SCMI_MAX_GET_DATA_SIZE 124

enum scmi_memlat_protocol_cmd {
	MEMLAT_SET_LOG_LEVEL = SCMI_VENDOR_MSG_START,
	MEMLAT_SET_CPU_GROUP = SCMI_VENDOR_MSG_MODULE_START,
	MEMLAT_SET_MONITOR,
	MEMLAT_COMMON_PMU_MAP,
	MEMLAT_MON_PMU_MAP,
	MEMLAT_RATIO_CEIL,
	MEMLAT_STALL_FLOOR,
	MEMLAT_L3_L2WB_PCT,
	MEMLAT_L3_IPM_FILTER,
	MEMLAT_SAMPLE_MS,
	MEMLAT_MON_FREQ_MAP,
	MEMLAT_SET_MIN_FREQ,
	MEMLAT_SET_MAX_FREQ,
	MEMLAT_START_MONITOR,
	MEMLAT_STOP_MONITOR,
	MEMLAT_GET_DATA = 0xFF,
};

struct node_msg {
	__le32 cpumask;
	__le32 mon_type;
};

struct scalar_param_msg {
	__le32 cpumask;
	__le32 mon_type;
	__le32 val;
};

struct map_table {
	__le32 v1;
	__le32 v2;
};

struct map_param_msg {
	__le32 cpumask;
	__le32 mon_type;
	__le32 nr_rows;
	struct map_table tbl[MAX_MAP_ENTRIES];
};

struct pmu_map_msg {
	__le32 cpumask;
	__le32 mon_type;
	__le32 nr_entries;
	__le32 pmu[MAX_PMU_ENTRIES];
};

static int scmi_set_cpugrp_mon(const struct scmi_protocol_handle *ph,
			       u32 cpus_mpidr, u32 mon_type, u8 msg_id)
{
	struct scmi_xfer *t;
	struct node_msg *msg;
	int ret;

	ret = ph->xops->xfer_get_init(ph, msg_id, sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;

	msg = t->tx.buf;
	msg->cpumask = cpu_to_le32(cpus_mpidr);
	msg->mon_type = cpu_to_le32(mon_type);
	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_set_mon(const struct scmi_protocol_handle *ph,
			u32 cpus_mpidr, u32 mon_type)
{
	return scmi_set_cpugrp_mon(ph, cpus_mpidr, mon_type,
				   MEMLAT_SET_MONITOR);
}

static int scmi_set_cpu_grp(const struct scmi_protocol_handle *ph,
			    u32 cpus_mpidr, u32 mon_type)
{
	return scmi_set_cpugrp_mon(ph, cpus_mpidr, mon_type,
				   MEMLAT_SET_CPU_GROUP);
}

static int scmi_send_pmu_map_command(const struct scmi_protocol_handle *ph,
				     u32 cpus_mpidr, u32 mon_type,
				     u32 nr_entries, void *buf, u8 msg_id)
{
	struct scmi_xfer *t;
	struct pmu_map_msg *msg;
	struct map_table *src = buf;
	u32 i;
	int ret;

	if (nr_entries > MAX_PMU_ENTRIES)
		return -EINVAL;

	ret = ph->xops->xfer_get_init(ph, msg_id, sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;

	msg = t->tx.buf;
	msg->cpumask = cpu_to_le32(cpus_mpidr);
	msg->mon_type = cpu_to_le32(mon_type);
	msg->nr_entries = cpu_to_le32(nr_entries);
	for (i = 0; i < nr_entries; i++)
		msg->pmu[i] = cpu_to_le32(src[i].v2);

	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_common_pmu_map(const struct scmi_protocol_handle *ph,
			       u32 cpus_mpidr, u32 mon_type,
			       u32 nr_entries, void *buf)
{
	return scmi_send_pmu_map_command(ph, cpus_mpidr, mon_type,
					 nr_entries, buf, MEMLAT_COMMON_PMU_MAP);
}

static int scmi_mon_pmu_map(const struct scmi_protocol_handle *ph,
			    u32 cpus_mpidr, u32 mon_type,
			    u32 nr_entries, void *buf)
{
	return scmi_send_pmu_map_command(ph, cpus_mpidr, mon_type,
					 nr_entries, buf, MEMLAT_MON_PMU_MAP);
}

static int scmi_freq_map(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type,
			 u32 nr_rows, void *buf)
{
	struct scmi_xfer *t;
	struct map_param_msg *msg;
	struct map_table *dst, *src = buf;
	u32 i;
	int ret;

	if (nr_rows > MAX_MAP_ENTRIES)
		return -EINVAL;

	ret = ph->xops->xfer_get_init(ph, MEMLAT_MON_FREQ_MAP,
				      sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;

	msg = t->tx.buf;
	msg->cpumask = cpu_to_le32(cpus_mpidr);
	msg->mon_type = cpu_to_le32(mon_type);
	msg->nr_rows = cpu_to_le32(nr_rows);
	dst = msg->tbl;
	for (i = 0; i < nr_rows; i++) {
		dst[i].v1 = cpu_to_le32(src[i].v1);
		dst[i].v2 = cpu_to_le32(src[i].v2);
	}

	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_set_scalar_param(const struct scmi_protocol_handle *ph,
				 u32 cpus_mpidr, u32 mon_type,
				 u32 val, u8 msg_id)
{
	struct scmi_xfer *t;
	struct scalar_param_msg *msg;
	int ret;

	ret = ph->xops->xfer_get_init(ph, msg_id, sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;
	msg = t->tx.buf;
	msg->cpumask = cpu_to_le32(cpus_mpidr);
	msg->mon_type = cpu_to_le32(mon_type);
	msg->val = cpu_to_le32(val);
	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_ratio_ceil(const struct scmi_protocol_handle *ph,
			   u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_RATIO_CEIL);
}

static int scmi_stall_floor(const struct scmi_protocol_handle *ph,
			    u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_STALL_FLOOR);
}

static int scmi_l2wb_pct(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_L3_L2WB_PCT);
}

static int scmi_l2wb_filter(const struct scmi_protocol_handle *ph,
			    u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_L3_IPM_FILTER);
}

static int scmi_sample_ms(const struct scmi_protocol_handle *ph,
			  u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_SAMPLE_MS);
}

static int scmi_min_freq(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_SET_MIN_FREQ);
}

static int scmi_max_freq(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val)
{
	return scmi_set_scalar_param(ph, cpus_mpidr, mon_type, val,
				     MEMLAT_SET_MAX_FREQ);
}

static int scmi_send_start_stop(const struct scmi_protocol_handle *ph,
				u32 cpus_mpidr, u32 mon_type, u8 msg_id)
{
	struct scmi_xfer *t;
	struct scalar_param_msg *msg;
	int ret;

	ret = ph->xops->xfer_get_init(ph, msg_id, sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;
	msg = t->tx.buf;
	msg->cpumask = cpu_to_le32(cpus_mpidr);
	msg->mon_type = cpu_to_le32(mon_type);
	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_start_mon(const struct scmi_protocol_handle *ph,
			  u32 cpus_mpidr, u32 mon_type)
{
	return scmi_send_start_stop(ph, cpus_mpidr, mon_type,
				    MEMLAT_START_MONITOR);
}

static int scmi_stop_mon(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type)
{
	return scmi_send_start_stop(ph, cpus_mpidr, mon_type,
				    MEMLAT_STOP_MONITOR);
}

static int scmi_get_data(const struct scmi_protocol_handle *ph, u8 *buf)
{
	struct scmi_xfer *t;
	unsigned int copied = 0;
	int ret;

	ret = ph->xops->xfer_get_init(ph, MEMLAT_GET_DATA, sizeof(u32),
				      SCMI_MAX_RX_SIZE, &t);
	if (ret)
		return ret;

	do {
		ret = ph->xops->do_xfer(ph, t);
		if (ret == -ETIMEDOUT)
			ret = ph->xops->do_xfer(ph, t);
		if (ret < 0)
			break;

		if (copied + t->rx.len > SCMI_MAX_RX_SIZE * 32) {
			ret = -EOVERFLOW;
			break;
		}
		memcpy(buf + copied, t->rx.buf, t->rx.len);
		copied += t->rx.len;
		if (t->rx.len < SCMI_MAX_GET_DATA_SIZE)
			break;
		ph->xops->reset_rx_to_maxsz(ph, t);
	} while (1);

	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_set_log_level(const struct scmi_protocol_handle *ph, u32 val)
{
	struct scmi_xfer *t;
	__le32 *msg;
	int ret;

	ret = ph->xops->xfer_get_init(ph, MEMLAT_SET_LOG_LEVEL,
				      sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;
	msg = t->tx.buf;
	*msg = cpu_to_le32(val);
	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static const struct scmi_memlat_vendor_ops memlat_ops = {
	.set_cpu_grp = scmi_set_cpu_grp,
	.freq_map = scmi_freq_map,
	.set_mon = scmi_set_mon,
	.common_pmu_map = scmi_common_pmu_map,
	.mon_pmu_map = scmi_mon_pmu_map,
	.ratio_ceil = scmi_ratio_ceil,
	.stall_floor = scmi_stall_floor,
	.sample_ms = scmi_sample_ms,
	.l2wb_filter = scmi_l2wb_filter,
	.l2wb_pct = scmi_l2wb_pct,
	.min_freq = scmi_min_freq,
	.max_freq = scmi_max_freq,
	.start_monitor = scmi_start_mon,
	.stop_monitor = scmi_stop_mon,
	.set_log_level = scmi_set_log_level,
	.get_data = scmi_get_data,
};

static int scmi_memlat_protocol_init(const struct scmi_protocol_handle *ph)
{
	u32 version;
	int ret = ph->xops->version_get(ph, &version);

	if (ret)
		return ret;
	dev_dbg(ph->dev, "MEMLAT protocol version %u.%u\n",
		PROTOCOL_REV_MAJOR(version), PROTOCOL_REV_MINOR(version));
	return 0;
}

static const struct scmi_protocol scmi_memlat = {
	.vendor_id = SCMI_QCOM_VENDOR,
	.id = SCMI_PROTOCOL_MEMLAT,
	.owner = THIS_MODULE,
	.instance_init = scmi_memlat_protocol_init,
	.ops = &memlat_ops,
};

module_scmi_protocol(scmi_memlat);

MODULE_ALIAS("scmi-protocol-" __stringify(SCMI_PROTOCOL_MEMLAT) "-" SCMI_QCOM_VENDOR);
MODULE_LICENSE("GPL");
