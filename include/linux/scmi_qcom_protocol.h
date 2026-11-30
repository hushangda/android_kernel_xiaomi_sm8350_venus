/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_SCMI_QCOM_PROTOCOL_H
#define _LINUX_SCMI_QCOM_PROTOCOL_H

#include <linux/scmi_protocol.h>

#define SCMI_QCOM_VENDOR "Qualcomm"
#define SCMI_PROTOCOL_MEMLAT 0x80
#define SCMI_PROTOCOL_PLH 0x81

void rimps_force_free_pmu_events(unsigned int flag);

#ifdef CONFIG_QTI_SCMI_MEMLAT_PROTOCOL
struct scmi_memlat_vendor_ops {
	int (*set_cpu_grp)(const struct scmi_protocol_handle *ph,
			   u32 cpus_mpidr, u32 mon_type);
	int (*set_mon)(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type);
	int (*common_pmu_map)(const struct scmi_protocol_handle *ph,
			      u32 cpus_mpidr, u32 mon_type,
			      u32 nr_rows, void *buf);
	int (*mon_pmu_map)(const struct scmi_protocol_handle *ph,
			   u32 cpus_mpidr, u32 mon_type,
			   u32 nr_rows, void *buf);
	int (*ratio_ceil)(const struct scmi_protocol_handle *ph,
			  u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*stall_floor)(const struct scmi_protocol_handle *ph,
			   u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*l2wb_pct)(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*l2wb_filter)(const struct scmi_protocol_handle *ph,
			   u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*sample_ms)(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*freq_map)(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type,
			 u32 nr_rows, void *buf);
	int (*min_freq)(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*max_freq)(const struct scmi_protocol_handle *ph,
			 u32 cpus_mpidr, u32 mon_type, u32 val);
	int (*start_monitor)(const struct scmi_protocol_handle *ph,
			    u32 cpus_mpidr, u32 mon_type);
	int (*stop_monitor)(const struct scmi_protocol_handle *ph,
			   u32 cpus_mpidr, u32 mon_type);
	int (*set_log_level)(const struct scmi_protocol_handle *ph, u32 val);
	int (*get_data)(const struct scmi_protocol_handle *ph, u8 *buf);
};

void rimps_memlat_init(struct scmi_protocol_handle *ph,
		       const struct scmi_memlat_vendor_ops *ops);
#endif

#ifdef CONFIG_QTI_SCMI_PLH_PROTOCOL
struct scmi_plh_vendor_ops {
	int (*init_splh_ipc_freq_tbl)(const struct scmi_protocol_handle *ph,
				      u16 *p_init_args, u16 init_len);
	int (*start_splh)(const struct scmi_protocol_handle *ph, u16 fps);
	int (*stop_splh)(const struct scmi_protocol_handle *ph);
	int (*set_plh_log_level)(const struct scmi_protocol_handle *ph,
				 u16 log_level);
};

void rimps_plh_init(struct scmi_protocol_handle *ph,
		    const struct scmi_plh_vendor_ops *ops);
#endif

#endif
