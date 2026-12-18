/** ***************************************************************************
 * @file nano_workqueue.c
 *
 * @brief Workqueue bottom-half dispatch for Nanosic WN8030 on Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/interrupt.h>
#include "nano_macro.h"

static bool print_once = true;

static void Nanosic_workQueue_delay_handler(struct work_struct *work)
{
	struct nano_worker_client *work_client =
		container_of(work, struct nano_worker_client, worker_delay.work);
	struct nano_i2c_client *i2c_client;

	if (IS_ERR_OR_NULL(work_client))
		return;

	i2c_client = work_client->worker_data;
	if (IS_ERR_OR_NULL(i2c_client) || IS_ERR_OR_NULL(i2c_client->func))
		return;

	while (atomic_read(&work_client->schedule_delay_count) > 0) {
		i2c_client->func(i2c_client);
		atomic_dec(&work_client->schedule_delay_count);
	}
}

static void Nanosic_workQueue_handler(struct work_struct *work)
{
	struct nano_worker_client *work_client =
		container_of(work, struct nano_worker_client, worker);
	struct nano_i2c_client *i2c_client;

	if (IS_ERR_OR_NULL(work_client))
		return;

	i2c_client = work_client->worker_data;
	if (IS_ERR_OR_NULL(i2c_client))
		return;

	if (print_once) {
		dbgprint(ALERT_LEVEL, "first I2C IRQ dispatched\n");
		print_once = false;
	}

	if (!IS_ERR_OR_NULL(i2c_client->func))
		i2c_client->func(i2c_client);
}

void Nanosic_workQueue_schedule(struct nano_worker_client *worker_client)
{
	if (IS_ERR_OR_NULL(worker_client) || IS_ERR_OR_NULL(worker_client->worker_queue))
		return;

	atomic_inc(&worker_client->schedule_count);

	if (!work_pending(&worker_client->worker)) {
		queue_work(worker_client->worker_queue, &worker_client->worker);
	} else {
		atomic_inc(&worker_client->schedule_delay_count);
		schedule_delayed_work(&worker_client->worker_delay,
				      msecs_to_jiffies(22));
	}
}

struct nano_worker_client *
Nanosic_workQueue_register(struct nano_i2c_client *i2c_client)
{
	struct nano_worker_client *worker_client;

	worker_client = kzalloc(sizeof(*worker_client), GFP_KERNEL);
	if (!worker_client)
		return NULL;

	worker_client->worker_queue =
		create_singlethread_workqueue("nanosic_wq");
	if (!worker_client->worker_queue) {
		kfree(worker_client);
		return NULL;
	}

	INIT_DELAYED_WORK(&worker_client->worker_delay,
			  Nanosic_workQueue_delay_handler);
	INIT_WORK(&worker_client->worker, Nanosic_workQueue_handler);
	atomic_set(&worker_client->schedule_count, 0);
	atomic_set(&worker_client->schedule_delay_count, 0);
	worker_client->worker_data = i2c_client;
	return worker_client;
}

void Nanosic_workQueue_release(struct nano_worker_client *worker_client)
{
	if (IS_ERR_OR_NULL(worker_client))
		return;

	cancel_delayed_work_sync(&worker_client->worker_delay);
	cancel_work_sync(&worker_client->worker);
	if (!IS_ERR_OR_NULL(worker_client->worker_queue))
		destroy_workqueue(worker_client->worker_queue);

	kfree(worker_client);
}
