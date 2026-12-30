/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LIQUIDRUST_PROTOCOL_H
#define LIQUIDRUST_PROTOCOL_H

#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>

#define LIQUIDRUST_REPORT_LEN 64
#define LIQUIDRUST_CRC_OFFSET (LIQUIDRUST_REPORT_LEN - 1)
/* Linux USB HID expects a leading zero for an unnumbered output report. */
#define LIQUIDRUST_REQUEST_LEN (1 + LIQUIDRUST_REPORT_LEN)

enum liquidrust_channel {
	LIQUIDRUST_FAN1,
	LIQUIDRUST_FAN2,
	LIQUIDRUST_PUMP,
	LIQUIDRUST_CHANNELS,
};

static inline u8 liquidrust_crc8(const u8 *data, size_t len)
{
	u8 crc = 0;
	size_t i;
	int bit;

	for (i = 0; i < len; i++) {
		crc ^= data[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1;
	}

	return crc;
}

/* The 64 bytes on the wire match src/info.rs. 0x3f is a payload prefix. */
static inline void liquidrust_build_status_request(u8 *request)
{
	u8 *payload = request + 1;

	memset(request, 0, LIQUIDRUST_REQUEST_LEN);
	payload[0] = 0x3f;
	payload[1] = 0xff;
	payload[LIQUIDRUST_CRC_OFFSET] =
		liquidrust_crc8(payload + 1, LIQUIDRUST_CRC_OFFSET - 1);
}

/*
 * Only the waiting reader can publish a sample. An interrupt may deliver
 * the response before the synchronous USB write returns, even on failure.
 * The caller serializes access with response_lock.
 */
struct liquidrust_reply {
	int status;
	u8 data[LIQUIDRUST_REPORT_LEN];
};

static inline bool liquidrust_receive(struct liquidrust_reply *reply, const u8 *data, int size)
{
	/* Status has prefix 0xff and a device counter cycling 0x08..0xf8. */
	if (reply->status != -EINPROGRESS || size != LIQUIDRUST_REPORT_LEN ||
	    data[0] != 0xff || !data[1] || (data[1] & 0x07))
		return false;

	if (data[LIQUIDRUST_CRC_OFFSET] !=
	    liquidrust_crc8(data + 1, LIQUIDRUST_CRC_OFFSET - 1)) {
		reply->status = -EBADMSG;
	} else {
		memcpy(reply->data, data, LIQUIDRUST_REPORT_LEN);
		reply->status = 0;
	}

	return true;
}

static inline int liquidrust_finish(struct liquidrust_reply *reply, int sent)
{
	int status = reply->status;

	/* Leave removal latched. Late packets cannot complete an idle request. */
	if (status == -ENODEV)
		return status;
	reply->status = -ENODATA;
	if (sent != LIQUIDRUST_REQUEST_LEN)
		return sent < 0 ? sent : -EIO;
	if (status == -EINPROGRESS)
		return -ETIMEDOUT;
	return status;
}

static inline u32 liquidrust_temp_millicelsius(const u8 *report)
{
	return report[8] * 1000U + report[7] * 1000U / 255;
}

static inline u32 liquidrust_millipercent(u8 value)
{
	return value * 100000U / 255;
}

/* Each channel has a duty byte followed by a little-endian tachometer. */
static inline u8 liquidrust_pwm(const u8 *report, enum liquidrust_channel channel)
{
	return report[14 + 7 * channel];
}

static inline u16 liquidrust_rpm(const u8 *report, enum liquidrust_channel channel)
{
	const u8 *rpm = report + 15 + 7 * channel;

	return rpm[0] | (rpm[1] << 8);
}

static inline const char *liquidrust_pump_mode(u8 mode)
{
	switch (mode) {
	case 0:
		return "Quiet";
	case 1:
		return "Balanced";
	case 2:
		return "Extreme";
	default:
		return "Unknown";
	}
}

#endif
