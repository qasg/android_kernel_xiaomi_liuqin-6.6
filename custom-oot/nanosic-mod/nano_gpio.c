/** ***************************************************************************
 * @file nano_gpio.c
 *
 * @brief GPIO control, wakeup IRQ, and Hall sensor notification for Nanosic WN8030
 *        Ported from Xiaomi 5.10 (liuqin/M81) to Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include "nano_macro.h"

static bool registered;
static int gpio_reset_pin = -1;
static int gpio_status_pin = -1;
static int gpio_vdd_pin = -1;
static int gpio_irq_pin = -1;
static int gpio_sleep_pin = -1;
static int sleep_pin_state = -1;

int gpio_hall_n_pin = -1;
int gpio_hall_s_pin = -1;
int g_wakeup_irqno = -1;
bool g_panel_status;
bool g_recovery_active;

/* s194: WN8030 is an on-board MCU powered by PM8350C L12C (1.8V) and L13C (3.3V).
 * In typing posture both Hall inputs (GPIO 10/23) read high (only cover-close
 * pulls GPIO 10 low), so Hall dual-high must not block MCU I2C communication.
 * Hall notifications, cover sleep, and wakeup IRQ remain intact. */
bool Nanosic_keyboard_docked(void)
{
	return true;
}

#define SUPPORT_GPIO_SLEEP_FUNCTION

irqreturn_t Nanosic_wakeup_irq(int irq, void *dev_id)
{
	unsigned long flags;
	struct nano_i2c_client *i2c_client = gI2c_client;

	if (!g_panel_status && i2c_client && i2c_client->dev && i2c_client->input_dev) {
		pm_wakeup_event(i2c_client->dev, 1000);

		spin_lock_irqsave(&i2c_client->input_report_lock, flags);
		input_report_key(i2c_client->input_dev, KEY_WAKEUP, 1);
		input_sync(i2c_client->input_dev);
		input_report_key(i2c_client->input_dev, KEY_WAKEUP, 0);
		input_sync(i2c_client->input_dev);
		spin_unlock_irqrestore(&i2c_client->input_report_lock, flags);

		dbgprint(ALERT_LEVEL, "Nanosic_wakeup_irq wakeup panel\n");
	}

	return IRQ_HANDLED;
}

int Nanosic_GPIO_register(int vdd_pin, int reset_pin, int status_pin,
			  int irq_pin, int sleep_pin)
{
	int err;

	if (!gpio_is_valid(vdd_pin) || !gpio_is_valid(reset_pin) ||
	    !gpio_is_valid(status_pin) || !gpio_is_valid(irq_pin) ||
	    !gpio_is_valid(sleep_pin)) {
		dbgprint(ERROR_LEVEL, "invalid pin value\n");
		return -EINVAL;
	}

	if (registered) {
		dbgprint(ERROR_LEVEL, "GPIO already registered\n");
		return -EBUSY;
	}

	gpio_reset_pin = reset_pin;
	gpio_status_pin = status_pin;
	gpio_vdd_pin = vdd_pin;
	gpio_irq_pin = irq_pin;
	gpio_sleep_pin = sleep_pin;
	sleep_pin_state = -1;

	dbgprint(ALERT_LEVEL,
		 "Nanosic_GPIO_register: reset=%d status=%d vdd=%d irq=%d sleep=%d\n",
		 gpio_reset_pin, gpio_status_pin, gpio_vdd_pin,
		 gpio_irq_pin, gpio_sleep_pin);

	err = gpio_request(gpio_reset_pin, "nanosic_reset");
	if (err) {
		dbgprint(ERROR_LEVEL, "request reset gpio %d fail: %d\n", gpio_reset_pin, err);
		return err;
	}

	err = gpio_request(gpio_status_pin, "nanosic_status");
	if (err) {
		dbgprint(ERROR_LEVEL, "request status gpio %d fail: %d\n", gpio_status_pin, err);
		goto err_status;
	}

	err = gpio_request(gpio_vdd_pin, "nanosic_vdd");
	if (err) {
		dbgprint(ERROR_LEVEL, "request vdd gpio %d fail: %d\n", gpio_vdd_pin, err);
		goto err_vdd;
	}

	err = gpio_request(gpio_sleep_pin, "nanosic_sleep");
	if (err) {
		dbgprint(ERROR_LEVEL, "request sleep gpio %d fail: %d\n", gpio_sleep_pin, err);
		goto err_sleep;
	}

	err = gpio_request(gpio_irq_pin, "nanosic_irq");
	if (err) {
		dbgprint(ERROR_LEVEL, "request irq gpio %d fail: %d\n", gpio_irq_pin, err);
		goto err_irq;
	}

	/* Power-up sequence matching 5.10 stock WN8030 timing */
	gpio_direction_output(gpio_reset_pin, 0);
	gpio_direction_output(gpio_sleep_pin, 0);
	gpio_direction_input(gpio_status_pin);
	gpio_direction_input(gpio_irq_pin);

	gpio_direction_output(gpio_vdd_pin, 1);
	msleep(2);

	gpio_set_value(gpio_reset_pin, 1);
	gpio_set_value(gpio_sleep_pin, 1);
	sleep_pin_state = 1;

	g_wakeup_irqno = gpio_to_irq(gpio_status_pin);
	if (g_wakeup_irqno > 0) {
		err = request_threaded_irq(g_wakeup_irqno, NULL, Nanosic_wakeup_irq,
					   IRQF_TRIGGER_RISING | IRQF_ONESHOT,
					   "8030_io_wakeup", &gpio_status_pin);
		if (err < 0) {
			dbgprint(ERROR_LEVEL,
				 "Could not register 8030_io_wakeup irq=%d ret=%d\n",
				 g_wakeup_irqno, err);
			g_wakeup_irqno = -1;
			goto err_wakeup_irq;
		}
	}

	registered = true;
	dbgprint(ALERT_LEVEL, "register gpio succeed (wakeup_irq=%d)\n", g_wakeup_irqno);
	return 0;

err_wakeup_irq:
	gpio_free(gpio_irq_pin);
err_irq:
	gpio_free(gpio_sleep_pin);
err_sleep:
	gpio_free(gpio_vdd_pin);
err_vdd:
	gpio_free(gpio_status_pin);
err_status:
	gpio_free(gpio_reset_pin);
	return err < 0 ? err : -EFAULT;
}

int Nanosic_GPIO_recovery(struct nano_i2c_client *client, const char *data, int datalen)
{
	int err = -1;
	char readbuf[I2C_DATA_LENGTH_READ] = { 0 };
	int read_retry = 30;
	int write_retry = 30;

	if (IS_ERR_OR_NULL(data) || IS_ERR_OR_NULL(client) || datalen <= 0) {
		dbgprint(ERROR_LEVEL, "fail recovery: invalid argument\n");
		return -EINVAL;
	}

	if (!registered) {
		dbgprint(ERROR_LEVEL, "recovery: GPIO not registered\n");
		return -ENODEV;
	}
	g_recovery_active = true;

	if (client->irqno <= 0)
		Nanosic_timer_release();
	else
		free_irq(client->irqno, client);

	if (g_wakeup_irqno > 0)
		free_irq(g_wakeup_irqno, &gpio_status_pin);

	gpio_set_value(gpio_reset_pin, 0);
	msleep(2);

	gpio_direction_output(gpio_status_pin, 0);
	gpio_direction_output(gpio_sleep_pin, 0);
	gpio_direction_output(gpio_irq_pin, 0);
	msleep(2);

	gpio_set_value(gpio_status_pin, 1);
	gpio_set_value(gpio_sleep_pin, 1);
	sleep_pin_state = 1;
	msleep(2);

	gpio_set_value(gpio_reset_pin, 1);
	dbgprint(INFO_LEVEL, "control 8030 reset for recovery\n");

	msleep(350);

	while (read_retry > 0) {
		err = Nanosic_i2c_read(client, readbuf, sizeof(readbuf));
		if (err > 0) {
			rawdata_show("boot recv", readbuf, sizeof(readbuf));
			break;
		}
		msleep(30);
		read_retry--;
	}

	if (err > 0) {
		msleep(2);
		while (write_retry > 0) {
			err = Nanosic_i2c_write(client, data, datalen);
			if (err > 0) {
				dbgprint(INFO_LEVEL, "send recovery command succeed\n");
				break;
			}
			msleep(30);
			write_retry--;
		}
	}

	gpio_direction_input(gpio_status_pin);
	gpio_direction_input(gpio_irq_pin);
	gpio_set_value(gpio_sleep_pin, 1);
	sleep_pin_state = 1;

	if (client->irqno <= 0) {
		Nanosic_timer_register(client);
	} else {
		err = request_threaded_irq(client->irqno, NULL, Nanosic_i2c_irq,
					   client->irqflags, "8030_io_irq", client);
		if (err < 0)
			dbgprint(ERROR_LEVEL, "re-register 8030_io_irq failed: %d\n", err);
	}

	if (gpio_is_valid(gpio_status_pin)) {
		g_wakeup_irqno = gpio_to_irq(gpio_status_pin);
		if (g_wakeup_irqno > 0) {
			err = request_threaded_irq(g_wakeup_irqno, NULL, Nanosic_wakeup_irq,
						   IRQF_TRIGGER_RISING | IRQF_ONESHOT,
						   "8030_io_wakeup", &gpio_status_pin);
			if (err < 0) {
				dbgprint(ERROR_LEVEL, "re-register 8030_io_wakeup failed: %d\n", err);
				g_wakeup_irqno = -1;
			}
		}
	}

	g_recovery_active = false;
	return err < 0 ? err : 0;
}

void Nanosic_GPIO_sleep(bool sleep)
{
	int target = sleep ? 1 : 0;

	if (!registered || !gpio_is_valid(gpio_sleep_pin))
		return;

	if (sleep_pin_state == target)
		return;

	gpio_set_value(gpio_sleep_pin, target);
	sleep_pin_state = target;
	dbgprint(INFO_LEVEL, "set gpio sleep pin %d\n", target);
}

int Nanosic_GPIO_irqget(void)
{
	return gpio_irq_pin;
}

void Nanosic_GPIO_reset(void)
{
	if (!registered || !gpio_is_valid(gpio_reset_pin))
		return;

	gpio_set_value(gpio_reset_pin, 0);
	msleep(100);
	gpio_set_value(gpio_reset_pin, 1);
	msleep(500);
	dbgprint(ALERT_LEVEL, "reset wn8030\n");
}

void Nanosic_GPIO_set(int gpio_pin, bool gpio_level)
{
	if (!registered) {
		dbgprint(ERROR_LEVEL, "need register first\n");
		return;
	}

	if (!gpio_is_valid(gpio_pin)) {
		dbgprint(ERROR_LEVEL, "invalid gpio pin %d\n", gpio_pin);
		return;
	}

	gpio_set_value(gpio_pin, gpio_level ? 1 : 0);
	dbgprint(DEBUG_LEVEL, "set gpio pin %d level %d\n", gpio_pin, gpio_level);
}

int Nanosic_Hall_notify(int hall_n_pin, int hall_s_pin)
{
	int err;
	int hall_n_value;
	int hall_s_value;
	unsigned long flags;
	unsigned char hall_data[66] = { 0x24, 0x20, 0x80, 0x80, 0xE1, 0x01, 0x00 };

	if (!gpio_is_valid(hall_n_pin) || !gpio_is_valid(hall_s_pin)) {
		dbgprint(ERROR_LEVEL, "invalid hall pin value\n");
		return -EINVAL;
	}

	if (IS_ERR_OR_NULL(gI2c_client))
		return -ENODEV;

	hall_n_value = gpio_get_value(hall_n_pin);
	hall_s_value = gpio_get_value(hall_s_pin);
	dbgprint(INFO_LEVEL, "hall_n:%d hall_s:%d\n", hall_n_value, hall_s_value);

	if (hall_n_value == 0 && hall_s_value == 1)
		hall_data[6] = 0x01;
	else if (hall_n_value == 1 && hall_s_value == 0)
		hall_data[6] = 0x10;
	else if (hall_n_value == 1 && hall_s_value == 1)
		hall_data[6] = 0x11;
	else
		hall_data[6] = 0x00;

	spin_lock_irqsave(&gI2c_client->input_report_lock, flags);
	err = Nanosic_chardev_client_write((const char *)hall_data, sizeof(hall_data));
	spin_unlock_irqrestore(&gI2c_client->input_report_lock, flags);

	dbgprint(INFO_LEVEL, "Hall notify err:%d state=0x%02x\n", err, hall_data[6]);
	return err;
}

int Nanosic_RequestGensor_notify(void)
{
	int err;
	unsigned char req_data[66] = {
		0x32, 0x00, 0x4E, 0x31, FIELD_HOST, FIELD_176X, 0x52, 0x00, 0x89
	};

	if (IS_ERR_OR_NULL(gI2c_client))
		return -ENODEV;

	err = Nanosic_i2c_write(gI2c_client, req_data, sizeof(req_data));
	dbgprint(INFO_LEVEL, "Nanosic_RequestGensor_notify err:%d\n", err);
	return err;
}

void Nanosic_GPIO_release(void)
{
	if (!registered)
		return;

	if (g_wakeup_irqno > 0) {
		free_irq(g_wakeup_irqno, &gpio_status_pin);
		g_wakeup_irqno = -1;
	}
	if (gpio_is_valid(gpio_irq_pin))
		gpio_free(gpio_irq_pin);
	if (gpio_is_valid(gpio_sleep_pin))
		gpio_free(gpio_sleep_pin);
	if (gpio_is_valid(gpio_status_pin))
		gpio_free(gpio_status_pin);
	if (gpio_is_valid(gpio_reset_pin))
		gpio_free(gpio_reset_pin);
	if (gpio_is_valid(gpio_vdd_pin))
		gpio_free(gpio_vdd_pin);

	sleep_pin_state = -1;
	registered = false;
}
