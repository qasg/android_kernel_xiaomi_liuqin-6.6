/*
 * FPC1020 Fingerprint sensor device driver
 *
 * This driver will control the platform resources that the FPC fingerprint
 * sensor needs to operate. The major things are probing the sensor to check
 * that it is actually connected and let the Kernel know this and with that also
 * enabling and disabling of regulators, controlling GPIOs such as sensor reset
 * line, sensor IRQ line.
 *
 * The driver will expose most of its available functionality in sysfs which
 * enables dynamic control of these features from eg. a user space process.
 *
 * The sensor's IRQ events will be pushed to Kernel's event handling system and
 * are exposed in the drivers event node.
 *
 * This driver will NOT send any commands to the sensor it only controls the
 * electrical parts.
 *
 *
 * Copyright (c) 2015 Fingerprint Cards AB <tech@fingerprints.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License Version 2
 * as published by the Free Software Foundation.
 */

//#define FPC_DRM_INTERFACE_WA
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pinctrl/consumer.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/pm_wakeup.h>
#include <linux/fb.h>
#include <linux/pinctrl/qcom-pinctrl.h>
//#include <drm/drm_bridge.h>
#ifndef FPC_DRM_INTERFACE_WA
#include <linux/workqueue.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#endif
//#include <asm/hwconf_manager.h>

// clang-format off
#define FPC_GPIO_NO_DEFAULT				-1
#define FPC_TTW_HOLD_TIME				2000

#define RESET_LOW_SLEEP_MIN_US			5000
#define RESET_LOW_SLEEP_MAX_US			(RESET_LOW_SLEEP_MIN_US + 100)
#define RESET_HIGH_SLEEP1_MIN_US		100
#define RESET_HIGH_SLEEP1_MAX_US		(RESET_HIGH_SLEEP1_MIN_US + 100)
#define RESET_HIGH_SLEEP2_MIN_US		5000
#define RESET_HIGH_SLEEP2_MAX_US		(RESET_HIGH_SLEEP2_MIN_US + 100)
#define PWR_ON_SLEEP_MIN_US				100
#define PWR_ON_SLEEP_MAX_US				(PWR_ON_SLEEP_MIN_US + 900)

#define NUM_PARAMS_REG_ENABLE_SET		2

#define RELEASE_WAKELOCK_W_V			"release_wakelock_with_verification"
#define RELEASE_WAKELOCK				"release_wakelock"
#define START_IRQS_RECEIVED_CNT			"start_irqs_received_counter"

#define HWMON_CONPONENT_NAME			"fingerprint"
// clang-format on

static const char *const pctl_names[] = {
	"fpc1020_reset_reset",
	"fpc1020_reset_active",
	"fpc1020_irq_active",
};

enum fpc_power_config {
	FPC_POWER_GPIO_1V8,
	FPC_POWER_REGULATOR_3V3,
};

struct fpc1020_data {
	struct device *dev;

	struct pinctrl *fingerprint_pinctrl;
	struct pinctrl_state *pinctrl_state[ARRAY_SIZE(pctl_names)];
	struct regulator *vreg;
	enum fpc_power_config power_cfg;
	bool power_enabled;
	bool vreg_load_set;

	struct wakeup_source *ttw_wl;
	spinlock_t ttw_lock;
	int irq_gpio;
	int rst_gpio;
	int irq;

	/*GPIO for voltage control */
	int vdd1v8_gpio;

	atomic_t nbr_irqs_received;
	int nbr_irqs_received_counter_start;

	struct mutex lock; /* To set/get exported values in sysfs */
	bool prepared;
	bool irq_requested;
	bool gpios_requested;
	bool irq_enabled;
	bool irq_wake_enabled;
	bool removing;
	bool sysfs_ready;

	atomic_t wakeup_enabled; /* Used both in ISR and non-ISR */
	int irqf;
	//struct notifier_block fb_notifier;
	struct workqueue_struct *screen_state_wq;
	struct delayed_work screen_state_dw;
	struct drm_panel *active_panel;
	void *panel_cookie;
	unsigned int panel_retries;
	bool fb_black;
	struct mutex fb_lock;
	bool wait_finger_down;
	struct work_struct work;
};

static int reset_gpio_res(struct fpc1020_data *fpc1020);

/*
 * request/release GPIO for voltage control.
 *
 */
static int request_vreg_gpio(struct fpc1020_data *fpc1020, bool enable);
static int irq_setup(struct fpc1020_data *fpc1020, bool enable);
static int vreg_setup(struct fpc1020_data *fpc1020, const char *name,
		      bool enable);
static int device_prepare(struct fpc1020_data *fpc1020, bool enable);
static irqreturn_t fpc1020_irq_handler(int irq, void *handle);
static int fpc1020_request_named_gpio(struct fpc1020_data *fpc1020,
				      const char *label, int *gpio);
static int hw_reset(struct fpc1020_data *fpc1020);
#ifndef FPC_DRM_INTERFACE_WA
static void fpc_register_panel_notifier_work(struct work_struct *work);
#endif
static int select_pin_ctl(struct fpc1020_data *fpc1020, const char *name);
static int fpc_power_set_locked(struct fpc1020_data *fpc1020, bool enable);
static int fpc_power_off_locked(struct fpc1020_data *fpc1020);
static int reset_gpio_res(struct fpc1020_data *fpc1020)
{
	if (!fpc1020)
		return -EINVAL;

	fpc1020->vdd1v8_gpio = FPC_GPIO_NO_DEFAULT;
	fpc1020->irq_gpio = FPC_GPIO_NO_DEFAULT;
	fpc1020->irq = FPC_GPIO_NO_DEFAULT;

	return 0;
}

static int fpc_irq_wake_locked(struct fpc1020_data *fpc1020, bool enable)
{
	int rc;

	if (enable == fpc1020->irq_wake_enabled)
		return 0;
	if (!fpc1020->irq_requested)
		return -EINVAL;
	rc = enable ? enable_irq_wake(fpc1020->irq) :
		disable_irq_wake(fpc1020->irq);
	if (!rc)
		fpc1020->irq_wake_enabled = enable;
	return rc;
}

static int irq_setup(struct fpc1020_data *fpc1020, bool enable)
{
	int rc;

	if (!fpc1020->irq_requested || !gpio_is_valid(fpc1020->irq_gpio))
		return -EINVAL;
	/* Mask first on power-off, even if dropping the wake vote fails. */
	if (!enable && fpc1020->irq_enabled) {
		disable_irq_nosync(fpc1020->irq);
		fpc1020->irq_enabled = false;
	}
	rc = fpc_irq_wake_locked(fpc1020,
			enable && atomic_read(&fpc1020->wakeup_enabled));
	if (rc)
		return rc;
	if (enable != fpc1020->irq_enabled) {
		if (enable)
			enable_irq(fpc1020->irq);
		else
			disable_irq_nosync(fpc1020->irq);
		fpc1020->irq_enabled = enable;
	}
	return 0;
}

static int vreg_setup(struct fpc1020_data *fpc1020, const char *name,
		      bool enable)
{
	if (strcmp(name, "vdd_ana") || !fpc1020->gpios_requested ||
	    !gpio_is_valid(fpc1020->vdd1v8_gpio))
		return -ENODEV;
	return gpio_direction_output(fpc1020->vdd1v8_gpio, enable);
}

static int fpc_release_gpios_locked(struct fpc1020_data *fpc1020)
{
	int rc = fpc_irq_wake_locked(fpc1020, false);

	if (rc) {
		dev_err(fpc1020->dev, "IRQ wake release failed: %d\n", rc);
		/* Keep ownership so a real cleanup can still drop this vote. */
		return rc;
	}
	if (fpc1020->irq_requested) {
		if (fpc1020->irq_enabled)
			disable_irq_nosync(fpc1020->irq);
		devm_free_irq(fpc1020->dev, fpc1020->irq, fpc1020);
		fpc1020->irq_requested = false;
		fpc1020->irq_enabled = false;
	}
	if (gpio_is_valid(fpc1020->irq_gpio))
		gpio_free(fpc1020->irq_gpio);
	if (gpio_is_valid(fpc1020->vdd1v8_gpio))
		gpio_free(fpc1020->vdd1v8_gpio);
	reset_gpio_res(fpc1020);
	fpc1020->gpios_requested = false;
	return rc;
}

static int request_vreg_gpio(struct fpc1020_data *fpc1020, bool enable)
{
	struct device *dev = fpc1020->dev;
	int rc = 0, irq;

	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing) {
		rc = -ENODEV;
		goto out;
	}
	if (!enable) {
		if (fpc1020->prepared || fpc1020->power_enabled || fpc1020->vreg_load_set) {
			rc = -EBUSY;
			goto out;
		}
		rc = fpc_release_gpios_locked(fpc1020);
		goto out;
	}
	if (fpc1020->gpios_requested)
		goto out;
	/* 3V3 is supplied by fp_vdd_vreg, not an absent gpio_vdd1v8. */
	if (fpc1020->power_cfg == FPC_POWER_GPIO_1V8) {
		rc = fpc1020_request_named_gpio(fpc1020, "fpc,gpio_vdd1v8",
				&fpc1020->vdd1v8_gpio);
		if (rc)
			goto unwind;
	}
	rc = fpc1020_request_named_gpio(fpc1020, "fpc,gpio_irq",
			&fpc1020->irq_gpio);
	if (rc)
		goto unwind;
	rc = gpio_direction_input(fpc1020->irq_gpio);
	if (rc)
		goto unwind;
	rc = select_pin_ctl(fpc1020, "fpc1020_irq_active");
	if (rc)
		goto unwind;
	irq = gpio_to_irq(fpc1020->irq_gpio);
	if (irq <= 0) {
		rc = irq ? irq : -EINVAL;
		goto unwind;
	}
	rc = devm_request_threaded_irq(dev, irq, NULL, fpc1020_irq_handler,
			fpc1020->irqf, dev_name(dev), fpc1020);
	if (rc)
		goto unwind;
	fpc1020->irq = irq;
	fpc1020->irq_requested = true;
	fpc1020->irq_enabled = true;
	fpc1020->gpios_requested = true;
	goto out;
unwind:
	{
		int cleanup = fpc_release_gpios_locked(fpc1020);

		if (cleanup)
			dev_err(dev, "GPIO unwind failed: %d\n", cleanup);
	}
out:
	mutex_unlock(&fpc1020->lock);
	return rc;
}

static int fpc_power_set_locked(struct fpc1020_data *fpc1020, bool enable)
{
	int rc, cleanup;

	if (enable == fpc1020->power_enabled &&
	    (enable || !fpc1020->vreg_load_set))
		return 0;
	if (fpc1020->power_cfg == FPC_POWER_GPIO_1V8) {
		rc = vreg_setup(fpc1020, "vdd_ana", enable);
		if (!rc)
			fpc1020->power_enabled = enable;
		return rc;
	}
	if (IS_ERR_OR_NULL(fpc1020->vreg))
		return -ENODEV;
	if (enable) {
		rc = regulator_set_load(fpc1020->vreg, 100000);
		if (rc)
			return rc;
		fpc1020->vreg_load_set = true;
		/* Take our own vote even if another consumer already powers it. */
		rc = regulator_enable(fpc1020->vreg);
		if (rc) {
			cleanup = regulator_set_load(fpc1020->vreg, 0);
			if (!cleanup)
				fpc1020->vreg_load_set = false;
			else
				dev_err(fpc1020->dev, "load unwind failed: %d\n", cleanup);
			return rc;
		}
		fpc1020->power_enabled = true;
	} else {
		if (fpc1020->power_enabled) {
			rc = regulator_disable(fpc1020->vreg);
			if (rc)
				return rc;
			fpc1020->power_enabled = false;
		}
		rc = regulator_set_load(fpc1020->vreg, 0);
		if (rc)
			return rc;
		fpc1020->vreg_load_set = false;
	}
	return 0;
}

/*
 * sysfs node for release GPIO.
 *
 */

static ssize_t request_vreg_gpio_set(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	int rc;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	if (sysfs_streq(buf, "enable"))
		rc = request_vreg_gpio(fpc1020, true);
	else if (sysfs_streq(buf, "disable"))
		rc = request_vreg_gpio(fpc1020, false);
	else
		return -EINVAL;

	return rc ? rc : count;
}

static DEVICE_ATTR(request_vreg, S_IWUSR, NULL, request_vreg_gpio_set);

/*
 * sysfs node for controlling clocks.
 *
 * This is disabled in platform variant of this driver but kept for
 * backwards compatibility. Only prints a debug print that it is
 * disabled.
 */
static ssize_t clk_enable_set(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	dev_dbg(dev, "clk_enable sysfs node not enabled in platform driver\n");

	return count;
}

static DEVICE_ATTR(clk_enable, S_IWUSR, NULL, clk_enable_set);

/**
 * Will try to select the set of pins (GPIOS) defined in a pin control node of
 * the device tree named @p name.
 *
 * The node can contain several eg. GPIOs that is controlled when selecting it.
 * The node may activate or deactivate the pins it contains, the action is
 * defined in the device tree node itself and not here. The states used
 * internally is fetched at probe time.
 *
 * @see pctl_names
 * @see fpc1020_probe
 */
static int select_pin_ctl(struct fpc1020_data *fpc1020, const char *name)
{
	size_t i;
	int rc;
	struct device *dev = fpc1020->dev;
	dev_dbg(dev, "fpc %s --->: enter! \n", __func__);

	for (i = 0; i < ARRAY_SIZE(pctl_names); i++) {
		const char *n = pctl_names[i];

		if (sysfs_streq(name, n)) {
			rc = pinctrl_select_state(fpc1020->fingerprint_pinctrl,
						  fpc1020->pinctrl_state[i]);
			if (rc)
				dev_err(dev, "fpc %s: cannot select '%s'\n",
					__func__, name);
			else
				dev_dbg(dev, "fpc %s: selected '%s'\n",
					__func__, name);
			goto exit;
		}
	}

	rc = -EINVAL;
	dev_err(dev, "%s:'%s' not found gpio\n", __func__, name);

exit:
	return rc;
}

static ssize_t pinctl_set(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	int rc;

	mutex_lock(&fpc1020->lock);
	rc = fpc1020->removing ? -ENODEV : select_pin_ctl(fpc1020, buf);
	mutex_unlock(&fpc1020->lock);

	return rc ? rc : count;
}

static DEVICE_ATTR(pinctl_set, S_IWUSR, NULL, pinctl_set);

static ssize_t regulator_enable_set(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	char op;
	char trailing;
	char name[16];
	int rc, n;
	bool enable;

	n = sscanf(buf, "%15[^,],%c %c", name, &op, &trailing);
	if (n != NUM_PARAMS_REG_ENABLE_SET)
		return -EINVAL;
	if (op == 'e')
		enable = true;
	else if (op == 'd')
		enable = false;
	else
		return -EINVAL;

	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing)
		rc = -ENODEV;
	else if (strcmp(name, "vdd_ana"))
		rc = -ENODEV;
	else
		rc = enable ? fpc_power_set_locked(fpc1020, true) :
			fpc_power_off_locked(fpc1020);
	mutex_unlock(&fpc1020->lock);

	return rc ? rc : count;
}

static DEVICE_ATTR(regulator_enable, S_IWUSR, NULL, regulator_enable_set);

static int hw_reset(struct fpc1020_data *fpc1020)
{
	int irq_gpio;
	int rc;
	struct device *dev = fpc1020->dev;

	dev_dbg(dev, "fpc %s --->: enter! \n", __func__);
	if (!fpc1020->gpios_requested || !gpio_is_valid(fpc1020->irq_gpio))
		return -ENODEV;
	if (!fpc1020->power_enabled)
		return -EIO;

	rc = select_pin_ctl(fpc1020, "fpc1020_reset_active");
	if (rc)
		goto exit;
	usleep_range(RESET_HIGH_SLEEP1_MIN_US, RESET_HIGH_SLEEP1_MAX_US);

	rc = select_pin_ctl(fpc1020, "fpc1020_reset_reset");
	if (rc)
		goto exit;
	usleep_range(RESET_LOW_SLEEP_MIN_US, RESET_LOW_SLEEP_MAX_US);

	rc = select_pin_ctl(fpc1020, "fpc1020_reset_active");
	if (rc)
		goto exit;
	usleep_range(RESET_HIGH_SLEEP2_MIN_US, RESET_HIGH_SLEEP2_MAX_US);

	irq_gpio = gpio_get_value(fpc1020->irq_gpio);
	dev_info(dev, "IRQ after reset %d\n", irq_gpio);

exit:
	dev_dbg(dev, "fpc %s <---: exit! \n", __func__);
	return rc;
}

static int power_reset(struct fpc1020_data *fpc1020)
{
	int rc;

	if (!fpc1020->power_enabled)
		return -EIO;
	rc = fpc_power_set_locked(fpc1020, false);
	if (rc)
		return rc;
	usleep_range(100 * 1000, 200 * 1000);
	rc = fpc_power_set_locked(fpc1020, true);
	if (rc)
		return rc;
	usleep_range(100 * 1000, 200 * 1000);
	return 0;
}

static ssize_t power_ctrl_get(struct device *device,
			      struct device_attribute *attribute, char *buffer)
{
	int enabled;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(device);

	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing)
		enabled = -ENODEV;
	else if (fpc1020->power_cfg == FPC_POWER_REGULATOR_3V3)
		enabled = IS_ERR_OR_NULL(fpc1020->vreg) ? -ENODEV :
			regulator_is_enabled(fpc1020->vreg);
	else
		enabled = gpio_is_valid(fpc1020->vdd1v8_gpio) ?
			gpio_get_value(fpc1020->vdd1v8_gpio) : -ENODEV;
	mutex_unlock(&fpc1020->lock);

	if (enabled < 0)
		return enabled;
	return scnprintf(buffer, PAGE_SIZE, "%i\n", enabled);
}

static ssize_t power_ctrl_set(struct device *device,
			      struct device_attribute *attr, const char *buf,
			      size_t count)
{
	int status = 0;
	bool was_enabled;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(device);

	mutex_lock(&fpc1020->lock);

	if (fpc1020->removing) {
		status = -ENODEV;
	} else if (sysfs_streq(buf, "enable")) {
		was_enabled = fpc1020->power_enabled;
		status = fpc_power_set_locked(fpc1020, true);
		if (!status && !was_enabled)
			usleep_range(100 * 1000, 200 * 1000);
	} else if (sysfs_streq(buf, "disable") || sysfs_streq(buf, "force_disable")) {
		/* Drop only our vote; never force another consumer's rail off. */
		status = fpc_power_off_locked(fpc1020);
	} else if (sysfs_streq(buf, "power_on_reset")) {
		if (!fpc1020->gpios_requested) {
			status = -ENODEV;
			goto out;
		}
		was_enabled = fpc1020->power_enabled;
		status = fpc_power_set_locked(fpc1020, true);
		if (!status && !was_enabled)
			usleep_range(100 * 1000, 200 * 1000);
		if (!status)
			status = hw_reset(fpc1020);
		if (status) {
			int cleanup = fpc_power_off_locked(fpc1020);

			if (cleanup)
				dev_err(device, "power/reset unwind failed: %d\n", cleanup);
		}
	} else {
		status = -EINVAL;
	}

out:
	mutex_unlock(&fpc1020->lock);

	return status ? status : count;
}

static DEVICE_ATTR(power_ctrl, S_IWUSR, power_ctrl_get, power_ctrl_set);

static ssize_t screen_get(struct device *device,
			  struct device_attribute *attribute, char *buffer)
{
	int value;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(device);

	mutex_lock(&fpc1020->fb_lock);
	value = fpc1020->fb_black ? 1 : 0;
	mutex_unlock(&fpc1020->fb_lock);

	return scnprintf(buffer, PAGE_SIZE, "%i\n", value);
}

static DEVICE_ATTR(screen, S_IRUSR | S_IWUSR, screen_get, NULL);

static ssize_t hw_reset_set(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	int rc;
	bool was_prepared;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	if (sysfs_streq(buf, "reset")) {
		mutex_lock(&fpc1020->lock);
		was_prepared = fpc1020->prepared;
		if (!fpc1020->removing)
			WRITE_ONCE(fpc1020->prepared, false);
		rc = fpc1020->removing ? -ENODEV : power_reset(fpc1020);
		if (!rc)
			rc = hw_reset(fpc1020);
		if (rc && !fpc1020->removing) {
			int cleanup = fpc_power_off_locked(fpc1020);

			if (cleanup)
				dev_err(dev, "reset unwind failed: %d\n", cleanup);
		} else if (!rc)
			WRITE_ONCE(fpc1020->prepared, was_prepared);
		mutex_unlock(&fpc1020->lock);
	} else {
		return -EINVAL;
	}

	return rc ? rc : count;
}

static DEVICE_ATTR(hw_reset, S_IWUSR, NULL, hw_reset_set);

static int fpc_power_off_locked(struct fpc1020_data *fpc1020)
{
	int rc, first = 0;

	/* Reset/masking has invalidated readiness even if a power vote remains. */
	WRITE_ONCE(fpc1020->prepared, false);
	if (fpc1020->irq_requested) {
		rc = irq_setup(fpc1020, false);
		if (rc)
			first = rc;
	}
	rc = select_pin_ctl(fpc1020, "fpc1020_reset_reset");
	if (rc) {
		if (!first)
			first = rc;
	} else {
		usleep_range(PWR_ON_SLEEP_MIN_US, PWR_ON_SLEEP_MAX_US);
	}
	rc = fpc_power_set_locked(fpc1020, false);
	if (rc && !first)
		first = rc;
	return first;
}

/**
 * Will setup GPIOs, and regulators to correctly initialize the touch sensor to
 * be ready for work.
 *
 * In the correct order according to the sensor spec this function will
 * enable/disable regulators, and reset line, all to set the sensor in a
 * correct power on or off state "electrical" wise.
 *
 * @see  device_prepare_set
 * @note This function will not send any commands to the sensor it will only
 *       control it "electrically".
 */
static int device_prepare(struct fpc1020_data *fpc1020, bool enable)
{
	int rc = 0, cleanup;
	struct device *dev = fpc1020->dev;

	mutex_lock(&fpc1020->lock);
	if (enable) {
		if (fpc1020->removing) {
			rc = -ENODEV;
			goto out;
		}
		if (fpc1020->prepared)
			goto out;
		if (!fpc1020->gpios_requested) {
			rc = -EINVAL;
			goto out;
		}
		rc = select_pin_ctl(fpc1020, "fpc1020_reset_reset");
		if (rc)
			goto unwind;
		rc = fpc_power_set_locked(fpc1020, true);
		if (rc)
			goto unwind;
		usleep_range(PWR_ON_SLEEP_MIN_US, PWR_ON_SLEEP_MAX_US);
		rc = hw_reset(fpc1020);
		if (rc)
			goto unwind;
		rc = irq_setup(fpc1020, true);
		if (rc)
			goto unwind;
		/* Electrical readiness only; the HAL must still handshake with TA. */
		WRITE_ONCE(fpc1020->prepared, true);
		dev_info(dev, "fingerprint power prepared using %s\n",
			 fpc1020->power_cfg == FPC_POWER_REGULATOR_3V3 ? "fp_vdd_vreg" : "GPIO");
		goto out;
	}
	if (fpc1020->prepared || fpc1020->power_enabled || fpc1020->vreg_load_set ||
	    fpc1020->irq_requested) {
		rc = fpc_power_off_locked(fpc1020);
	}
	goto out;
unwind:
	cleanup = irq_setup(fpc1020, false);
	if (cleanup)
		dev_err(dev, "IRQ unwind failed: %d\n", cleanup);
	cleanup = select_pin_ctl(fpc1020, "fpc1020_reset_reset");
	if (cleanup)
		dev_err(dev, "reset unwind failed: %d\n", cleanup);
	cleanup = fpc_power_set_locked(fpc1020, false);
	if (cleanup)
		dev_err(dev, "power unwind failed: %d\n", cleanup);
out:
	mutex_unlock(&fpc1020->lock);
	return rc;
}

/**
 * sysfs node to enable/disable (power up/power down) the touch sensor
 *
 * @see device_prepare
 */
static ssize_t device_prepare_set(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	int rc;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	if (sysfs_streq(buf, "enable"))
		rc = device_prepare(fpc1020, true);
	else if (sysfs_streq(buf, "disable"))
		rc = device_prepare(fpc1020, false);
	else
		return -EINVAL;

	return rc ? rc : count;
}

static DEVICE_ATTR(device_prepare, S_IWUSR, NULL, device_prepare_set);

static ssize_t power_cfg_set(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	int rc = 0;
	enum fpc_power_config config;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	if (sysfs_streq(buf, "1V8"))
		config = FPC_POWER_GPIO_1V8;
	else if (sysfs_streq(buf, "3V3"))
		config = FPC_POWER_REGULATOR_3V3;
	else
		return -EINVAL;
	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing)
		rc = -ENODEV;
	else if (config != fpc1020->power_cfg &&
		 (fpc1020->prepared || fpc1020->power_enabled ||
		  fpc1020->vreg_load_set || fpc1020->gpios_requested))
		rc = -EBUSY;
	else if (config == FPC_POWER_REGULATOR_3V3 && IS_ERR_OR_NULL(fpc1020->vreg))
		rc = -ENODEV;
	else if (config == FPC_POWER_GPIO_1V8 &&
		 !of_property_read_bool(dev->of_node, "fpc,gpio_vdd1v8"))
		rc = -ENODEV;
	else
		fpc1020->power_cfg = config;
	mutex_unlock(&fpc1020->lock);

	dev_info(dev, "fpc set power_cfg: %d, rc: %d", config, rc);

	return rc ? rc : count;
}

static DEVICE_ATTR(power_cfg, S_IWUSR, NULL, power_cfg_set);

/**
 * sysfs node for controlling whether the driver is allowed
 * to wake up the platform on interrupt.
 */
static ssize_t wakeup_enable_set(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	ssize_t ret = count;
	bool enable;
	int rc;

	if (sysfs_streq(buf, "enable"))
		enable = true;
	else if (sysfs_streq(buf, "disable"))
		enable = false;
	else
		return -EINVAL;
	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing)
		ret = -ENODEV;
	else {
		rc = fpc_irq_wake_locked(fpc1020, enable && fpc1020->prepared);
		if (rc)
			ret = rc;
		else
			atomic_set(&fpc1020->wakeup_enabled, enable);
	}
	mutex_unlock(&fpc1020->lock);

	return ret;
}

static DEVICE_ATTR(wakeup_enable, S_IWUSR, NULL, wakeup_enable_set);

/**
 * sysfs node for controlling the wakelock.
 */
static ssize_t handle_wakelock_cmd(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	ssize_t ret = count;
	int received;

	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing) {
		ret = -ENODEV;
		goto out;
	}
	received = atomic_read(&fpc1020->nbr_irqs_received);
	{
		unsigned long flags;
		if (sysfs_streq(buf, RELEASE_WAKELOCK_W_V)) {
			spin_lock_irqsave(&fpc1020->ttw_lock, flags);
			received = atomic_read(&fpc1020->nbr_irqs_received);
			if (fpc1020->nbr_irqs_received_counter_start == received)
				__pm_relax(fpc1020->ttw_wl);
			else
				dev_dbg(dev, "Ignore releasing of wakelock %d != %d",
					fpc1020->nbr_irqs_received_counter_start, received);
			spin_unlock_irqrestore(&fpc1020->ttw_lock, flags);
		} else if (sysfs_streq(buf, RELEASE_WAKELOCK)) {
			spin_lock_irqsave(&fpc1020->ttw_lock, flags);
			__pm_relax(fpc1020->ttw_wl);
			spin_unlock_irqrestore(&fpc1020->ttw_lock, flags);
		} else if (sysfs_streq(buf, START_IRQS_RECEIVED_CNT)) {
			fpc1020->nbr_irqs_received_counter_start = received;
		} else {
			ret = -EINVAL;
		}
	}
out:
	mutex_unlock(&fpc1020->lock);

	return ret;
}

static DEVICE_ATTR(handle_wakelock, S_IWUSR, NULL, handle_wakelock_cmd);

/**
 * sysf node to check the interrupt status of the sensor, the interrupt
 * handler should perform sysf_notify to allow userland to poll the node.
 */
static ssize_t irq_get(struct device *dev, struct device_attribute *attr,
		       char *buf)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	int irq;

	mutex_lock(&fpc1020->lock);
	irq = fpc1020->removing || !fpc1020->gpios_requested ? -ENODEV :
		gpio_get_value(fpc1020->irq_gpio);
	mutex_unlock(&fpc1020->lock);
	if (irq < 0)
		return irq;
	return scnprintf(buf, PAGE_SIZE, "%i\n", irq);
}

/**
 * writing to the irq node will just drop a printk message
 * and return success, used for latency measurement.
 */
static ssize_t irq_ack(struct device *dev, struct device_attribute *attr,
		       const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	dev_dbg(fpc1020->dev, "%s\n", __func__);

	return count;
}

static DEVICE_ATTR(irq, S_IRUSR | S_IWUSR, irq_get, irq_ack);

static ssize_t fingerdown_wait_set(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	dev_info(fpc1020->dev, "%s -> %s\n", __func__, buf);
	if (READ_ONCE(fpc1020->removing))
		return -ENODEV;
	if (sysfs_streq(buf, "enable") && READ_ONCE(fpc1020->prepared))
		WRITE_ONCE(fpc1020->wait_finger_down, true);
	else if (sysfs_streq(buf, "disable") && READ_ONCE(fpc1020->prepared))
		WRITE_ONCE(fpc1020->wait_finger_down, false);
	else
		return -EINVAL;

	return count;
}

static DEVICE_ATTR(fingerdown_wait, S_IWUSR, NULL, fingerdown_wait_set);

static ssize_t vendor_update(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	//int rc;
	//rc = add_hw_component_info(HWMON_CONPONENT_NAME, "ic_vendor", (char *)buf);
	//rc = add_hw_component_info(HWMON_CONPONENT_NAME, "reserve", "0xFFFF");
	return count;
}

static DEVICE_ATTR(vendor, S_IWUSR, NULL, vendor_update);

static ssize_t irq_enable_set(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	int rc = 0;
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	bool enable;

	if (sysfs_streq(buf, "1"))
		enable = true;
	else if (sysfs_streq(buf, "0"))
		enable = false;
	else
		return -EINVAL;
	mutex_lock(&fpc1020->lock);
	if (fpc1020->removing || !fpc1020->irq_requested)
		rc = -ENODEV;
	else if (enable != fpc1020->irq_enabled) {
		if (enable)
			enable_irq(fpc1020->irq);
		else
			disable_irq_nosync(fpc1020->irq);
		fpc1020->irq_enabled = enable;
	}
	mutex_unlock(&fpc1020->lock);

	return rc ? rc : count;
}

static DEVICE_ATTR(irq_enable, S_IWUSR | S_IRUSR | S_IRGRP | S_IWGRP, NULL,
		   irq_enable_set);

static struct attribute *fpc1020_attributes[] = {
	&dev_attr_screen.attr,
	&dev_attr_power_ctrl.attr,
	&dev_attr_request_vreg.attr,
	&dev_attr_pinctl_set.attr,
	&dev_attr_device_prepare.attr,
	&dev_attr_power_cfg.attr,
	&dev_attr_regulator_enable.attr,
	&dev_attr_hw_reset.attr,
	&dev_attr_wakeup_enable.attr,
	&dev_attr_handle_wakelock.attr,
	&dev_attr_clk_enable.attr,
	&dev_attr_irq_enable.attr,
	&dev_attr_irq.attr,
	&dev_attr_vendor.attr,
	&dev_attr_fingerdown_wait.attr,
	NULL
};

static const struct attribute_group attribute_group = {
	.attrs = fpc1020_attributes,
};

static irqreturn_t fpc1020_irq_handler(int irq, void *handle)
{
	struct fpc1020_data *fpc1020 = handle;

	dev_dbg(fpc1020->dev, "%s\n", __func__);
	if (READ_ONCE(fpc1020->removing))
		return IRQ_HANDLED;
	if (atomic_read(&fpc1020->wakeup_enabled)) {
		unsigned long flags;
		spin_lock_irqsave(&fpc1020->ttw_lock, flags);
		atomic_inc(&fpc1020->nbr_irqs_received);
		__pm_wakeup_event(fpc1020->ttw_wl, FPC_TTW_HOLD_TIME);
		spin_unlock_irqrestore(&fpc1020->ttw_lock, flags);
	}

	sysfs_notify(&fpc1020->dev->kobj, NULL, dev_attr_irq.attr.name);
	if (READ_ONCE(fpc1020->wait_finger_down) && READ_ONCE(fpc1020->fb_black) &&
	    READ_ONCE(fpc1020->prepared)) {
		pr_info("%s enter fingerdown & fb_black then schedule_work\n",
			__func__);
		WRITE_ONCE(fpc1020->wait_finger_down, false);
	}

	return IRQ_HANDLED;
}

static int fpc1020_request_named_gpio(struct fpc1020_data *fpc1020,
				      const char *label, int *gpio)
{
	int rc, pin;
	struct device *dev = fpc1020->dev;
	struct device_node *np = dev->of_node;

	dev_dbg(dev, "fpc %s --->: enter!\n", __func__);

	*gpio = FPC_GPIO_NO_DEFAULT;
	pin = of_get_named_gpio(np, label, 0);

	if (pin < 0) {
		dev_err(dev, "failed to get '%s'\n", label);
		return pin;
	}
	if (!gpio_is_valid(pin))
		return -EINVAL;
	rc = gpio_request(pin, label);
	if (rc)
		return rc;
	*gpio = pin;

	dev_dbg(dev, "fpc %s <--- %s at %d\n", __func__, label, *gpio);

	return 0;
}

#ifndef FPC_DRM_INTERFACE_WA
static int fpc_check_panel(struct fpc1020_data *fpc1020, struct device_node *np)
{
	int i;
	int count;
	struct device_node *node;
	struct drm_panel *panel;
	int error = -ENODEV;

	if (!np) {
		pr_err("device is null,failed to find active panel\n");
		return -ENODEV;
	}
	count = of_count_phandle_with_args(np, "panel", NULL);
	pr_info("%s:of_count_phandle_with_args:count=%d\n", __func__, count);
	if (count <= 0)
		return -ENODEV;
	for (i = 0; i < count; i++) {
		node = of_parse_phandle(np, "panel", i);
		if (!node)
			continue;
		panel = of_drm_find_panel(node);
		of_node_put(node);
		if (!IS_ERR(panel)) {
			fpc1020->active_panel = panel;
			pr_info("%s:active_panel = panel\n", __func__);
			return 0;
		} else {
			fpc1020->active_panel = NULL;
			if (PTR_ERR(panel) == -EPROBE_DEFER || error != -EPROBE_DEFER)
				error = PTR_ERR(panel);
			pr_debug("%s:active_panel = NULL\n", __func__);
		}
	}
	return error;
}

static void fpc_screen_state_for_fingerprint_callback(
	enum panel_event_notifier_tag notifier_tag,
	struct panel_event_notification *notification, void *client_data)
{
	struct fpc1020_data *fpc1020 = client_data;
	if (!fpc1020)
		return;

	if (!notification) {
		pr_err("%s:Invalid notification\n", __func__);
		return;
	}

	if (notification->notif_data.early_trigger || READ_ONCE(fpc1020->removing)) {
		return;
	}
	if (notifier_tag == PANEL_EVENT_NOTIFICATION_PRIMARY) {
		switch (notification->notif_type) {
		case DRM_PANEL_EVENT_UNBLANK:
			pr_info("%s:DRM_PANEL_EVENT_UNBLANK\n", __func__);
			mutex_lock(&fpc1020->fb_lock);
			WRITE_ONCE(fpc1020->fb_black, false);
			mutex_unlock(&fpc1020->fb_lock);
			pr_info("%s:exit\n", __func__);
			break;
		case DRM_PANEL_EVENT_BLANK:
		case DRM_PANEL_EVENT_BLANK_LP:
			pr_info("%s:DRM_PANEL_EVENT_BLANK\n", __func__);
			mutex_lock(&fpc1020->fb_lock);
			WRITE_ONCE(fpc1020->fb_black, true);
			mutex_unlock(&fpc1020->fb_lock);
			sysfs_notify(&fpc1020->dev->kobj, NULL,
				     dev_attr_screen.attr.name);
			pr_info("%s:exit\n", __func__);
			break;
		default:
			break;
		}
	}
}

static void fpc_register_panel_notifier_work(struct work_struct *work)
{
	struct fpc1020_data *fpc1020 =
		container_of(work, struct fpc1020_data, screen_state_dw.work);
	int error;
	void *cookie;
	struct device_node *node;

	if (READ_ONCE(fpc1020->removing) || fpc1020->panel_cookie)
		return;
	node = of_find_node_by_name(NULL, "fingerprint-screen");
	if (!node) {
		pr_err("%s ERROR: Cannot find node with panel!", __func__);
		return;
	}

	error = fpc_check_panel(fpc1020, node);
	of_node_put(node);
	if (error) {
		if (error == -EPROBE_DEFER && fpc1020->panel_retries++ < 5 &&
		    !READ_ONCE(fpc1020->removing)) {
			queue_delayed_work(fpc1020->screen_state_wq,
					   &fpc1020->screen_state_dw, 5 * HZ);
		} else
			dev_err(fpc1020->dev, "panel lookup failed: %d\n", error);
		return;
	}
	cookie = panel_event_notifier_register(PANEL_EVENT_NOTIFICATION_PRIMARY,
			PANEL_EVENT_NOTIFIER_CLIENT_FINGERPRINT, fpc1020->active_panel,
			fpc_screen_state_for_fingerprint_callback, fpc1020);
	if (IS_ERR(cookie)) {
		dev_err(fpc1020->dev, "panel notifier registration failed: %ld\n", PTR_ERR(cookie));
		return;
	}
	if (READ_ONCE(fpc1020->removing)) {
		panel_event_notifier_unregister_sync(cookie);
		return;
	}
	fpc1020->panel_cookie = cookie;
}
#endif

static int fpc_quiesce(struct fpc1020_data *fpc1020)
{
	int rc, first = 0;

	mutex_lock(&fpc1020->lock);
	WRITE_ONCE(fpc1020->removing, true);
	mutex_unlock(&fpc1020->lock);
	/* Drain sysfs operations before freeing any resources they can address. */
	if (fpc1020->sysfs_ready) {
		sysfs_remove_group(&fpc1020->dev->kobj, &attribute_group);
		fpc1020->sysfs_ready = false;
	}
#ifndef FPC_DRM_INTERFACE_WA
	if (fpc1020->screen_state_wq) {
		cancel_delayed_work_sync(&fpc1020->screen_state_dw);
		destroy_workqueue(fpc1020->screen_state_wq);
		fpc1020->screen_state_wq = NULL;
	}
	if (fpc1020->panel_cookie) {
		/* Do not hold power/fb locks while waiting on in-flight callbacks. */
		panel_event_notifier_unregister_sync(fpc1020->panel_cookie);
		fpc1020->panel_cookie = NULL;
	}
	fpc1020->active_panel = NULL;
#endif
	mutex_lock(&fpc1020->lock);
	if (fpc1020->prepared || fpc1020->power_enabled || fpc1020->vreg_load_set) {
		rc = fpc_power_off_locked(fpc1020);
		if (rc) {
			dev_err(fpc1020->dev, "fingerprint power shutdown failed: %d\n", rc);
			first = rc;
		}
	}
	rc = fpc_release_gpios_locked(fpc1020);
	if (rc) {
		if (!first)
			first = rc;
		/* Removal cannot fail; mask and drain the handler before devres. */
		if (fpc1020->irq_requested) {
			if (fpc1020->irq_enabled) {
				disable_irq_nosync(fpc1020->irq);
				fpc1020->irq_enabled = false;
			}
			synchronize_irq(fpc1020->irq);
		}
	}
	mutex_unlock(&fpc1020->lock);
	if (fpc1020->ttw_wl) {
		wakeup_source_unregister(fpc1020->ttw_wl);
		fpc1020->ttw_wl = NULL;
	}
	return first;
}

static int fpc1020_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	int rc = 0;
	size_t i;

	struct device_node *np = dev->of_node;
	struct fpc1020_data *fpc1020 =
		devm_kzalloc(dev, sizeof(*fpc1020), GFP_KERNEL);

	dev_info(dev, "fpc %s --->: enter! \n", __func__);

	if (!fpc1020) {
		dev_err(dev,
			"failed to allocate memory for struct fpc1020_data\n");
		rc = -ENOMEM;
		return rc;
	}

	fpc1020->dev = dev;
	platform_set_drvdata(pdev, fpc1020);
	mutex_init(&fpc1020->lock);
	mutex_init(&fpc1020->fb_lock);
	reset_gpio_res(fpc1020);

	if (!np) {
		dev_err(dev, "no of node found\n");
		rc = -EINVAL;
		goto fail;
	}

	fpc1020->fingerprint_pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(fpc1020->fingerprint_pinctrl)) {
		rc = PTR_ERR(fpc1020->fingerprint_pinctrl);
		goto fail;
	}

	for (i = 0; i < ARRAY_SIZE(fpc1020->pinctrl_state); i++) {
		const char *n = pctl_names[i];
		struct pinctrl_state *state =
			pinctrl_lookup_state(fpc1020->fingerprint_pinctrl, n);
		if (IS_ERR(state)) {
			dev_err(dev, "cannot find '%s'\n", n);
			rc = PTR_ERR(state);
			goto fail;
		}
		dev_info(dev, "found pin control %s\n", n);
		fpc1020->pinctrl_state[i] = state;
	}
	/* Resolve the electrical binding without turning the sensor on. */
	if (of_property_read_bool(np, "fp_vdd_vreg-supply")) {
		fpc1020->vreg = devm_regulator_get_optional(dev, "fp_vdd_vreg");
		if (IS_ERR(fpc1020->vreg)) {
			rc = PTR_ERR(fpc1020->vreg);
			goto fail;
		}
		fpc1020->power_cfg = FPC_POWER_REGULATOR_3V3;
	} else if (of_property_read_bool(np, "fpc,gpio_vdd1v8")) {
		fpc1020->power_cfg = FPC_POWER_GPIO_1V8;
	} else {
		rc = -ENODEV;
		goto fail;
	}

	atomic_set(&fpc1020->wakeup_enabled, 1);
	atomic_set(&fpc1020->nbr_irqs_received, 0);

	fpc1020->irqf = IRQF_TRIGGER_RISING | IRQF_ONESHOT;
	fpc1020->irq_requested = false;
	fpc1020->gpios_requested = false;
	rc = device_init_wakeup(dev, 1);
	if (rc)
		goto fail;

	spin_lock_init(&fpc1020->ttw_lock);
	fpc1020->ttw_wl = wakeup_source_register(dev, "fpc_ttw_wl");
	if (!fpc1020->ttw_wl) {
		rc = -ENOMEM;
		goto fail;
	}
#ifndef FPC_DRM_INTERFACE_WA
	INIT_DELAYED_WORK(&fpc1020->screen_state_dw, fpc_register_panel_notifier_work);
	fpc1020->screen_state_wq = create_singlethread_workqueue("fpc_screen_state_wq");
	if (!fpc1020->screen_state_wq) {
		rc = -ENOMEM;
		goto fail;
	}
#endif

	rc = sysfs_create_group(&dev->kobj, &attribute_group);
	if (rc) {
		dev_err(dev, "fpc could not create sysfs\n");
		goto fail;
	}
	fpc1020->sysfs_ready = true;

	if (of_property_read_bool(dev->of_node, "fpc,enable-on-boot")) {
		dev_info(dev, "Enabling hardware\n");
		rc = request_vreg_gpio(fpc1020, true);
		if (rc)
			goto fail;
		rc = device_prepare(fpc1020, true);
		if (rc)
			goto fail;
	}

	dev_info(dev, "%s: ok\n", __func__);
#ifndef FPC_DRM_INTERFACE_WA
	queue_delayed_work(fpc1020->screen_state_wq, &fpc1020->screen_state_dw, 5 * HZ);
#endif
	return 0;
fail:
	{
		int cleanup = fpc_quiesce(fpc1020);

		if (cleanup)
			dev_err(dev, "probe resource unwind failed: %d\n", cleanup);
	}
	device_init_wakeup(dev, 0);
	platform_set_drvdata(pdev, NULL);
	mutex_destroy(&fpc1020->lock);
	mutex_destroy(&fpc1020->fb_lock);
	return rc;
}

static int fpc1020_remove(struct platform_device *pdev)
{
	struct fpc1020_data *fpc1020 = platform_get_drvdata(pdev);
	int rc;

	if (!fpc1020)
		return 0;
	rc = fpc_quiesce(fpc1020);
	device_init_wakeup(&pdev->dev, 0);
	platform_set_drvdata(pdev, NULL);
	mutex_destroy(&fpc1020->lock);
	mutex_destroy(&fpc1020->fb_lock);
	dev_info(&pdev->dev, "%s\n", __func__);

	return rc;
}

static void fpc1020_shutdown(struct platform_device *pdev)
{
	struct fpc1020_data *fpc1020 = platform_get_drvdata(pdev);

	if (fpc1020) {
		int rc = fpc_quiesce(fpc1020);

		if (rc)
			dev_err(&pdev->dev, "shutdown resource cleanup failed: %d\n", rc);
	}
}

static const struct of_device_id fpc1020_of_match[] = {
	{
		.compatible = "fpc,fpc1020",
	},
	{},
};
MODULE_DEVICE_TABLE(of, fpc1020_of_match);

static struct platform_driver fpc1020_driver = {
	.driver = {
		   .name = "fpc1020",
		   .owner = THIS_MODULE,
		   .of_match_table = fpc1020_of_match,
		   },
	.probe = fpc1020_probe,
	.remove = fpc1020_remove,
	.shutdown = fpc1020_shutdown,
};

static int __init fpc1020_init(void)
{
	int rc;

	rc = platform_driver_register(&fpc1020_driver);
	if (!rc)
		pr_info("%s OK\n", __func__);
	else
		pr_err("%s %d\n", __func__, rc);

	return rc;
}

static void __exit fpc1020_exit(void)
{
	pr_info("%s\n", __func__);
	platform_driver_unregister(&fpc1020_driver);
}

module_init(fpc1020_init);
module_exit(fpc1020_exit);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Aleksej Makarov");
MODULE_AUTHOR("Henrik Tillman <henrik.tillman@fingerprints.com>");
MODULE_DESCRIPTION("FPC1020 Fingerprint sensor device driver.");
