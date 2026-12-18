/** ***************************************************************************
 * @file nano_cache.c
 *
 * @brief Input event ring cache during screen-off wakeup on Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/module.h>
#include <linux/input.h>
#include <linux/hid.h>
#include "nano_macro.h"

#define MAX_CACHE_BLOCKS (30)

typedef struct {
	EM_PacketType type;
	int     datalen;
	uint8_t data[I2C_DATA_LENGTH_READ];
} cache_buffer_t;

typedef struct cache_s {
	cache_buffer_t cache_buf[MAX_CACHE_BLOCKS];
	uint8_t cache_read_pos;
	uint8_t cache_write_pos;
	spinlock_t cache_spinlock;
	struct timer_list cache_timer;
	uint8_t cache_cnt;
	bool initialized;
} input_cache_t;

static input_cache_t gInputCache;

void Nanosic_cache_expire(struct timer_list *t)
{
	input_cache_t *input_cache = &gInputCache;
	unsigned long flags;

	if (!input_cache->initialized)
		return;

	spin_lock_irqsave(&input_cache->cache_spinlock, flags);
	while (input_cache->cache_cnt) {
		__u8 read_pos = input_cache->cache_read_pos % MAX_CACHE_BLOCKS;
		cache_buffer_t *cache_node = &input_cache->cache_buf[read_pos];

		rawdata_show("cache expire put", (const char *)cache_node->data,
			     cache_node->datalen);
		Nanosic_input_write(cache_node->type, cache_node->data,
				    cache_node->datalen);
		input_cache->cache_read_pos++;
		input_cache->cache_cnt--;
	}
	spin_unlock_irqrestore(&input_cache->cache_spinlock, flags);
}

int Nanosic_cache_put(void)
{
	input_cache_t *input_cache = &gInputCache;
	unsigned long flags;

	if (!input_cache->initialized)
		return 0;

	del_timer_sync(&input_cache->cache_timer);

	spin_lock_irqsave(&input_cache->cache_spinlock, flags);
	while (input_cache->cache_cnt) {
		__u8 read_pos = input_cache->cache_read_pos % MAX_CACHE_BLOCKS;
		cache_buffer_t *cache_node = &input_cache->cache_buf[read_pos];

		rawdata_show("cache put", (const char *)cache_node->data,
			     cache_node->datalen);
		Nanosic_input_write(cache_node->type, cache_node->data,
				    cache_node->datalen);
		input_cache->cache_read_pos++;
		input_cache->cache_cnt--;
	}
	spin_unlock_irqrestore(&input_cache->cache_spinlock, flags);
	return 0;
}

int Nanosic_cache_insert(EM_PacketType type, const void *data, size_t datalen)
{
	input_cache_t *input_cache = &gInputCache;
	unsigned long flags;
	int ret = 0;

	if (!input_cache->initialized || !data ||
	    datalen == 0 || datalen > I2C_DATA_LENGTH_READ)
		return -EINVAL;

	rawdata_show("cache insert", (const char *)data, datalen);

	spin_lock_irqsave(&input_cache->cache_spinlock, flags);
	if (input_cache->cache_cnt < MAX_CACHE_BLOCKS) {
		__u8 write_pos = input_cache->cache_write_pos % MAX_CACHE_BLOCKS;

		memcpy(input_cache->cache_buf[write_pos].data, data, datalen);
		input_cache->cache_buf[write_pos].datalen = (int)datalen;
		input_cache->cache_buf[write_pos].type = type;
		input_cache->cache_write_pos++;
		input_cache->cache_cnt++;
		mod_timer(&input_cache->cache_timer, jiffies + 2 * HZ);
	} else {
		ret = -ENOSPC;
	}
	spin_unlock_irqrestore(&input_cache->cache_spinlock, flags);
	return ret;
}

int Nanosic_cache_init(void)
{
	input_cache_t *input_cache = &gInputCache;

	input_cache->cache_read_pos = 0;
	input_cache->cache_write_pos = 0;
	input_cache->cache_cnt = 0;
	spin_lock_init(&input_cache->cache_spinlock);
	timer_setup(&input_cache->cache_timer, Nanosic_cache_expire, 0);
	input_cache->initialized = true;
	return 0;
}

int Nanosic_cache_release(void)
{
	input_cache_t *input_cache = &gInputCache;

	if (!input_cache->initialized)
		return 0;

	input_cache->initialized = false;
	del_timer_sync(&input_cache->cache_timer);
	return 0;
}
