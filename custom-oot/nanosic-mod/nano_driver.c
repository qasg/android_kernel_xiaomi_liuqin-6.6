/** ***************************************************************************
 * @file nano_driver.c
 *
 * @brief Initialization and lifecycle management for Nanosic WN8030 keyboard
 *        I2C driver, ported from Xiaomi 5.10 (liuqin/M81) to Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/pm.h>
#include <linux/pm_runtime.h>
#include <linux/of.h>
#include <linux/i2c.h>
#include <linux/of_gpio.h>
#include <linux/interrupt.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <drm/drm_panel.h>
#include "nano_macro.h"

struct xiaomi_keyboard_data {
	struct device_node *of_node;
	struct drm_panel *active_panel;
	void *panel_cookie;
	int panel_register_retries;
	atomic_t panel_on;
	bool stopping;
	bool dev_pm_suspend;
	int irq;
	struct workqueue_struct *event_wq;
	struct delayed_work panel_register_work;
	struct work_struct resume_work;
	struct work_struct suspend_work;
};

static bool initial;
struct nano_i2c_client *gI2c_client;
static struct xiaomi_keyboard_data *mdata;

static int Nanosic_state_write(Screen_StatusType state)
{
	int i = 0, ret = 0;
	struct nano_i2c_client *i2c_client = gI2c_client;
	char cmd[I2C_DATA_LENGTH_WRITE] = {
		0x32, 0x00, 0x4E, 0x31, FIELD_HOST, FIELD_176X, 0x25, 0x01
	};

	if (IS_ERR_OR_NULL(i2c_client))
		return -ENODEV;

	cmd[SCREEN_STATUS_OFFSET] = (char)state;
	for (i = 2; i < SCREEN_DATA_LENGTH; i++)
		cmd[SCREEN_DATA_LENGTH] += cmd[i];

	rawdata_show("write screen state cmd", cmd, sizeof(cmd));
	ret = Nanosic_i2c_write(i2c_client, cmd, sizeof(cmd));
	return ret;
}

static void keyboard_resume_work(struct work_struct *work)
{
	int ret;

	if (!mdata || mdata->stopping || IS_ERR_OR_NULL(gI2c_client))
		return;

	dbgprint(ALERT_LEVEL, "keyboard_resume_work: enter\n");
	ret = Nanosic_cache_put();
	if (ret < 0)
		dbgprint(ERROR_LEVEL, "keyboard_resume_work: Nanosic_cache_put err:%d\n", ret);

	Nanosic_GPIO_sleep(true);
	g_panel_status = true;

	ret = Nanosic_state_write(SCREEN_ON);
	dbgprint(INFO_LEVEL, "keyboard_resume_work: write screen on:%d\n", ret);

	Nanosic_workQueue_schedule(gI2c_client->worker);

	ret = Nanosic_RequestGensor_notify();
	if (ret < 0)
		dbgprint(ERROR_LEVEL, "keyboard_resume_work: Nanosic_RequestGensor_notify err:%d\n", ret);

	ret = Nanosic_Hall_notify(gpio_hall_n_pin, gpio_hall_s_pin);
	if (ret < 0)
		dbgprint(ERROR_LEVEL, "keyboard_resume_work: Nanosic_Hall_notify err:%d\n", ret);
}

static void keyboard_suspend_work(struct work_struct *work)
{
	int ret;

	if (!mdata || mdata->stopping)
		return;

	dbgprint(ALERT_LEVEL, "keyboard_suspend_work: enter\n");
	ret = Nanosic_state_write(SCREEN_OFF);
	dbgprint(INFO_LEVEL, "keyboard_suspend_work: write screen off:%d\n", ret);

	Nanosic_GPIO_sleep(false);
	g_panel_status = false;
}

static struct drm_panel *nanosic_find_drm_panel(struct device_node *np)
{
	struct drm_panel *panel;
	struct device_node *node;
	int i, count;

	if (!np)
		return NULL;

	count = of_count_phandle_with_args(np, "panel", NULL);
	for (i = 0; i < count; i++) {
		node = of_parse_phandle(np, "panel", i);
		if (!node)
			continue;
		panel = of_drm_find_panel(node);
		of_node_put(node);
		if (!IS_ERR_OR_NULL(panel))
			return panel;
	}
	return NULL;
}

static void nanosic_panel_event_callback(enum panel_event_notifier_tag tag,
					 struct panel_event_notification *notification,
					 void *pvt_data)
{
	struct xiaomi_keyboard_data *kb = pvt_data;

	if (!notification || !kb || !kb->event_wq || kb->stopping)
		return;

	switch (notification->notif_type) {
	case DRM_PANEL_EVENT_UNBLANK:
		if (notification->notif_data.early_trigger)
			break;
		if (atomic_xchg(&kb->panel_on, 1) == 0) {
			dbgprint(ALERT_LEVEL, "panel unblank -> queue keyboard resume\n");
			queue_work(kb->event_wq, &kb->resume_work);
		}
		break;
	case DRM_PANEL_EVENT_BLANK:
	case DRM_PANEL_EVENT_BLANK_LP:
		if (atomic_xchg(&kb->panel_on, 0) == 1) {
			dbgprint(ALERT_LEVEL, "panel blank -> queue keyboard suspend\n");
			queue_work(kb->event_wq, &kb->suspend_work);
		}
		break;
	default:
		break;
	}
}

static void nanosic_panel_register_work_fn(struct work_struct *work)
{
	void *cookie;

	if (!mdata || mdata->stopping || mdata->panel_cookie)
		return;

	if (!mdata->active_panel)
		mdata->active_panel = nanosic_find_drm_panel(mdata->of_node);

	if (!mdata->active_panel) {
		if (++mdata->panel_register_retries < 40) {
			queue_delayed_work(mdata->event_wq,
					   &mdata->panel_register_work,
					   msecs_to_jiffies(500));
		} else {
			dbgprint(ERROR_LEVEL, "no drm panel found for nanosic keyboard\n");
		}
		return;
	}

	/*
	 * Use PANEL_EVENT_NOTIFIER_CLIENT_SECONDARY_TOUCH (unused on single-panel
	 * liuqin) with PANEL_EVENT_NOTIFICATION_PRIMARY so we never collide with
	 * nt36532 (PANEL_EVENT_NOTIFIER_CLIENT_XIAOMI_TOUCH_PRIMARY) or charger.
	 */
	cookie = panel_event_notifier_register(
			PANEL_EVENT_NOTIFICATION_PRIMARY,
			PANEL_EVENT_NOTIFIER_CLIENT_SECONDARY_TOUCH,
			mdata->active_panel,
			nanosic_panel_event_callback,
			mdata);
	if (IS_ERR(cookie)) {
		dbgprint(ERROR_LEVEL, "panel_event_notifier_register failed: %ld\n",
			 PTR_ERR(cookie));
		return;
	}

	mdata->panel_cookie = cookie;
	dbgprint(ALERT_LEVEL, "panel event notifier registered (panel=%p)\n",
		 mdata->active_panel);
}

static int xiaomi_keyboard_init(struct nano_i2c_client *i2c_client,
				struct device_node *of_node)
{
	dbgprint(ALERT_LEVEL, "xiaomi_keyboard_init: enter\n");

	mdata = kzalloc(sizeof(*mdata), GFP_KERNEL);
	if (!mdata)
		return -ENOMEM;

	mdata->of_node = of_node_get(of_node);
	mdata->dev_pm_suspend = false;
	mdata->stopping = false;
	mdata->irq = i2c_client->irqno;
	atomic_set(&mdata->panel_on, 1);

	mdata->event_wq = alloc_workqueue("kb-event-queue",
					  WQ_UNBOUND | WQ_HIGHPRI | WQ_CPU_INTENSIVE, 1);
	if (!mdata->event_wq) {
		dbgprint(ERROR_LEVEL, "xiaomi_keyboard_init: failed to alloc event_wq\n");
		of_node_put(mdata->of_node);
		kfree(mdata);
		mdata = NULL;
		return -ENOMEM;
	}

	INIT_WORK(&mdata->resume_work, keyboard_resume_work);
	INIT_WORK(&mdata->suspend_work, keyboard_suspend_work);
	INIT_DELAYED_WORK(&mdata->panel_register_work, nanosic_panel_register_work_fn);

	queue_delayed_work(mdata->event_wq, &mdata->panel_register_work,
			   msecs_to_jiffies(200));

	dbgprint(ALERT_LEVEL, "xiaomi_keyboard_init: success (irq=%d)\n", mdata->irq);
	return 0;
}

static void xiaomi_keyboard_remove(void)
{
	if (!mdata)
		return;

	dbgprint(ALERT_LEVEL, "xiaomi_keyboard_remove: enter\n");
	mdata->stopping = true;
	cancel_delayed_work_sync(&mdata->panel_register_work);
	if (mdata->panel_cookie) {
		panel_event_notifier_unregister_sync(mdata->panel_cookie);
		mdata->panel_cookie = NULL;
	}
	if (mdata->event_wq) {
		cancel_work_sync(&mdata->resume_work);
		cancel_work_sync(&mdata->suspend_work);
		destroy_workqueue(mdata->event_wq);
		mdata->event_wq = NULL;
	}
	of_node_put(mdata->of_node);
	kfree(mdata);
	mdata = NULL;
}

static int xiaomi_keyboard_pm_suspend(struct device *dev)
{
	int ret = 0;

	if (!mdata)
		return 0;

	dbgprint(INFO_LEVEL, "xiaomi_keyboard_pm_suspend: quiesce & enable_irq_wake\n");
	mdata->dev_pm_suspend = true;
	if (mdata->irq > 0)
		disable_irq(mdata->irq);
	if (mdata->event_wq)
		flush_workqueue(mdata->event_wq);
	if (!IS_ERR_OR_NULL(gI2c_client) && !IS_ERR_OR_NULL(gI2c_client->worker)) {
		flush_delayed_work(&gI2c_client->worker->worker_delay);
		if (!IS_ERR_OR_NULL(gI2c_client->worker->worker_queue))
			flush_workqueue(gI2c_client->worker->worker_queue);
	}
	if (mdata->irq > 0) {
		ret = enable_irq_wake(mdata->irq);
		if (ret < 0)
			dbgprint(ERROR_LEVEL, "enable_irq_wake(irq=%d) failed: %d\n",
				 mdata->irq, ret);
	}
	if (g_wakeup_irqno > 0) {
		ret = enable_irq_wake(g_wakeup_irqno);
		if (ret < 0)
			dbgprint(ERROR_LEVEL, "enable_irq_wake(wakeup=%d) failed: %d\n",
				 g_wakeup_irqno, ret);
	}
	return 0;
}

static int xiaomi_keyboard_pm_resume(struct device *dev)
{
	int ret = 0;

	if (!mdata)
		return 0;

	dbgprint(INFO_LEVEL, "xiaomi_keyboard_pm_resume: disable_irq_wake\n");
	if (mdata->irq > 0) {
		ret = disable_irq_wake(mdata->irq);
		if (ret < 0)
			dbgprint(ERROR_LEVEL, "disable_irq_wake(irq=%d) failed: %d\n",
				 mdata->irq, ret);
		enable_irq(mdata->irq);
	}
	if (g_wakeup_irqno > 0) {
		ret = disable_irq_wake(g_wakeup_irqno);
		if (ret < 0)
			dbgprint(ERROR_LEVEL, "disable_irq_wake(wakeup=%d) failed: %d\n",
				 g_wakeup_irqno, ret);
	}
	mdata->dev_pm_suspend = false;
	return 0;
}

static const struct dev_pm_ops xiaomi_keyboard_pm_ops = {
	.suspend = xiaomi_keyboard_pm_suspend,
	.resume = xiaomi_keyboard_pm_resume,
};

static int nanosic_803_probe(struct i2c_client *client)
{
	int ret = 0;
	struct device_node *of_node;
	int irq_pin = -1;
	u32 irq_flags = 0;
	int reset_pin = -1;
	int status_pin = -1;
	int vdd_pin = -1;
	int sleep_pin = -1;
	struct nano_i2c_client *i2client = NULL;

	if (IS_ERR_OR_NULL(client)) {
		dbgprint(ERROR_LEVEL, "nanosic_803_probe client IS_ERR_OR_NULL\n");
		return -EINVAL;
	}

	dbgprint(ALERT_LEVEL, "probe adapter nr %d, addr 0x%x\n",
		 client->adapter->nr, client->addr);

	of_node = client->dev.of_node;
	if (!of_node) {
		dbgprint(ERROR_LEVEL, "nanosic_803_probe of_node == NULL\n");
		return -ENODEV;
	}

	irq_pin = of_get_named_gpio(of_node, "irq_pin", 0);
	if (of_property_read_u32_index(of_node, "irq_pin", 2, &irq_flags))
		irq_flags = IRQF_TRIGGER_RISING | IRQF_ONESHOT | IRQF_NO_SUSPEND;
	dbgprint(ALERT_LEVEL, "irq_pin=%d, irq_flags=0x%x\n", irq_pin, irq_flags);

	reset_pin = of_get_named_gpio(of_node, "reset_pin", 0);
	status_pin = of_get_named_gpio(of_node, "status_pin", 0);
	vdd_pin = of_get_named_gpio(of_node, "vdd_pin", 0);
	sleep_pin = of_get_named_gpio(of_node, "sleep_pin", 0);
	gpio_hall_n_pin = of_get_named_gpio(of_node, "hall_n_pin", 0);
	gpio_hall_s_pin = of_get_named_gpio(of_node, "hall_s_pin", 0);

	dbgprint(ALERT_LEVEL,
		 "reset=%d status=%d vdd=%d sleep=%d hall_n=%d hall_s=%d\n",
		 reset_pin, status_pin, vdd_pin, sleep_pin,
		 gpio_hall_n_pin, gpio_hall_s_pin);

	ret = Nanosic_chardev_register();
	if (ret < 0)
		goto err_chardev;

	ret = Nanosic_input_register();
	if (ret < 0)
		goto err_input;

	ret = Nanosic_cache_init();
	if (ret < 0) {
		dbgprint(ERROR_LEVEL, "Nanosic_cache_init failed\n");
		goto err_cache;
	}

	ret = Nanosic_GPIO_register(vdd_pin, reset_pin, status_pin, irq_pin, sleep_pin);
	if (ret < 0) {
		dbgprint(ERROR_LEVEL, "Nanosic_GPIO_register failed: %d\n", ret);
		goto err_gpio;
	}

	/* Screen is already active during late module boot; notifier tracks transitions. */
	g_panel_status = true;

	Nanosic_PM_init();

	i2client = Nanosic_i2c_register(irq_pin, irq_flags, client->adapter, client->addr);
	if (IS_ERR_OR_NULL(i2client)) {
		ret = -ENODEV;
		goto err_i2c;
	}

	i2client->dev = &client->dev;
	i2c_set_clientdata(client, i2client);
	gI2c_client = i2client;

	device_init_wakeup(&client->dev, true);

	ret = xiaomi_keyboard_init(i2client, of_node);
	if (ret < 0)
		goto err_kb;

	initial = true;
	dbgprint(ALERT_LEVEL, "probe nanosic WN8030 driver succeeded\n");
	return 0;

err_kb:
	device_init_wakeup(&client->dev, false);
	gI2c_client = NULL;
	Nanosic_i2c_release(i2client);
err_i2c:
	Nanosic_PM_free();
	Nanosic_GPIO_release();
err_gpio:
	Nanosic_cache_release();
err_cache:
	Nanosic_input_release();
err_input:
	Nanosic_chardev_release();
err_chardev:
	return ret < 0 ? ret : -ENODEV;
}

static void nanosic_803_remove(struct i2c_client *client)
{
	struct nano_i2c_client *i2client;

	dbgprint(ALERT_LEVEL, "remove nanosic driver begin\n");
	if (!initial)
		return;

	initial = false;
	i2client = i2c_get_clientdata(client);

	xiaomi_keyboard_remove();
	device_init_wakeup(&client->dev, false);
	Nanosic_chardev_release();
	Nanosic_GPIO_release();
	WRITE_ONCE(gI2c_client, NULL);
	Nanosic_i2c_release(i2client);
	Nanosic_PM_free();
	Nanosic_input_release();
	Nanosic_cache_release();

	dbgprint(ALERT_LEVEL, "remove nanosic driver done\n");
}

static const struct of_device_id nanosic_803_of_match[] = {
	{ .compatible = "nanosic,803" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, nanosic_803_of_match);

static const struct i2c_device_id nanosic_803_i2c_id[] = {
	{ "nanosic,803", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, nanosic_803_i2c_id);

static struct i2c_driver nanosic_803_driver = {
	.probe = nanosic_803_probe,
	.remove = nanosic_803_remove,
	.driver = {
		.name = "nanosic,803",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(nanosic_803_of_match),
		.pm = &xiaomi_keyboard_pm_ops,
	},
	.id_table = nanosic_803_i2c_id,
};

static int __init nanosic_driver_init(void)
{
	return i2c_add_driver(&nanosic_803_driver);
}

static void __exit nanosic_driver_exit(void)
{
	i2c_del_driver(&nanosic_803_driver);
}

late_initcall(nanosic_driver_init);
module_exit(nanosic_driver_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("bin.yuan@nanosic.com");
MODULE_DESCRIPTION("Nanosic WN8030 I2C Keyboard Driver (Linux 6.6 port for Xiaomi Pad 6 Pro)");
