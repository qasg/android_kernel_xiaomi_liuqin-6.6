/** ***************************************************************************
 * @file nano_macro.h
 *
 * Linux 6.6 port of Xiaomi Pad 6 Pro (liuqin/M81) Nanosic WN8030 keyboard driver
 * Original 5.10 driver: Copyright (C) 2010, Nanosic, Inc. (bin.yuan@nanosic.com)
 */
#ifndef _NANO_MACRO_H_
#define _NANO_MACRO_H_

#include <linux/device.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/timer.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/atomic.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>

/* SDK version */
#define DRV_VERSION  "1.3.3-6.6"
#define DRV_TOKEN    "nanodev"

#define DEBUG_LEVEL             (7)
#define INFO_LEVEL              (5)
#define ERROR_LEVEL             (3)
#define ALERT_LEVEL             (1)

/* Default I2C bus/addr & packet geometry */
#define I2C_BUS_ID              (2)
#define I2C_SLAVE_ADDR          (0x4c)
#define I2C_DATA_LENGTH_WRITE   (66)
#define I2C_DATA_LENGTH_READ    (68)
#define I2C_GPIO_IRQNO          (60)

#define FIELD_HOST              (0x80)
#define FIELD_803X              (0x18)
#define FIELD_176X              (0x38)

/* Virtual HID device descriptor */
struct nano_input_create_dev {
	__u8 name[128];
	__u8 phys[64];
	__u8 uniq[64];
	__u8 *rd_data;
	__u16 rd_size;
	__u16 bus;
	__u32 vendor;
	__u32 product;
	__u32 version;
	__u32 country;
} __attribute__((__packed__));

typedef int (*handler_expired)(void);
typedef int (*handler_workqueue)(void *data);

struct nano_worker_client {
	struct work_struct worker;
	struct workqueue_struct *worker_queue;
	struct delayed_work worker_delay;
	handler_workqueue worker_func;
	void *worker_data;
	atomic_t schedule_count;
	atomic_t schedule_delay_count;
};

struct nano_i2c_client {
	handler_workqueue func;
	atomic_t i2c_read_count;
	atomic_t i2c_error_count;
	int i2c_bus_id;
	int i2c_slave_addr;
	int irqno;
	u32 irqflags;
	struct i2c_adapter *adapter;
	struct nano_worker_client *worker;
	struct mutex read_mutex;
	struct mutex write_mutex;
	struct device *dev;
	struct input_dev *input_dev;
	spinlock_t input_report_lock;
};

typedef enum {
	EM_PACKET_KEYBOARD = 0,
	EM_PACKET_CONSUMER,
	EM_PACKET_MOUSE,
	EM_PACKET_TOUCH,
	EM_PACKET_VENDOR,
	EM_PACKET_UNKOWN,
} EM_PacketType;

typedef enum {
	SCREEN_OFF = 0,
	SCREEN_ON = 1,
} Screen_StatusType;

#define SCREEN_DATA_LENGTH   (9)
#define SCREEN_STATUS_OFFSET (8)

#define DEBUG

#undef errprint
#undef errmsg
#define errprint(__format_and_args...) \
	pr_err(DRV_TOKEN ": ERROR: " __format_and_args)
#define errmsg(__msg...) errprint(__msg)

extern int debuglevel;

#undef dbgprint
#undef dbgmsg
#define dbgprint(__level, __format, __args...)                       \
do {                                                                 \
	if ((int)debuglevel >= (int)(__level)) {                     \
		if ((int)(__level) <= ALERT_LEVEL)                   \
			pr_info(DRV_TOKEN ": " __format, ##__args);  \
		else if ((int)(__level) <= ERROR_LEVEL)              \
			pr_err(DRV_TOKEN ": " __format, ##__args);   \
		else if ((int)(__level) <= INFO_LEVEL)               \
			pr_info(DRV_TOKEN ": " __format, ##__args);  \
		else                                                 \
			pr_debug(DRV_TOKEN ": " __format, ##__args); \
	}                                                            \
} while (0)

#ifdef DEBUG
#define dbgmsg(__level, __msg...) dbgprint(__level, __msg)
#else
#define dbgmsg(__level, __msg...)
#endif

extern struct nano_i2c_client *gI2c_client;

static inline void rawdata_show(const char *descp, const char *buf, size_t size)
{
	size_t i, n;
	int pos = 0;
	char display[128];

	if (!descp || !buf || debuglevel < INFO_LEVEL)
		return;

	n = size > 15 ? 15 : size;
	pos += scnprintf(display + pos, sizeof(display) - pos, "[[[");
	for (i = 0; i < n && pos < (int)sizeof(display) - 4; i++)
		pos += scnprintf(display + pos, sizeof(display) - pos,
				 "%02X", (unsigned char)buf[i]);
	scnprintf(display + pos, sizeof(display) - pos, "]]]");

	dbgprint(INFO_LEVEL, "%s -> %s\n", descp, display);
}

extern int  Nanosic_chardev_register(void);
extern void Nanosic_chardev_release(void);
extern int  Nanosic_chardev_client_write(const char *data, size_t datalen);
extern int  Nanosic_chardev_client_notify_close(void);
extern void Nanosic_timer_register(struct nano_i2c_client *i2c_client);
extern void Nanosic_timer_release(void);
extern void Nanosic_sysfs_create(struct device *dev);
extern void Nanosic_sysfs_release(struct device *dev);
extern struct nano_worker_client *
            Nanosic_workQueue_register(struct nano_i2c_client *i2c_client);
extern void Nanosic_workQueue_release(struct nano_worker_client *worker_client);
extern void Nanosic_workQueue_schedule(struct nano_worker_client *worker_client);
extern int  Nanosic_i2c_read(struct nano_i2c_client *i2c_client, void *buf, size_t len);
extern int  Nanosic_i2c_write(struct nano_i2c_client *i2c_client, const void *buf, size_t len);
extern int  Nanosic_i2c_parse(char *data, size_t datalen);
extern int  Nanosic_i2c_read_handler(void *data);
extern struct nano_i2c_client *
            Nanosic_i2c_register(int irq_gpio, u32 irq_flags,
				 struct i2c_adapter *adapter, int i2c_slave_addr);
extern void Nanosic_i2c_release(struct nano_i2c_client *i2c_client);
extern int  Nanosic_i2c_read_version(struct i2c_client *client);
extern irqreturn_t Nanosic_i2c_irq(int irq, void *dev_id);
extern int  Nanosic_input_register(void);
extern int  Nanosic_input_release(void);
extern int  Nanosic_input_write(EM_PacketType type, void *buf, size_t len);
extern int  Nanosic_GPIO_recovery(struct nano_i2c_client *client, const char *data, int datalen);
extern int  Nanosic_GPIO_register(int vdd_pin, int reset_pin, int status_pin,
				  int irq_pin, int sleep_pin);
extern int  Nanosic_Hall_notify(int hall_n_pin, int hall_s_pin);
extern int  Nanosic_RequestGensor_notify(void);
extern void Nanosic_GPIO_release(void);
extern void Nanosic_GPIO_sleep(bool sleep);
extern int  Nanosic_GPIO_irqget(void);
extern void Nanosic_GPIO_reset(void);
extern void Nanosic_GPIO_set(int gpio_pin, bool gpio_level);
extern void Nanosic_cache_expire(struct timer_list *t);
extern int  Nanosic_cache_insert(EM_PacketType type, const void *data, size_t datalen);
extern int  Nanosic_cache_init(void);
extern int  Nanosic_cache_release(void);
extern int  Nanosic_cache_put(void);
extern void Nanosic_PM_init(void);
extern void Nanosic_PM_free(void);
extern void Nanosic_PM_try_wakeup(void);
extern void Nanosic_PM_sleep(void);
extern bool Nanosic_keyboard_docked(void);
extern bool g_recovery_active;

extern char gVers803x[21];
extern char gVers176x[21];
extern short gHallStatus;
extern bool g_panel_status;
extern int gpio_hall_n_pin;
extern int gpio_hall_s_pin;
extern int g_wakeup_irqno;

#define STREAM_TO_UINT8(u8, p)   do { (u8) = (unsigned char)(*(p)); (p) += 1; } while (0)
#define STREAM_TO_UINT16(u16, p) do { (u16) = ((unsigned short)(unsigned char)(*(p)) + (((unsigned short)(unsigned char)(*((p) + 1))) << 8)); (p) += 2; } while (0)

#endif /* _NANO_MACRO_H_ */
