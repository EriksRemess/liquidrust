// SPDX-License-Identifier: GPL-2.0
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#include "../liquidrust_protocol.h"

#include "sample.h"

static void test_measurements(void)
{
	u8 report[64] = { [14] = 0, [15] = 0x34, [16] = 0x12,
			  [21] = 255, [22] = 0x45, [23] = 0x23 };

	assert(liquidrust_temp_millicelsius(sample) == 29188);
	assert(liquidrust_pwm(sample, LIQUIDRUST_PUMP) == 191);
	assert(liquidrust_rpm(sample, LIQUIDRUST_PUMP) == 2299);
	assert(liquidrust_rpm(sample, LIQUIDRUST_FAN1) == 0);
	assert(liquidrust_rpm(report, LIQUIDRUST_FAN1) == 0x1234);
	assert(liquidrust_rpm(report, LIQUIDRUST_FAN2) == 0x2345);
	assert(liquidrust_pwm(report, LIQUIDRUST_FAN1) == 0);
	assert(liquidrust_pwm(report, LIQUIDRUST_FAN2) == 255);
	assert(liquidrust_millipercent(0) == 0);
	assert(liquidrust_millipercent(191) == 74901);
	assert(liquidrust_millipercent(255) == 100000);
	assert(!strcmp(liquidrust_pump_mode(sample[24]), "Balanced"));
	assert(!strcmp(liquidrust_pump_mode(0xff), "Unknown"));
}

static void test_exchange(void)
{
	const u8 expected[65] = { [1] = 0x3f, [2] = 0xff, [64] = 0x87 };
	u8 request[65], data[65] = { 0 };
	struct liquidrust_reply reply = { .status = -EINPROGRESS };

	memset(request, 0xaa, sizeof(request));
	liquidrust_build_status_request(request);
	assert(!memcmp(request, expected, sizeof(expected)));

	assert(!liquidrust_receive(&reply, data, 64));
	data[0] = 0xff;
	assert(!liquidrust_receive(&reply, data, 64));
	memcpy(data, sample, 64);
	assert(!liquidrust_receive(&reply, data, 63));
	assert(!liquidrust_receive(&reply, data, 65));
	data[0] = 0;
	assert(!liquidrust_receive(&reply, data, 64));
	assert(liquidrust_finish(&reply, 65) == -ETIMEDOUT);
	assert(!liquidrust_receive(&reply, sample, 64));

	reply.status = -EINPROGRESS;
	data[0] = 0xff;
	data[7] ^= 1;
	assert(liquidrust_receive(&reply, data, 64));
	assert(liquidrust_finish(&reply, 65) == -EBADMSG);

	/* An early reply does not turn a failed or short write into success. */
	reply.status = -EINPROGRESS;
	assert(liquidrust_receive(&reply, sample, 64));
	assert(liquidrust_finish(&reply, -EPIPE) == -EPIPE);
	reply.status = -EINPROGRESS;
	assert(liquidrust_receive(&reply, sample, 64));
	assert(liquidrust_finish(&reply, 64) == -EIO);

	reply.status = -EINPROGRESS;
	assert(liquidrust_receive(&reply, sample, 64));
	assert(!liquidrust_receive(&reply, data, 64));
	assert(!liquidrust_finish(&reply, 65));
	assert(!memcmp(reply.data, sample, 64));

	reply.status = -ENODEV;
	assert(!liquidrust_receive(&reply, sample, 64));
	assert(liquidrust_finish(&reply, 65) == -ENODEV);
	assert(reply.status == -ENODEV);
}

int main(void)
{
	test_measurements();
	test_exchange();
	puts("liquidrust protocol tests passed");
	return 0;
}
