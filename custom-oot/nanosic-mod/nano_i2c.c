/** ***************************************************************************
 * @file nano_i2c.c
 *
 * @brief Nanosic WN8030 I2C transport, IRQ dispatch, and packet parser
 *        Ported from Xiaomi 5.10 (liuqin/M81) to Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/gpio.h>
#include "nano_macro.h"

static const unsigned int const_iaddr_bytes = 1;
#define INT_ADDR_MAX_BYTES 4

char gVers803x[21] = { 0 };
char gVers176x[21] = { 0 };
short gHallStatus = 0;

static bool Nanosic_i2c_specified_packets_detect(char *data, size_t len)
{
	unsigned char source;
	unsigned char object;
	unsigned char command;

	if (!data || len < 5)
		return false;

	STREAM_TO_UINT8(source, data);
	STREAM_TO_UINT8(object, data);
	STREAM_TO_UINT8(command, data);
	len -= 3;

	if (command == 0x1 && source == FIELD_803X && object == FIELD_HOST) {
		size_t copy_len;

		if (len < 3)
			return false;
		copy_len = min_t(size_t, len - 2, sizeof(gVers803x) - 1);
		memset(gVers803x, 0, sizeof(gVers803x));
		memcpy(gVers803x, data + 2, copy_len);
		gVers803x[sizeof(gVers803x) - 1] = '\0';
		return true;
	} else if (command == 0x1 && source == FIELD_176X && object == FIELD_HOST) {
		unsigned char plen;
		unsigned short version;

		if (len < 3)
			return false;
		STREAM_TO_UINT8(plen, data);
		(void)plen;
		STREAM_TO_UINT16(version, data);
		scnprintf(gVers176x, sizeof(gVers176x), "%x", version);
		return true;
	} else if (command == 0xA2 && source == FIELD_176X && object == FIELD_HOST) {
		if (len < 5)
			return false;
		data += 4;
		STREAM_TO_UINT8(gHallStatus, data);
	}

	return false;
}

static int Nanosic_i2c_read_boot(struct i2c_client *client, void *buf, size_t len)
{
	unsigned char addr[INT_ADDR_MAX_BYTES];
	struct i2c_msg msg[2];
	int ret;

	if (IS_ERR_OR_NULL(client) || !client->adapter || !buf || len == 0)
		return -EINVAL;

	addr[0] = client->addr;
	msg[0].len   = const_iaddr_bytes;
	msg[0].addr  = client->addr;
	msg[0].flags = 0;
	msg[0].buf   = addr;

	msg[1].addr  = client->addr;
	msg[1].flags = I2C_M_RD;
	msg[1].len   = len;
	msg[1].buf   = buf;

	ret = i2c_transfer(client->adapter, msg, 2);
	if (ret < 0) {
		dbgprint(ERROR_LEVEL, "i2c_transfer boot read error: %d\n", ret);
		return ret;
	}
	return (int)len;
}

static int Nanosic_i2c_write_boot(struct i2c_client *client, const void *buf, size_t len)
{
	struct i2c_msg msg;
	unsigned char tmp_buf[128] = { 0 };
	int ret;

	if (IS_ERR_OR_NULL(client) || !client->adapter || !buf ||
	    len == 0 || len > sizeof(tmp_buf) - const_iaddr_bytes)
		return -EINVAL;

	tmp_buf[0] = client->addr;
	memcpy(tmp_buf + const_iaddr_bytes, buf, len);

	msg.addr  = client->addr;
	msg.flags = 0;
	msg.len   = len + const_iaddr_bytes;
	msg.buf   = tmp_buf;

	ret = i2c_transfer(client->adapter, &msg, 1);
	if (ret < 0) {
		dbgprint(ERROR_LEVEL, "i2c_transfer boot write error: %d\n", ret);
		return ret;
	}
	return (int)len;
}

int Nanosic_i2c_read(struct nano_i2c_client *i2c_client, void *buf, size_t len)
{
	unsigned char addr[INT_ADDR_MAX_BYTES];
	struct i2c_msg msg[2];
	int ret;

	if (IS_ERR_OR_NULL(i2c_client) || !i2c_client->adapter || !buf || len == 0)
		return -EINVAL;

	addr[0] = i2c_client->i2c_slave_addr;

	msg[0].len   = const_iaddr_bytes;
	msg[0].addr  = i2c_client->i2c_slave_addr;
	msg[0].flags = 0;
	msg[0].buf   = addr;

	msg[1].addr  = i2c_client->i2c_slave_addr;
	msg[1].flags = I2C_M_RD;
	msg[1].len   = len;
	msg[1].buf   = buf;

	mutex_lock(&i2c_client->read_mutex);
	ret = i2c_transfer(i2c_client->adapter, msg, 2);
	mutex_unlock(&i2c_client->read_mutex);

	if (ret != 2) {
		dbgprint(ERROR_LEVEL, "i2c_transfer read error: %d\n", ret);
		return ret < 0 ? ret : -EIO;
	}
	return (int)len;
}

int Nanosic_i2c_write(struct nano_i2c_client *i2c_client, const void *buf, size_t len)
{
	struct i2c_msg msg;
	unsigned char tmp_buf[128] = { 0 };
	int ret;

	if (IS_ERR_OR_NULL(i2c_client) || !i2c_client->adapter || !buf ||
	    len == 0 || len > sizeof(tmp_buf) - const_iaddr_bytes)
		return -EINVAL;

	if (!g_recovery_active && !Nanosic_keyboard_docked())
		return -ENODEV;

	Nanosic_PM_try_wakeup();

	tmp_buf[0] = i2c_client->i2c_slave_addr;
	memcpy(tmp_buf + const_iaddr_bytes, buf, len);

	msg.addr  = i2c_client->i2c_slave_addr;
	msg.flags = 0;
	msg.len   = len + const_iaddr_bytes;
	msg.buf   = tmp_buf;

	mutex_lock(&i2c_client->write_mutex);
	ret = i2c_transfer(i2c_client->adapter, &msg, 1);
	mutex_unlock(&i2c_client->write_mutex);

	if (ret != 1) {
		dbgprint(ERROR_LEVEL, "i2c_transfer write error: %d\n", ret);
		return ret < 0 ? ret : -EIO;
	}
	return (int)len;
}

int Nanosic_i2c_parse(char *data, size_t datalen)
{
	char *p = data;
	int left;
	unsigned char first_byte;
	unsigned char second_byte;
	unsigned char third_byte;
	unsigned char fourth_byte;

	if (!data || datalen < 4 || datalen > I2C_DATA_LENGTH_READ) {
		dbgprint(DEBUG_LEVEL, "invalid data length %zu\n", datalen);
		return -1;
	}

	left = (int)datalen;

	STREAM_TO_UINT8(first_byte, p);
	left--;
	if (first_byte != 0x57) {
		dbgprint(DEBUG_LEVEL, "first_byte error 0x%02x\n", first_byte);
		return -1;
	}

	STREAM_TO_UINT8(second_byte, p);
	(void)second_byte;
	left--;

	STREAM_TO_UINT8(third_byte, p);
	left--;

	if (third_byte == 0)
		return -1;

	if (third_byte != 0x39 && third_byte != 0x4A &&
	    third_byte != 0x5B && third_byte != 0x6C) {
		dbgprint(DEBUG_LEVEL, "third_byte error 0x%02x\n", third_byte);
		return -1;
	}

	rawdata_show("_rawdata_", data, datalen);

	while (left >= 3) {
		fourth_byte = (unsigned char)p[0];

		switch (fourth_byte) {
		case 0x5: /* Keyboard HID report (9 bytes) */
			if (left < 9)
				return 0;
			if (g_panel_status) {
				Nanosic_cache_put();
				Nanosic_input_write(EM_PACKET_KEYBOARD, p, 9);
			} else {
				Nanosic_cache_insert(EM_PACKET_KEYBOARD, p, 9);
			}
			p += 9;
			left -= 9;
			break;

		case 0x6: /* Consumer/media HID report (5 bytes) */
			if (left < 5)
				return 0;
			if (g_panel_status) {
				Nanosic_cache_put();
				Nanosic_input_write(EM_PACKET_CONSUMER, p, 5);
			} else {
				Nanosic_cache_insert(EM_PACKET_CONSUMER, p, 5);
			}
			p += 5;
			left -= 5;
			break;

		case 0x2: /* Mouse HID report (8 bytes) */
			if (left < 8)
				return 0;
			Nanosic_input_write(EM_PACKET_MOUSE, p, 8);
			p += 8;
			left -= 8;
			break;

		case 0x19: /* Touchpad HID report (21 bytes) */
			if (left < 21)
				return 0;
			Nanosic_input_write(EM_PACKET_TOUCH, p, 21);
			p += 21;
			left -= 21;
			break;

		case 0x22: /* Vendor status / version (16 bytes) */
			if (left < 16)
				return 0;
			Nanosic_i2c_specified_packets_detect(p + 2, 14);
			Nanosic_chardev_client_write(p, 16);
			p += 16;
			left -= 16;
			break;

		case 0x23: /* Vendor status / version (32 bytes) */
			if (left < 32)
				return 0;
			Nanosic_i2c_specified_packets_detect(p + 2, 30);
			Nanosic_chardev_client_write(p, 32);
			Nanosic_input_write(EM_PACKET_VENDOR, p, 32);
			p += 32;
			left -= 32;
			break;

		case 0x26:
		case 0x24:
			if (left >= 5)
				Nanosic_i2c_specified_packets_detect(p + 2, left - 2);
			Nanosic_chardev_client_write(p, left);
			return 0;

		default:
			left = 0;
			break;
		}
	}

	return 0;
}

int Nanosic_i2c_read_handler(void *data)
{
	struct nano_i2c_client *i2c_client = (struct nano_i2c_client *)data;
	char buf[I2C_DATA_LENGTH_READ] = { 0 };
	int datalen;

	if (IS_ERR_OR_NULL(i2c_client))
		return -EINVAL;

	if (!Nanosic_keyboard_docked())
		return 0;

	Nanosic_PM_try_wakeup();
	datalen = Nanosic_i2c_read(i2c_client, buf, sizeof(buf));
	if (datalen > 0)
		Nanosic_i2c_parse(buf, datalen);
	else
		atomic_inc(&i2c_client->i2c_error_count);

	atomic_inc(&i2c_client->i2c_read_count);
	return 0;
}

irqreturn_t Nanosic_i2c_irq(int irq, void *dev_id)
{
	struct nano_i2c_client *i2c_client = (struct nano_i2c_client *)dev_id;

	if (IS_ERR_OR_NULL(i2c_client))
		return IRQ_HANDLED;

	Nanosic_workQueue_schedule(i2c_client->worker);
	return IRQ_HANDLED;
}

int Nanosic_i2c_read_version(struct i2c_client *client)
{
	char rsp[I2C_DATA_LENGTH_READ] = { 0 };
	char cmd[I2C_DATA_LENGTH_WRITE] = {
		0x32, 0x00, 0x4F, 0x30, 0x80, 0x18, 0x01, 0x00, 0x18
	};
	u8 retry = 0;
	int ret = -1;

	while (retry++ < 10) {
		ret = Nanosic_i2c_write_boot(client, cmd, sizeof(cmd));
		if (ret < 0) {
			msleep(50);
			continue;
		}
		msleep(2);
		ret = Nanosic_i2c_read_boot(client, rsp, sizeof(rsp));
		if (ret > 0) {
			rawdata_show("recv vers", rsp, sizeof(rsp));
			break;
		}
		msleep(2);
	}

	return ret;
}

struct nano_i2c_client *
Nanosic_i2c_register(int irq_gpio, u32 irq_flags,
		     struct i2c_adapter *adapter, int i2c_slave_addr)
{
	int ret;
	struct nano_i2c_client *i2c_client;

	if (!adapter || i2c_slave_addr < 0) {
		dbgprint(ERROR_LEVEL, "Invalid adapter/address\n");
		return NULL;
	}

	i2c_client = kzalloc(sizeof(*i2c_client), GFP_KERNEL);
	if (!i2c_client)
		return NULL;

	atomic_set(&i2c_client->i2c_read_count, 0);
	atomic_set(&i2c_client->i2c_error_count, 0);
	i2c_client->adapter = adapter;
	i2c_client->i2c_bus_id = adapter->nr;
	i2c_client->i2c_slave_addr = i2c_slave_addr;
	i2c_client->irqno = gpio_is_valid(irq_gpio) ? gpio_to_irq(irq_gpio) : -1;
	i2c_client->irqflags = irq_flags;
	i2c_client->func = Nanosic_i2c_read_handler;

	spin_lock_init(&i2c_client->input_report_lock);
	mutex_init(&i2c_client->read_mutex);
	mutex_init(&i2c_client->write_mutex);

	i2c_client->input_dev = input_allocate_device();
	if (!i2c_client->input_dev) {
		dbgprint(ERROR_LEVEL, "Failed to allocate wakeup input_dev\n");
		goto err_alloc_input;
	}

	__set_bit(EV_SYN, i2c_client->input_dev->evbit);
	__set_bit(EV_KEY, i2c_client->input_dev->evbit);
	i2c_client->input_dev->name = "xiaomi keyboard WakeUp";
	i2c_client->input_dev->id.product = 0x94;
	i2c_client->input_dev->id.vendor = 0x0827;

	input_set_capability(i2c_client->input_dev, EV_KEY, KEY_WAKEUP);
	input_set_capability(i2c_client->input_dev, EV_SW, SW_LID);
	input_set_capability(i2c_client->input_dev, EV_SW, SW_TABLET_MODE);

	ret = input_register_device(i2c_client->input_dev);
	if (ret) {
		dbgprint(ERROR_LEVEL, "Failed to register wakeup input_dev: %d\n", ret);
		input_free_device(i2c_client->input_dev);
		i2c_client->input_dev = NULL;
		goto err_alloc_input;
	}

	i2c_client->worker = Nanosic_workQueue_register(i2c_client);
	if (IS_ERR_OR_NULL(i2c_client->worker)) {
		dbgprint(ERROR_LEVEL, "Could not register workqueue\n");
		goto err_wq;
	}

	dbgprint(ALERT_LEVEL, "irq-gpio:%d irq-no:%d irq_flags:0x%x\n",
		 irq_gpio, i2c_client->irqno, irq_flags);

	if (i2c_client->irqno > 0) {
		ret = request_threaded_irq(i2c_client->irqno, NULL, Nanosic_i2c_irq,
					   irq_flags, "8030_io_irq", i2c_client);
		if (ret < 0) {
			dbgprint(ERROR_LEVEL,
				 "Could not register 8030_io_irq irq=%d ret=%d\n",
				 i2c_client->irqno, ret);
			goto err_irq;
		}
	} else {
		Nanosic_timer_register(i2c_client);
	}

	return i2c_client;

err_irq:
	Nanosic_workQueue_release(i2c_client->worker);
err_wq:
	input_unregister_device(i2c_client->input_dev);
err_alloc_input:
	kfree(i2c_client);
	return NULL;
}

void Nanosic_i2c_release(struct nano_i2c_client *i2c_client)
{
	if (IS_ERR_OR_NULL(i2c_client))
		return;

	if (i2c_client->irqno > 0)
		free_irq(i2c_client->irqno, i2c_client);
	else
		Nanosic_timer_release();

	Nanosic_workQueue_release(i2c_client->worker);

	if (i2c_client->input_dev)
		input_unregister_device(i2c_client->input_dev);

	kfree(i2c_client);
}
