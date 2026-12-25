/** ***************************************************************************
 * @file nano_pm.c
 *
 * @brief Idle sleep / wakeup power management timer for Nanosic WN8030 on Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include "nano_macro.h"

#define PM_TIMER_TIMEOUT 20000

static int gpio_irq_pin = -1;
static struct timer_list pm_timer;
static bool pm_initialized;
static DEFINE_MUTEX(pm_wakeup_lock);

void Nanosic_PM_sleep(void)
{
	Nanosic_GPIO_sleep(false);
}

void Nanosic_PM_try_wakeup(void)
{
	int level = 1;
	int retry = 3;

	if (!READ_ONCE(pm_initialized) || !g_panel_status || !Nanosic_keyboard_docked())
		return;

	mutex_lock(&pm_wakeup_lock);
	if (!READ_ONCE(pm_initialized) || !g_panel_status || !Nanosic_keyboard_docked()) {
		mutex_unlock(&pm_wakeup_lock);
		return;
	}
	if (gpio_is_valid(gpio_irq_pin))
		level = gpio_get_value(gpio_irq_pin);

	mod_timer(&pm_timer, jiffies + msecs_to_jiffies(PM_TIMER_TIMEOUT));
	Nanosic_GPIO_sleep(true);

	if (level <= 0) {
		dbgprint(INFO_LEVEL, "waiting for WN8030 wakeup...\n");
		msleep(25);
		while (retry--) {
			if (gpio_is_valid(gpio_irq_pin) && gpio_get_value(gpio_irq_pin))
				break;
			if (retry == 0)
				Nanosic_GPIO_reset();
			msleep(1);
		}
	}
	mutex_unlock(&pm_wakeup_lock);
}

static void Nanosic_PM_expire(struct timer_list *timer)
{
	dbgprint(INFO_LEVEL, "WN8030 idle timeout -> sleep\n");
	Nanosic_PM_sleep();
}

void Nanosic_PM_init(void)
{
	timer_setup(&pm_timer, Nanosic_PM_expire, 0);
	gpio_irq_pin = Nanosic_GPIO_irqget();
	pm_initialized = true;
	Nanosic_PM_try_wakeup();
	dbgprint(ALERT_LEVEL, "PM module initialized\n");
}

void Nanosic_PM_free(void)
{
	if (!pm_initialized)
		return;

	WRITE_ONCE(pm_initialized, false);
	mutex_lock(&pm_wakeup_lock);
	del_timer_sync(&pm_timer);
	mutex_unlock(&pm_wakeup_lock);
	dbgprint(ALERT_LEVEL, "PM module released\n");
}
