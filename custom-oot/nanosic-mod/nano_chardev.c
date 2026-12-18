/** ***************************************************************************
 * @file nano_chardev.c
 *
 * @brief Userspace character device /dev/nanodev0 for Nanosic WN8030
 *        Ported from Xiaomi 5.10 (liuqin/M81) to Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/device.h>
#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/uaccess.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include "nano_macro.h"

#define NANODEV_BUFSIZE     (10)
#define CHARDEV_MAX_DEVICES (1)

typedef struct {
	int     datalen;
	uint8_t data[I2C_DATA_LENGTH_READ];
} Q_buffer_t;

typedef struct nano_client_s {
	Q_buffer_t buffer[NANODEV_BUFSIZE];
	uint8_t read_pos;
	uint8_t write_pos;
	bool exit;
	spinlock_t spinlock;
	struct mutex read_mutex;
	struct list_head registry_node;
	wait_queue_head_t waitq;
} nanosic_client_t;

static bool initial;
static struct cdev chrdev;
static struct device *nano_dev;
static struct class *nanosic_cdev_class;
static dev_t nanosic_cdev_basedev;

static LIST_HEAD(client_registry);
static DEFINE_SPINLOCK(client_registry_lock);

#define client_of(__n) container_of(__n, nanosic_client_t, registry_node)

static int Nanosic_chardev_client_register(nanosic_client_t *client)
{
	struct list_head *node;
	unsigned long flags;
	int found = 0;
	int ret = 0;

	if (IS_ERR_OR_NULL(client))
		return -EINVAL;

	spin_lock_irqsave(&client_registry_lock, flags);
	list_for_each(node, &client_registry) {
		if (client_of(node) == client) {
			found = 1;
			break;
		}
	}
	if (found) {
		ret = -EEXIST;
		goto out;
	}
	list_add_tail(&client->registry_node, &client_registry);
out:
	spin_unlock_irqrestore(&client_registry_lock, flags);
	return ret;
}

static int Nanosic_chardev_client_deregister(nanosic_client_t *client)
{
	struct list_head *node;
	unsigned long flags;
	int found = 0;
	int ret = 0;

	if (IS_ERR_OR_NULL(client))
		return -EINVAL;

	spin_lock_irqsave(&client_registry_lock, flags);
	list_for_each(node, &client_registry) {
		if (client_of(node) == client) {
			found = 1;
			break;
		}
	}
	if (!found) {
		ret = -ENODEV;
		goto out;
	}
	list_del(&client->registry_node);
out:
	spin_unlock_irqrestore(&client_registry_lock, flags);
	if (found)
		kfree(client);
	return ret;
}

int Nanosic_chardev_client_write(const char *data, size_t datalen)
{
	struct list_head *node;
	nanosic_client_t *client;
	unsigned long flags;
	__u8 pos;
	int length;

	if (!data || datalen == 0 || !initial)
		return -EINVAL;

	spin_lock_irqsave(&client_registry_lock, flags);
	list_for_each(node, &client_registry) {
		client = client_of(node);
		if (IS_ERR_OR_NULL(client))
			continue;
		pos = (client->write_pos + 1) % NANODEV_BUFSIZE;
		if (pos != client->read_pos) {
			length = datalen > I2C_DATA_LENGTH_READ ?
				 I2C_DATA_LENGTH_READ : (int)datalen;
			memcpy(client->buffer[pos].data, data, length);
			client->buffer[pos].datalen = length;
			client->write_pos = pos;
			wake_up_interruptible(&client->waitq);
		}
	}
	spin_unlock_irqrestore(&client_registry_lock, flags);
	return 0;
}

int Nanosic_chardev_client_notify_close(void)
{
	struct list_head *node;
	nanosic_client_t *client;
	unsigned long flags;

	if (!initial)
		return -ENODEV;

	spin_lock_irqsave(&client_registry_lock, flags);
	list_for_each(node, &client_registry) {
		client = client_of(node);
		if (IS_ERR_OR_NULL(client))
			continue;
		client->exit = true;
		wake_up_interruptible(&client->waitq);
	}
	spin_unlock_irqrestore(&client_registry_lock, flags);
	return 0;
}

static int Nanosic_chardev_fops_open(struct inode *inode, struct file *file)
{
	nanosic_client_t *client;

	client = kzalloc(sizeof(*client), GFP_KERNEL);
	if (!client)
		return -ENOMEM;

	client->read_pos = 0;
	client->write_pos = 0;
	client->exit = false;
	spin_lock_init(&client->spinlock);
	init_waitqueue_head(&client->waitq);
	mutex_init(&client->read_mutex);

	if (Nanosic_chardev_client_register(client) < 0) {
		kfree(client);
		return -EEXIST;
	}

	file->private_data = client;
	try_module_get(THIS_MODULE);
	return 0;
}

static __poll_t Nanosic_chardev_fops_poll(struct file *file,
					  struct poll_table_struct *wait)
{
	nanosic_client_t *client = file->private_data;
	unsigned long flags;
	__poll_t mask = 0;

	if (IS_ERR_OR_NULL(client))
		return EPOLLERR;

	poll_wait(file, &client->waitq, wait);

	spin_lock_irqsave(&client_registry_lock, flags);
	if (client->exit)
		mask |= EPOLLHUP;
	if (client->read_pos != client->write_pos)
		mask |= EPOLLIN | EPOLLRDNORM;
	spin_unlock_irqrestore(&client_registry_lock, flags);

	return mask;
}

static ssize_t Nanosic_chardev_fops_read(struct file *file, char __user *user,
					 size_t size, loff_t *loff)
{
	nanosic_client_t *client = file->private_data;
	u8 tmp_data[I2C_DATA_LENGTH_READ];
	unsigned long flags;
	uint8_t read_pos;
	int length = 0;
	int retval = 0;

	if (IS_ERR_OR_NULL(client))
		return -EFAULT;

	mutex_lock(&client->read_mutex);

	retval = wait_event_interruptible(client->waitq,
			(client->read_pos != client->write_pos) || client->exit);
	if (retval || signal_pending(current)) {
		mutex_unlock(&client->read_mutex);
		return -ERESTARTSYS;
	}

	/* Copy out to local stack buffer before releasing spinlock (safe for copy_to_user) */
	spin_lock_irqsave(&client_registry_lock, flags);
	if (client->exit) {
		retval = -ENODATA;
	} else if (client->read_pos != client->write_pos) {
		Q_buffer_t *buf;

		read_pos = (client->read_pos + 1) % NANODEV_BUFSIZE;
		buf = &client->buffer[read_pos];
		if (buf->datalen > 0) {
			length = min_t(int, buf->datalen,
				       (int)min_t(size_t, size, sizeof(tmp_data)));
			memcpy(tmp_data, buf->data, length);
			client->read_pos = read_pos;
			retval = length;
		}
	}
	spin_unlock_irqrestore(&client_registry_lock, flags);

	if (retval > 0) {
		if (copy_to_user(user, tmp_data, retval))
			retval = -EFAULT;
	}

	mutex_unlock(&client->read_mutex);
	return retval;
}

static ssize_t Nanosic_chardev_fops_write(struct file *file,
					  const char __user *user,
					  size_t size, loff_t *loff)
{
	char data[I2C_DATA_LENGTH_WRITE] = { 0 };
	size_t copy;
	int ret;
	nanosic_client_t *client = file->private_data;

	if (IS_ERR_OR_NULL(client))
		return -EINVAL;

	copy = min_t(size_t, size, sizeof(data));
	if (copy_from_user(data, user, copy))
		return -EFAULT;

	rawdata_show("write cmd", data, copy);

	if (copy != I2C_DATA_LENGTH_WRITE)
		return (ssize_t)copy;

	if (IS_ERR_OR_NULL(gI2c_client))
		return -ENODEV;

	if (data[0] == 0x32 && data[1] == 0x00 && data[2] == 0x4F &&
	    data[3] == 0x20 && data[4] == (char)0x80 && data[5] == (char)0x80 &&
	    data[6] == (char)0xE1 && data[7] == 0x01 && data[8] == 0x00) {
		ret = Nanosic_Hall_notify(gpio_hall_n_pin, gpio_hall_s_pin);
	} else if (data[0] == 0x32 && data[2] == 0x4F && data[3] == 0x30 &&
		   data[4] == (char)0x80 && data[5] == 0x18 && data[6] == 0x1D) {
		ret = Nanosic_GPIO_recovery(gI2c_client, data, (int)copy);
	} else {
		ret = Nanosic_i2c_write(gI2c_client, data, copy);
	}

	return ret;
}

static int Nanosic_chardev_fops_release(struct inode *inode, struct file *file)
{
	nanosic_client_t *client = file->private_data;

	if (IS_ERR_OR_NULL(client))
		return -EINVAL;

	Nanosic_chardev_client_deregister(client);
	module_put(THIS_MODULE);
	file->private_data = NULL;
	return 0;
}

static long Nanosic_chardev_fops_ioctl(struct file *file, unsigned int cmd,
				       unsigned long args)
{
	return -ENOSYS;
}

static char *Nanosic_chardev_devnode(const struct device *dev, umode_t *mode)
{
	if (mode)
		*mode = 0666;
	return NULL;
}

static const struct file_operations nanosic_cdev_fops = {
	.owner          = THIS_MODULE,
	.llseek         = no_llseek,
	.open           = Nanosic_chardev_fops_open,
	.release        = Nanosic_chardev_fops_release,
	.write          = Nanosic_chardev_fops_write,
	.read           = Nanosic_chardev_fops_read,
	.unlocked_ioctl = Nanosic_chardev_fops_ioctl,
	.compat_ioctl   = Nanosic_chardev_fops_ioctl,
	.poll           = Nanosic_chardev_fops_poll,
};

static int Nanosic_chardev_claim(void)
{
	cdev_init(&chrdev, &nanosic_cdev_fops);
	chrdev.owner = THIS_MODULE;

	if (cdev_add(&chrdev, nanosic_cdev_basedev, 1)) {
		dbgprint(ERROR_LEVEL, "Cannot add character device\n");
		return -ENODEV;
	}

	nano_dev = device_create(nanosic_cdev_class, NULL,
				 nanosic_cdev_basedev, NULL,
				 "%s%d", DRV_TOKEN, 0);
	if (IS_ERR(nano_dev)) {
		int err = PTR_ERR(nano_dev);

		nano_dev = NULL;
		cdev_del(&chrdev);
		dbgprint(ERROR_LEVEL, "Cannot create nanosic device: %d\n", err);
		return err;
	}

	Nanosic_sysfs_create(nano_dev);
	return 0;
}

int Nanosic_chardev_register(void)
{
	int ret;

	ret = alloc_chrdev_region(&nanosic_cdev_basedev, 0,
				  CHARDEV_MAX_DEVICES, DRV_TOKEN);
	if (ret < 0) {
		dbgprint(ERROR_LEVEL, "alloc_chrdev_region failed: %d\n", ret);
		return ret;
	}

	nanosic_cdev_class = class_create(DRV_TOKEN);
	if (IS_ERR(nanosic_cdev_class)) {
		ret = PTR_ERR(nanosic_cdev_class);
		nanosic_cdev_class = NULL;
		unregister_chrdev_region(nanosic_cdev_basedev, CHARDEV_MAX_DEVICES);
		dbgprint(ERROR_LEVEL, "class_create failed: %d\n", ret);
		return ret;
	}
	nanosic_cdev_class->devnode = Nanosic_chardev_devnode;

	ret = Nanosic_chardev_claim();
	if (ret < 0) {
		class_destroy(nanosic_cdev_class);
		nanosic_cdev_class = NULL;
		unregister_chrdev_region(nanosic_cdev_basedev, CHARDEV_MAX_DEVICES);
		return ret;
	}

	initial = true;
	dbgprint(ALERT_LEVEL, "chardev /dev/%s0 created\n", DRV_TOKEN);
	return 0;
}

void Nanosic_chardev_release(void)
{
	if (!initial)
		return;

	Nanosic_chardev_client_notify_close();

	if (!IS_ERR_OR_NULL(nano_dev)) {
		Nanosic_sysfs_release(nano_dev);
		nano_dev = NULL;
	}

	device_destroy(nanosic_cdev_class, nanosic_cdev_basedev);
	cdev_del(&chrdev);
	class_destroy(nanosic_cdev_class);
	nanosic_cdev_class = NULL;
	unregister_chrdev_region(nanosic_cdev_basedev, CHARDEV_MAX_DEVICES);

	initial = false;
}
