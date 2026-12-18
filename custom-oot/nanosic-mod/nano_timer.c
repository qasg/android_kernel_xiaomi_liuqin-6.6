/** ***************************************************************************
 * @file nano_timer.c
 *
 * @brief Fallback polling timer for Nanosic WN8030 on Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include "nano_macro.h"

static struct timer_data_t {
	struct timer_list gTimer;
	struct nano_i2c_client *i2c_client;
	bool active;
} timer_data;

#define HEARTBEAT (10)

static void Nanosic_timer_handler(struct timer_list *t)
{
	struct timer_data_t *td = from_timer(td, t, gTimer);
	struct nano_i2c_client *i2c_client = td->i2c_client;

	if (!td->active)
		return;

	mod_timer(&td->gTimer, jiffies + msecs_to_jiffies(HEARTBEAT));

	if (IS_ERR_OR_NULL(i2c_client))
		return;

	Nanosic_workQueue_schedule(i2c_client->worker);
}

void Nanosic_timer_register(struct nano_i2c_client *i2c_client)
{
	timer_data.i2c_client = i2c_client;
	timer_data.active = true;
	timer_setup(&timer_data.gTimer, Nanosic_timer_handler, 0);
	mod_timer(&timer_data.gTimer, jiffies + msecs_to_jiffies(HEARTBEAT));
}

void Nanosic_timer_release(void)
{
	if (!timer_data.active)
		return;

	timer_data.active = false;
	del_timer_sync(&timer_data.gTimer);
	timer_data.i2c_client = NULL;
}
