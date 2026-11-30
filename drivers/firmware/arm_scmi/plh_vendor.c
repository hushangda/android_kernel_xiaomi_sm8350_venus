// SPDX-License-Identifier: GPL-2.0-only
/* Qualcomm Venus SCMI PLH vendor protocol (0x81), ACK 6.1 API. */
#include <linux/module.h>
#include <linux/scmi_qcom_protocol.h>

#include "protocols.h"

#define SCMI_VENDOR_MSG_MAX_TX_SIZE 100
#define SCMI_VENDOR_MSG_START 3
#define SCMI_VENDOR_MSG_PLH_START 16

enum scmi_plh_protocol_cmd {
	PERF_LOCK_SET_LOG_LEVEL = SCMI_VENDOR_MSG_START,
	PERF_LOCK_SCROLL_INIT_IPC_FREQ_TBL_MSG_ID = SCMI_VENDOR_MSG_PLH_START,
	PERF_LOCK_SCROLL_START_MSG_ID,
	PERF_LOCK_SCROLL_STOP_MSG_ID,
};

static int scmi_plh_scroll_init_ipc_freq_tbl(
		const struct scmi_protocol_handle *ph,
		u16 *p_init_args, u16 init_len)
{
	struct scmi_xfer *t;
	__le32 *msg;
	u32 msg_size, aligned_len = init_len;
	unsigned int i;
	int ret;

	if (init_len & 1)
		aligned_len++;
	msg_size = aligned_len * sizeof(*p_init_args);
	if (!msg_size || msg_size > SCMI_VENDOR_MSG_MAX_TX_SIZE)
		return -EINVAL;

	ret = ph->xops->xfer_get_init(ph,
			PERF_LOCK_SCROLL_INIT_IPC_FREQ_TBL_MSG_ID,
			msg_size, sizeof(u32), &t);
	if (ret)
		return ret;

	msg = t->tx.buf;
	for (i = 0; i < init_len / 2; i++) {
		u32 val = *p_init_args++;

		val |= (u32)*p_init_args++ << 16;
		*msg++ = cpu_to_le32(val);
	}
	if (init_len & 1)
		*msg = cpu_to_le32(*p_init_args);

	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_send_start_stop(const struct scmi_protocol_handle *ph,
				u16 fps, u8 msg_id)
{
	struct scmi_xfer *t;
	__le32 *msg;
	int ret;

	ret = ph->xops->xfer_get_init(ph, msg_id, sizeof(*msg),
				      sizeof(*msg), &t);
	if (ret)
		return ret;
	msg = t->tx.buf;
	*msg = cpu_to_le32(fps);
	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static int scmi_plh_scroll_start_cmd(const struct scmi_protocol_handle *ph,
				     u16 fps)
{
	return scmi_send_start_stop(ph, fps, PERF_LOCK_SCROLL_START_MSG_ID);
}

static int scmi_plh_scroll_stop_cmd(const struct scmi_protocol_handle *ph)
{
	return scmi_send_start_stop(ph, 0, PERF_LOCK_SCROLL_STOP_MSG_ID);
}

static int scmi_plh_set_log_level(const struct scmi_protocol_handle *ph,
				  u16 val)
{
	struct scmi_xfer *t;
	__le32 *msg;
	int ret;

	ret = ph->xops->xfer_get_init(ph, PERF_LOCK_SET_LOG_LEVEL,
				      sizeof(*msg), sizeof(*msg), &t);
	if (ret)
		return ret;
	msg = t->tx.buf;
	*msg = cpu_to_le32(val);
	ret = ph->xops->do_xfer(ph, t);
	ph->xops->xfer_put(ph, t);
	return ret;
}

static const struct scmi_plh_vendor_ops plh_ops = {
	.init_splh_ipc_freq_tbl = scmi_plh_scroll_init_ipc_freq_tbl,
	.start_splh = scmi_plh_scroll_start_cmd,
	.stop_splh = scmi_plh_scroll_stop_cmd,
	.set_plh_log_level = scmi_plh_set_log_level,
};

static int scmi_plh_protocol_init(const struct scmi_protocol_handle *ph)
{
	u32 version;
	int ret = ph->xops->version_get(ph, &version);

	if (ret)
		return ret;
	dev_dbg(ph->dev, "PLH protocol version %u.%u\n",
		PROTOCOL_REV_MAJOR(version), PROTOCOL_REV_MINOR(version));
	return 0;
}

static const struct scmi_protocol scmi_plh = {
	.vendor_id = SCMI_QCOM_VENDOR,
	.id = SCMI_PROTOCOL_PLH,
	.owner = THIS_MODULE,
	.instance_init = scmi_plh_protocol_init,
	.ops = &plh_ops,
};

module_scmi_protocol(scmi_plh);

MODULE_ALIAS("scmi-protocol-" __stringify(SCMI_PROTOCOL_PLH) "-" SCMI_QCOM_VENDOR);
MODULE_LICENSE("GPL");
