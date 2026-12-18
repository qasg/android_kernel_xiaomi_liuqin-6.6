/** ***************************************************************************
 * @file nano_input.c
 *
 * @brief Virtual HID devices (Keyboard 15D9:00A3, Consumer 15D9:00A4,
 *        Mouse 15D9:00A2, Touch 15D9:00A1) for Nanosic WN8030 on Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/input.h>
#include <linux/hid.h>
#include "nano_macro.h"
#include "nano_input.h"

static struct hid_device *gVirtualConsumerDev;
static struct hid_device *gVirtualKeyboardDev;
static struct hid_device *gVirtualTouchDev;
static struct hid_device *gVirtualMouseDev;

static struct nano_input_create_dev gConsumerDevice = {
	.name    = "Xiaomi Consumer",
	.rd_data = HID_ConsumerReportDescriptor,
	.rd_size = sizeof(HID_ConsumerReportDescriptor),
	.vendor  = 0x15D9,
	.product = 0xA4,
	.bus     = BUS_VIRTUAL,
};

static struct nano_input_create_dev gKeyboardDevice = {
	.name    = "Xiaomi Keyboard",
	.rd_data = HID_KeyboardReportDescriptor,
	.rd_size = sizeof(HID_KeyboardReportDescriptor),
	.vendor  = 0x15D9,
	.product = 0xA3,
	.bus     = BUS_VIRTUAL,
};

static struct nano_input_create_dev gMouseDevice = {
	.name    = "Xiaomi Mouse",
	.rd_data = HID_MouseReportDescriptor,
	.rd_size = sizeof(HID_MouseReportDescriptor),
	.vendor  = 0x15D9,
	.product = 0xA2,
	.bus     = BUS_VIRTUAL,
};

static struct nano_input_create_dev gTouchDevice = {
	.name    = "Xiaomi Touch",
	.rd_data = HID_TouchReportDescriptor,
	.rd_size = sizeof(HID_TouchReportDescriptor),
	.vendor  = 0x15D9,
	.product = 0xA1,
	.bus     = BUS_VIRTUAL,
};

int Nanosic_input_write(EM_PacketType type, void *buf, size_t len)
{
	int ret = 0;
	u32 sz;

	if (!buf || len == 0)
		return -EINVAL;

	sz = (u32)min_t(size_t, len, 100);

	switch (type) {
	case EM_PACKET_KEYBOARD:
		if (IS_ERR_OR_NULL(gVirtualKeyboardDev))
			return -ENODEV;
		ret = hid_input_report(gVirtualKeyboardDev, HID_INPUT_REPORT, buf, sz, 0);
		if (ret)
			dbgprint(ERROR_LEVEL, "report keyboard event err: %d\n", ret);
		break;

	case EM_PACKET_CONSUMER:
		if (IS_ERR_OR_NULL(gVirtualConsumerDev))
			return -ENODEV;
		ret = hid_input_report(gVirtualConsumerDev, HID_INPUT_REPORT, buf, sz, 0);
		if (ret)
			dbgprint(ERROR_LEVEL, "report consumer event err: %d\n", ret);
		break;

	case EM_PACKET_MOUSE:
		if (IS_ERR_OR_NULL(gVirtualMouseDev))
			return -ENODEV;
		ret = hid_input_report(gVirtualMouseDev, HID_INPUT_REPORT, buf, sz, 0);
		break;

	case EM_PACKET_TOUCH:
		if (IS_ERR_OR_NULL(gVirtualTouchDev))
			return -ENODEV;
		ret = hid_input_report(gVirtualTouchDev, HID_INPUT_REPORT, buf, sz, 0);
		break;

	default:
		break;
	}

	return ret;
}

static int Nanosic_input_hid_start(struct hid_device *hid)
{
	return 0;
}

static void Nanosic_input_hid_stop(struct hid_device *hid)
{
	hid->claimed = 0;
}

static int Nanosic_input_hid_open(struct hid_device *hid)
{
	return 0;
}

static void Nanosic_input_hid_close(struct hid_device *hid)
{
}

static int Nanosic_input_hid_parse(struct hid_device *hid)
{
	struct nano_input_create_dev *ev = hid->driver_data;

	return hid_parse_report(hid, ev->rd_data, ev->rd_size);
}

static int Nanosic_input_raw_request(struct hid_device *hdev, unsigned char reportnum,
				     __u8 *buf, size_t len, unsigned char rtype,
				     int reqtype)
{
	return (int)len;
}

static int Nanosic_input_set_report(struct hid_device *hid, __u8 *buf, size_t size)
{
	if (IS_ERR_OR_NULL(hid) || IS_ERR_OR_NULL(buf) || size == 0)
		return -EINVAL;

	rawdata_show("would not write i2c cmd", (const char *)buf, size);
	return -EINVAL;
}

static const struct hid_ll_driver Nanosic_hid_ll_driver = {
	.start         = Nanosic_input_hid_start,
	.stop          = Nanosic_input_hid_stop,
	.open          = Nanosic_input_hid_open,
	.close         = Nanosic_input_hid_close,
	.parse         = Nanosic_input_hid_parse,
	.raw_request   = Nanosic_input_raw_request,
	.output_report = Nanosic_input_set_report,
};

static struct hid_device *Nanosic_input_create(struct nano_input_create_dev *ev)
{
	struct hid_device *hid;
	int ret;

	hid = hid_allocate_device();
	if (IS_ERR_OR_NULL(hid))
		return NULL;

	strscpy(hid->name, (const char *)ev->name, sizeof(hid->name));
	strscpy(hid->phys, (const char *)ev->phys, sizeof(hid->phys));
	strscpy(hid->uniq, (const char *)ev->uniq, sizeof(hid->uniq));

	hid->ll_driver   = &Nanosic_hid_ll_driver;
	hid->bus         = ev->bus;
	hid->vendor      = ev->vendor;
	hid->product     = ev->product;
	hid->version     = ev->version;
	hid->country     = ev->country;
	hid->driver_data = ev;
	hid->dev.parent  = NULL;

	ret = hid_add_device(hid);
	if (ret) {
		hid_err(hid, "Cannot register HID device (%s): %d\n", hid->name, ret);
		hid_destroy_device(hid);
		return NULL;
	}

	return hid;
}

int Nanosic_input_register(void)
{
	gVirtualKeyboardDev = Nanosic_input_create(&gKeyboardDevice);
	if (IS_ERR_OR_NULL(gVirtualKeyboardDev))
		goto err_kb;

	gVirtualMouseDev = Nanosic_input_create(&gMouseDevice);
	if (IS_ERR_OR_NULL(gVirtualMouseDev))
		goto err_mouse;

	gVirtualTouchDev = Nanosic_input_create(&gTouchDevice);
	if (IS_ERR_OR_NULL(gVirtualTouchDev))
		goto err_touch;

	gVirtualConsumerDev = Nanosic_input_create(&gConsumerDevice);
	if (IS_ERR_OR_NULL(gVirtualConsumerDev))
		goto err_consumer;

	dbgprint(ALERT_LEVEL, "virtual HID devices created (15d9:00a1..00a4)\n");
	return 0;

err_consumer:
	hid_destroy_device(gVirtualTouchDev);
	gVirtualTouchDev = NULL;
err_touch:
	hid_destroy_device(gVirtualMouseDev);
	gVirtualMouseDev = NULL;
err_mouse:
	hid_destroy_device(gVirtualKeyboardDev);
	gVirtualKeyboardDev = NULL;
err_kb:
	dbgprint(ERROR_LEVEL, "virtual HID device create failed\n");
	return -ENOMEM;
}

int Nanosic_input_release(void)
{
	if (!IS_ERR_OR_NULL(gVirtualConsumerDev)) {
		hid_destroy_device(gVirtualConsumerDev);
		gVirtualConsumerDev = NULL;
	}
	if (!IS_ERR_OR_NULL(gVirtualTouchDev)) {
		hid_destroy_device(gVirtualTouchDev);
		gVirtualTouchDev = NULL;
	}
	if (!IS_ERR_OR_NULL(gVirtualMouseDev)) {
		hid_destroy_device(gVirtualMouseDev);
		gVirtualMouseDev = NULL;
	}
	if (!IS_ERR_OR_NULL(gVirtualKeyboardDev)) {
		hid_destroy_device(gVirtualKeyboardDev);
		gVirtualKeyboardDev = NULL;
	}
	return 0;
}
