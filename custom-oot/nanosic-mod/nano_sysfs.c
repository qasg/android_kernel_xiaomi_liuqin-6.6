/** ***************************************************************************
 * @file nano_sysfs.c
 *
 * @brief Sysfs attributes under /sys/class/nanodev/nanodev0/_*
 *        Ported from Xiaomi 5.10 (liuqin/M81) to Linux 6.6.
 *
 * Original: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 * License: GPL v2
 */

#include <linux/init.h>
#include <linux/device.h>
#include <linux/kdev_t.h>
#include <linux/string.h>
#include "nano_macro.h"

int debuglevel = ERROR_LEVEL;

static ssize_t debuglevel_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "debuglevel=%d\n", debuglevel);
}

static ssize_t debuglevel_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	int ret;
	unsigned int val;
	char debuglevel_data[16] = { 0x27, 0x00, (char)0xFF, (char)0xFF };

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;

	debuglevel = (int)val;
	debuglevel_data[1] = (char)val;
	Nanosic_chardev_client_write(debuglevel_data, sizeof(debuglevel_data));
	return count;
}

static ssize_t schedule_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct nano_i2c_client *i2c_client = gI2c_client;

	if (!IS_ERR_OR_NULL(i2c_client) && !IS_ERR_OR_NULL(i2c_client->worker))
		return scnprintf(buf, PAGE_SIZE,
				 "schedule=%d i2c-read=%d i2c-read-error=%d\n",
				 atomic_read(&i2c_client->worker->schedule_count),
				 atomic_read(&i2c_client->i2c_read_count),
				 atomic_read(&i2c_client->i2c_error_count));
	return scnprintf(buf, PAGE_SIZE, "schedule error\n");
}

static ssize_t schedule_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	int ret;
	unsigned int i, schedule_count;
	struct nano_i2c_client *i2c_client = gI2c_client;

	ret = kstrtouint(buf, 10, &i);
	if (ret)
		return ret;

	if (IS_ERR_OR_NULL(i2c_client))
		return -ENODEV;

	schedule_count = min_t(unsigned int, i, 10000);
	while (schedule_count--)
		Nanosic_workQueue_schedule(i2c_client->worker);

	return count;
}

static ssize_t version_SDK_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "SDK %s\n", DRV_VERSION);
}

static ssize_t version_SDK_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	return count;
}

static ssize_t version_803x_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "version803x=%s\n",
			 strlen(gVers803x) > 0 ? gVers803x : "null");
}

static ssize_t version_803x_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct nano_i2c_client *i2c_client = gI2c_client;

	if (!IS_ERR_OR_NULL(i2c_client)) {
		int i;
		char cmd[I2C_DATA_LENGTH_WRITE] = {
			0x32, 0x00, 0x4F, 0x30, FIELD_HOST, FIELD_803X, 0x01, 0x00, 0x00
		};

		memset(gVers803x, 0, sizeof(gVers803x));
		for (i = 2; i < 8; i++)
			cmd[8] += cmd[i];
		rawdata_show("request 803 version", cmd, sizeof(cmd));
		Nanosic_i2c_write(i2c_client, cmd, sizeof(cmd));
	}
	return count;
}

static ssize_t version_176x_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	bool keypad_connected = (gHallStatus >> 0) & 0x1;
	bool keypad_power     = (gHallStatus >> 1) & 0x1;
	bool keypad_pogopin   = (gHallStatus >> 6) & 0x1;

	if (keypad_connected && keypad_power)
		return scnprintf(buf, PAGE_SIZE,
				 "Connected=[%d] Power=[%d] POGOPIN=[%s] versionKeyPad=[%s]\n",
				 keypad_connected, keypad_power,
				 keypad_pogopin ? "ERROR" : "OK",
				 strlen(gVers176x) > 0 ? gVers176x : "null");

	return scnprintf(buf, PAGE_SIZE, "Connected=[%d] Power=[%d]\n",
			 keypad_connected, keypad_power);
}

static ssize_t version_176x_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct nano_i2c_client *i2c_client = gI2c_client;

	if (!IS_ERR_OR_NULL(i2c_client)) {
		int i;
		char read_status[I2C_DATA_LENGTH_WRITE] = {
			0x32, 0x00, 0x4E, 0x31, FIELD_HOST, FIELD_176X,
			(char)0xA1, 0x01, 0x01, 0x00
		};
		char read_vers[I2C_DATA_LENGTH_WRITE] = {
			0x32, 0x00, 0x4F, 0x30, FIELD_HOST, FIELD_176X, 0x01, 0x00
		};

		gHallStatus = 0;
		for (i = 2; i < 9; i++)
			read_status[9] += read_status[i];
		rawdata_show("request keypad hall status", read_status, sizeof(read_status));
		Nanosic_i2c_write(i2c_client, read_status, sizeof(read_status));

		msleep(10);

		memset(gVers176x, 0, sizeof(gVers176x));
		for (i = 2; i < 8; i++)
			read_vers[8] += read_vers[i];
		rawdata_show("request keypad version", read_vers, sizeof(read_vers));
		Nanosic_i2c_write(i2c_client, read_vers, sizeof(read_vers));
	}
	return count;
}

static ssize_t sleep_803x_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "sleep 803x (panel=%d)\n", g_panel_status);
}

static ssize_t sleep_803x_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	int ret;
	unsigned int val;

	ret = kstrtouint(buf, 16, &val);
	if (ret)
		return ret;

	Nanosic_GPIO_sleep(val > 0);
	return count;
}

static ssize_t gpio_set_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "usage: echo <pin> <level> > _gpioset\n");
}

static ssize_t gpio_set_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	unsigned int gpio_pin = 0;
	unsigned int gpio_value = 0;
	char *orig, *cur, *tok1, *tok2;
	int ret = -EINVAL;

	orig = kstrdup(buf, GFP_KERNEL);
	if (!orig)
		return -ENOMEM;

	cur = orig;
	tok1 = strsep(&cur, " \t\n");
	tok2 = strsep(&cur, " \t\n");

	if (tok1 && tok2 &&
	    kstrtouint(tok1, 10, &gpio_pin) == 0 &&
	    kstrtouint(tok2, 10, &gpio_value) == 0) {
		Nanosic_GPIO_set((int)gpio_pin, gpio_value > 0);
		ret = (int)count;
	}

	kfree(orig);
	return ret;
}

static ssize_t dispatch_keycode_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "dispatch_keycode_show\n");
}

static ssize_t dispatch_keycode_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	int ret;
	unsigned int val;
	char down[12] = { 0x57, 0x00, 0x39, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	char up[12]   = { 0x57, 0x00, 0x39, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

	ret = kstrtouint(buf, 16, &val);
	if (ret)
		return ret;

	down[6] = (char)val;
	Nanosic_i2c_parse(down, sizeof(down));
	Nanosic_i2c_parse(up, sizeof(up));
	return count;
}

static ssize_t reset_8030_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "Usage: echo 1 > _reset8030\n");
}

static ssize_t reset_8030_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	int ret;
	unsigned int cmd;

	ret = kstrtouint(buf, 10, &cmd);
	if (ret)
		return ret;

	if (cmd == 1)
		Nanosic_GPIO_reset();
	return count;
}

static DEVICE_ATTR(_debuglevel,  0600, debuglevel_show,       debuglevel_store);
static DEVICE_ATTR(_schedule,    0600, schedule_show,         schedule_store);
static DEVICE_ATTR(_versionSDK,  0600, version_SDK_show,      version_SDK_store);
static DEVICE_ATTR(_keycode,     0600, dispatch_keycode_show, dispatch_keycode_store);
static DEVICE_ATTR(_version803x, 0600, version_803x_show,     version_803x_store);
static DEVICE_ATTR(_version176x, 0600, version_176x_show,     version_176x_store);
static DEVICE_ATTR(_sleep803x,   0600, sleep_803x_show,       sleep_803x_store);
static DEVICE_ATTR(_gpioset,     0600, gpio_set_show,         gpio_set_store);
static DEVICE_ATTR(_reset8030,   0600, reset_8030_show,       reset_8030_store);

static struct device_attribute *nanosic_sysfs_attrs[] = {
	&dev_attr__debuglevel,
	&dev_attr__schedule,
	&dev_attr__versionSDK,
	&dev_attr__keycode,
	&dev_attr__version803x,
	&dev_attr__version176x,
	&dev_attr__sleep803x,
	&dev_attr__gpioset,
	&dev_attr__reset8030,
};

void Nanosic_sysfs_create(struct device *dev)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(nanosic_sysfs_attrs); i++) {
		if (device_create_file(dev, nanosic_sysfs_attrs[i]))
			dbgprint(ERROR_LEVEL, "failed creating sysfs attr %d\n", i);
	}
}

void Nanosic_sysfs_release(struct device *dev)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(nanosic_sysfs_attrs); i++)
		device_remove_file(dev, nanosic_sysfs_attrs[i]);
}
