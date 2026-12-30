// SPDX-License-Identifier: GPL-2.0
/*
 * HID driver for reading Corsair H115i RGB PRO XT telemetry.
 *
 * This mirrors the Rust app's info path: send command 0xff in a 64-byte HID
 * output report, wait for a 64-byte response, validate CRC8, then parse the
 * same offsets used by src/info.rs.
 */

#include <linux/completion.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/hid.h>
#include <linux/hwmon.h>
#include <linux/hwmon-sysfs.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>

#include "liquidrust_protocol.h"

#define LIQUIDRUST_VENDOR_ID 0x1b1c
#define LIQUIDRUST_PRODUCT_ID 0x0c21

#define LIQUIDRUST_CACHE_MS 1000
#define LIQUIDRUST_TIMEOUT_MS 1000

struct liquidrust_device {
	struct hid_device *hdev;
	struct device *hwmon_dev;

	/* Serialize HID sysfs and hwmon readers, including the cache. */
	struct mutex io_lock;
	unsigned long last_update;
	bool cache_valid;
	u8 cache[LIQUIDRUST_REPORT_LEN];

	/* USB transfer buffers must not live on the stack. */
	u8 request[LIQUIDRUST_REQUEST_LEN];

	/* Synchronize the interrupt callback, waiting reader and removal. */
	spinlock_t response_lock;
	struct completion response_ready;
	struct liquidrust_reply reply;
};

static void liquidrust_format_milli(char *buf, size_t size, u32 milli)
{
	scnprintf(buf, size, "%u.%03u", milli / 1000, milli % 1000);
}

static int liquidrust_send_status_request(struct liquidrust_device *ldev)
{
	struct hid_device *hdev = ldev->hdev;
	int ret;

	liquidrust_build_status_request(ldev->request);
	/* As in hidraw, fall back to SET_REPORT if there is no interrupt OUT. */
	ret = hid_hw_output_report(hdev, ldev->request, sizeof(ldev->request));
	if (ret != -ENOSYS && ret != -EOPNOTSUPP)
		return ret;

	return hid_hw_raw_request(hdev, 0, ldev->request, sizeof(ldev->request),
				  HID_OUTPUT_REPORT, HID_REQ_SET_REPORT);
}

static int liquidrust_request(struct liquidrust_device *ldev)
{
	struct hid_device *hdev = ldev->hdev;
	int sent, ret;

	/*
	 * The cooler counts responses independently of the command sequence.
	 * Our open accounts for one reference. On Linux 7.4 the first hidraw
	 * open also takes ll_open_lock, so keep it out of the entire exchange
	 * and defer polling if a client already has the device open.
	 */
	guard(mutex)(&hdev->ll_open_lock);
	if (hdev->ll_open_count != 1)
		return -EBUSY;

	scoped_guard(spinlock_irqsave, &ldev->response_lock) {
		if (ldev->reply.status == -ENODEV)
			return -ENODEV;
		reinit_completion(&ldev->response_ready);
		ldev->reply.status = -EINPROGRESS;
	}

	sent = liquidrust_send_status_request(ldev);
	if (sent == LIQUIDRUST_REQUEST_LEN)
		wait_for_completion_timeout(&ldev->response_ready,
					    msecs_to_jiffies(LIQUIDRUST_TIMEOUT_MS));

	/* Resolve a timeout racing with the interrupt under the same lock. */
	scoped_guard(spinlock_irqsave, &ldev->response_lock) {
		ret = liquidrust_finish(&ldev->reply, sent);
		if (!ret)
			memcpy(ldev->cache, ldev->reply.data, sizeof(ldev->cache));
	}

	if (ret == -EBADMSG)
		dev_warn_ratelimited(&hdev->dev, "invalid telemetry CRC\n");
	else if (ret == -ETIMEDOUT)
		dev_warn_ratelimited(&hdev->dev, "telemetry request timed out\n");

	return ret;
}

static int liquidrust_get_report(struct device *dev, u8 *report)
{
	/* Both the HID device and the hwmon child have the same driver data. */
	struct liquidrust_device *ldev = dev_get_drvdata(dev);
	int ret;

	guard(mutex)(&ldev->io_lock);
	scoped_guard(spinlock_irqsave, &ldev->response_lock) {
		if (ldev->reply.status == -ENODEV)
			return -ENODEV;
	}

	/* A single sensors scan reads several files for the same sample. */
	if (!ldev->cache_valid ||
	    time_after_eq(jiffies, ldev->last_update + msecs_to_jiffies(LIQUIDRUST_CACHE_MS))) {
		ret = liquidrust_request(ldev);
		if (ret)
			return ret;
		ldev->last_update = jiffies;
		ldev->cache_valid = true;
	}

	memcpy(report, ldev->cache, sizeof(ldev->cache));
	return 0;
}

static int liquidrust_raw_event(struct hid_device *hdev, struct hid_report *hid_report,
				u8 *data, int size)
{
	struct liquidrust_device *ldev = hid_get_drvdata(hdev);

	if (hid_report->type != HID_INPUT_REPORT || hid_report->id)
		return 0;

	guard(spinlock_irqsave)(&ldev->response_lock);
	if (liquidrust_receive(&ldev->reply, data, size))
		complete(&ldev->response_ready);

	return 0;
}

static ssize_t measurements_show(struct device *dev, struct device_attribute *attr,
				 char *buf)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	char duty[LIQUIDRUST_CHANNELS][16];
	char temp[16];
	int i, ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	liquidrust_format_milli(temp, sizeof(temp), liquidrust_temp_millicelsius(report));
	for (i = 0; i < LIQUIDRUST_CHANNELS; i++)
		liquidrust_format_milli(duty[i], sizeof(duty[i]),
					liquidrust_millipercent(liquidrust_pwm(report, i)));

	return sysfs_emit(buf,
			  "Firmware: %u.%u.%u\n"
			  "Liquid temperature: %s C\n"
			  "Pump speed: %u RPM\n"
			  "Pump duty: %s %%\n"
			  "Pump mode: %s\n"
			  "Fan 1 speed: %u RPM\n"
			  "Fan 1 duty: %s %%\n"
			  "Fan 2 speed: %u RPM\n"
			  "Fan 2 duty: %s %%\n",
			  report[2] >> 4, report[2] & 0x0f, report[3], temp,
			  liquidrust_rpm(report, LIQUIDRUST_PUMP), duty[LIQUIDRUST_PUMP],
			  liquidrust_pump_mode(report[24]),
			  liquidrust_rpm(report, LIQUIDRUST_FAN1), duty[LIQUIDRUST_FAN1],
			  liquidrust_rpm(report, LIQUIDRUST_FAN2), duty[LIQUIDRUST_FAN2]);
}
static DEVICE_ATTR_RO(measurements);

static ssize_t firmware_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u.%u.%u\n", report[2] >> 4,
			  report[2] & 0x0f, report[3]);
}
static DEVICE_ATTR_RO(firmware);

static ssize_t liquid_temperature_millicelsius_show(struct device *dev,
						    struct device_attribute *attr, char *buf)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n", liquidrust_temp_millicelsius(report));
}
static DEVICE_ATTR_RO(liquid_temperature_millicelsius);

static ssize_t duty_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int channel = to_sensor_dev_attr(attr)->index;
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n", liquidrust_millipercent(liquidrust_pwm(report, channel)));
}
static SENSOR_DEVICE_ATTR_RO(fan1_duty_millipercent, duty, LIQUIDRUST_FAN1);
static SENSOR_DEVICE_ATTR_RO(fan2_duty_millipercent, duty, LIQUIDRUST_FAN2);
static SENSOR_DEVICE_ATTR_RO(pump_duty_millipercent, duty, LIQUIDRUST_PUMP);
/* Keep the original percentage attribute for existing scripts. */
static SENSOR_DEVICE_ATTR_RO(pump_speed_millipercent, duty, LIQUIDRUST_PUMP);

static ssize_t rpm_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int channel = to_sensor_dev_attr(attr)->index;
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n", liquidrust_rpm(report, channel));
}
static SENSOR_DEVICE_ATTR_RO(fan1_speed_rpm, rpm, LIQUIDRUST_FAN1);
static SENSOR_DEVICE_ATTR_RO(fan2_speed_rpm, rpm, LIQUIDRUST_FAN2);
static SENSOR_DEVICE_ATTR_RO(pump_speed_rpm, rpm, LIQUIDRUST_PUMP);

static ssize_t pump_mode_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%s\n", liquidrust_pump_mode(report[24]));
}
static DEVICE_ATTR_RO(pump_mode);

static ssize_t pump_mode_raw_show(struct device *dev, struct device_attribute *attr,
				  char *buf)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n", report[24]);
}
static DEVICE_ATTR_RO(pump_mode_raw);

static ssize_t raw_report_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%*ph\n", LIQUIDRUST_REPORT_LEN, report);
}
static DEVICE_ATTR_RO(raw_report);

static int liquidrust_hwmon_read(struct device *dev, enum hwmon_sensor_types type,
				 u32 attr, int channel, long *val)
{
	u8 report[LIQUIDRUST_REPORT_LEN];
	int ret;

	if (channel < 0 || channel >= LIQUIDRUST_CHANNELS)
		return -EOPNOTSUPP;

	ret = liquidrust_get_report(dev, report);
	if (ret)
		return ret;

	if (type == hwmon_temp && attr == hwmon_temp_input && channel == 0)
		*val = liquidrust_temp_millicelsius(report);
	else if (type == hwmon_fan && attr == hwmon_fan_input)
		*val = liquidrust_rpm(report, channel);
	else if (type == hwmon_pwm && attr == hwmon_pwm_input)
		/* The hwmon ABI uses the same 0..255 scale as the device. */
		*val = liquidrust_pwm(report, channel);
	else
		return -EOPNOTSUPP;

	return 0;
}

static int liquidrust_hwmon_read_string(struct device *dev, enum hwmon_sensor_types type,
					u32 attr, int channel, const char **str)
{
	static const char * const labels[] = { "Fan 1", "Fan 2", "Pump" };

	if (type == hwmon_temp && attr == hwmon_temp_label && channel == 0)
		*str = "Liquid temperature";
	else if (type == hwmon_fan && attr == hwmon_fan_label &&
		 channel >= 0 && channel < ARRAY_SIZE(labels))
		*str = labels[channel];
	else
		return -EOPNOTSUPP;

	return 0;
}

static const struct hwmon_ops liquidrust_hwmon_ops = {
	.visible = 0444,
	.read = liquidrust_hwmon_read,
	.read_string = liquidrust_hwmon_read_string,
};

static const struct hwmon_channel_info * const liquidrust_hwmon_info[] = {
	HWMON_CHANNEL_INFO(temp, HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL),
	/* The status packet does not reliably identify the PWM control method. */
	HWMON_CHANNEL_INFO(pwm, HWMON_PWM_INPUT, HWMON_PWM_INPUT, HWMON_PWM_INPUT),
	NULL,
};

static const struct hwmon_chip_info liquidrust_hwmon_chip_info = {
	.ops = &liquidrust_hwmon_ops,
	.info = liquidrust_hwmon_info,
};

/* Reuse the same pump attributes on both devices. */
static struct attribute *liquidrust_hwmon_extra_attrs[] = {
	&dev_attr_pump_mode.attr,
	&dev_attr_pump_mode_raw.attr,
	&sensor_dev_attr_pump_duty_millipercent.dev_attr.attr,
	&sensor_dev_attr_pump_speed_millipercent.dev_attr.attr,
	NULL,
};
ATTRIBUTE_GROUPS(liquidrust_hwmon_extra);

static struct attribute *liquidrust_attrs[] = {
	&dev_attr_measurements.attr,
	&dev_attr_firmware.attr,
	&dev_attr_liquid_temperature_millicelsius.attr,
	&sensor_dev_attr_pump_speed_rpm.dev_attr.attr,
	&sensor_dev_attr_pump_duty_millipercent.dev_attr.attr,
	&sensor_dev_attr_pump_speed_millipercent.dev_attr.attr,
	&dev_attr_pump_mode.attr,
	&dev_attr_pump_mode_raw.attr,
	&sensor_dev_attr_fan1_speed_rpm.dev_attr.attr,
	&sensor_dev_attr_fan1_duty_millipercent.dev_attr.attr,
	&sensor_dev_attr_fan2_speed_rpm.dev_attr.attr,
	&sensor_dev_attr_fan2_duty_millipercent.dev_attr.attr,
	&dev_attr_raw_report.attr,
	NULL,
};

static const struct attribute_group liquidrust_attr_group = {
	.attrs = liquidrust_attrs,
};

/*
 * HID blocks raw_event during remove, so the waiting reader cannot rely
 * on a reply. Cancel it before draining sysfs callbacks, without io_lock.
 */
static void liquidrust_disconnect(struct liquidrust_device *ldev)
{
	guard(spinlock_irqsave)(&ldev->response_lock);
	ldev->reply.status = -ENODEV;
	complete(&ldev->response_ready);
}

static int liquidrust_probe(struct hid_device *hdev, const struct hid_device_id *id)
{
	struct liquidrust_device *ldev;
	int ret;

	ldev = devm_kzalloc_obj(&hdev->dev, *ldev);
	if (!ldev)
		return -ENOMEM;

	ldev->hdev = hdev;
	mutex_init(&ldev->io_lock);
	spin_lock_init(&ldev->response_lock);
	init_completion(&ldev->response_ready);
	ldev->reply.status = -ENODATA;
	hid_set_drvdata(hdev, ldev);

	ret = hid_parse(hdev);
	if (ret)
		return ret;

	ret = hid_hw_start(hdev, HID_CONNECT_DRIVER | HID_CONNECT_HIDRAW);
	if (ret)
		return ret;

	ret = hid_hw_open(hdev);
	if (ret)
		goto err_stop;

	/* Allow input before publishing the first readable attribute. */
	hid_device_io_start(hdev);
	ret = sysfs_create_group(&hdev->dev.kobj, &liquidrust_attr_group);
	if (ret)
		goto err_close;

	ldev->hwmon_dev = hwmon_device_register_with_info(&hdev->dev, "liquidrust", ldev,
							  &liquidrust_hwmon_chip_info,
							  liquidrust_hwmon_extra_groups);
	if (IS_ERR(ldev->hwmon_dev)) {
		ret = PTR_ERR(ldev->hwmon_dev);
		liquidrust_disconnect(ldev);
		sysfs_remove_group(&hdev->dev.kobj, &liquidrust_attr_group);
		goto err_close;
	}

	return 0;

err_close:
	hid_device_io_stop(hdev);
	hid_hw_close(hdev);
err_stop:
	hid_hw_stop(hdev);
	return ret;
}

static void liquidrust_remove(struct hid_device *hdev)
{
	struct liquidrust_device *ldev = hid_get_drvdata(hdev);

	liquidrust_disconnect(ldev);
	/* Both removals drain active reads before the transport is stopped. */
	hwmon_device_unregister(ldev->hwmon_dev);
	sysfs_remove_group(&hdev->dev.kobj, &liquidrust_attr_group);
	hid_hw_close(hdev);
	hid_hw_stop(hdev);
}

static const struct hid_device_id liquidrust_devices[] = {
	{ HID_USB_DEVICE(LIQUIDRUST_VENDOR_ID, LIQUIDRUST_PRODUCT_ID) },
	{ }
};
MODULE_DEVICE_TABLE(hid, liquidrust_devices);

static struct hid_driver liquidrust_driver = {
	.name = "liquidrust_hid",
	.id_table = liquidrust_devices,
	.probe = liquidrust_probe,
	.remove = liquidrust_remove,
	.raw_event = liquidrust_raw_event,
};
module_hid_driver(liquidrust_driver);

MODULE_AUTHOR("Eriks Remess");
MODULE_DESCRIPTION("Corsair H115i RGB PRO XT telemetry HID driver");
MODULE_VERSION("0.3.0");
MODULE_LICENSE("GPL");
