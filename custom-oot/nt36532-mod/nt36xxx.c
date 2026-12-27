/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 *
 * $Revision: 102158 $
 * $Date: 2022-07-07 11:10:06 +0800 (週四, 07 七月 2022) $
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/gpio.h>
#include <linux/proc_fs.h>
#include <linux/input/mt.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/jiffies.h>

/* LIUQIN: 6.6 dropped of_get_named_gpio_flags(); keep the DT flag cell. */
static int nvt_get_named_gpio_flags(const struct device_node *np,
				    const char *name, int index, u32 *flags)
{
	int gpio = of_get_named_gpio(np, name, index);

	if (gpio >= 0 && flags && of_property_read_u32_index(np, name, 2, flags))
		*flags = 0;
	return gpio;
}
#include <drm/drm_panel.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <linux/of_irq.h>
#include <uapi/linux/sched/types.h>
#include "nt36xxx.h"
#include "../xiaomi/xiaomi_touch.h"
#include "nt36xxx_liuqin.h"

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER)) && defined(NVT_USE_DRM_PANEL_NOTIFIER)
#include <drm/drm_panel.h>
#include <drm/drm_notifier_mi.h>
#elif defined(CONFIG_DRM_MSM) && defined(NVT_USE_MSM_DRM_NOTIFIER)
#include <linux/msm_drm_notify.h>
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
#include <linux/notifier.h>
#include <linux/fb.h>
#elif defined(CONFIG_HAS_EARLYSUSPEND)
#include <linux/earlysuspend.h>
#endif

#if NVT_TOUCH_ESD_PROTECT
#include <linux/jiffies.h>
#endif /* #if NVT_TOUCH_ESD_PROTECT */

#if NVT_TOUCH_ESD_PROTECT
static struct delayed_work nvt_esd_check_work;
static struct workqueue_struct *nvt_esd_check_wq;
static unsigned long irq_timer = 0;
uint8_t esd_check = false;
uint8_t esd_retry = 0;
#endif /* #if NVT_TOUCH_ESD_PROTECT */

#if defined(NVT_PEN_CONNECT_STRATEGY)
extern int pen_charge_state_notifier_register_client(struct notifier_block *nb);
extern int pen_charge_state_notifier_unregister_client(struct notifier_block *nb);
#endif /* NVT_PEN_CONNECT_STRATEGY */

#if NVT_TOUCH_EXT_PROC
extern int32_t nvt_extra_proc_init(void);
extern void nvt_extra_proc_deinit(void);
#endif

#if NVT_TOUCH_MP
extern int32_t nvt_mp_proc_init(void);
extern void nvt_mp_proc_deinit(void);
#endif

#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
#define TOUCH_MAJOR_MAX_VALUE 255
#endif

static void nvt_dt2w_enter_cb(void)
{
	int pg_rc, wr_rc;
	u8 buf[4] = {0};
	u8 ack[2] = {EVENT_MAP_HOST_CMD, 0xFF};

	if (!ts || READ_ONCE(ts->stopping) || !READ_ONCE(ts->db_wakeup) || !READ_ONCE(ts->firmware_loaded))
		return;
	mutex_lock(&ts->lock);
	pg_rc = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = 0x13;
	wr_rc = CTP_SPI_WRITE(ts->client, buf, 2);
	msleep(20);
	CTP_SPI_READ(ts->client, ack, 2);
	pr_info("NVT-ts: dt2w mid-off 0x13 (after 28, before 10): pg_rc=%d wr_rc=%d ack=0x%02x db=0x%02x\n",
		pg_rc, wr_rc, ack[1], ts->db_wakeup);
	mutex_unlock(&ts->lock);
}

static int32_t __maybe_unused nvt_ts_suspend(struct device *dev);
static int32_t __maybe_unused nvt_ts_resume(struct device *dev);
struct nvt_ts_data *ts;

/* LIUQIN: panel event notifier (firmware must be re-downloaded after the
 * display panel resets the controller, and the panel event is the only
 * reliable "panel is on" indication we have on 6.6).
 */
static struct drm_panel *nvt_active_panel;
static void *nvt_panel_cookie;
static struct delayed_work nvt_panel_register_work;
static struct delayed_work nvt_panel_on_work;
static struct work_struct nvt_panel_off_work;
static struct delayed_work nvt_reinit_work;
static int nvt_panel_register_retries;

#if BOOT_UPDATE_FIRMWARE
static struct workqueue_struct *nvt_fwu_wq;
extern void Boot_Update_Firmware(struct work_struct *work);
#endif

static struct workqueue_struct *nvt_lockdown_wq;

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
static struct drm_panel *active_panel;
static int nvt_drm_panel_notifier_callback(struct notifier_block *self, unsigned long event, void *data);
#elif defined(_MSM_DRM_NOTIFY_H_)
static int nvt_drm_notifier_callback(struct notifier_block *self, unsigned long event, void *data);
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
static int nvt_fb_notifier_callback(struct notifier_block *self, unsigned long event, void *data);
#elif defined(CONFIG_HAS_EARLYSUSPEND)
static void nvt_ts_early_suspend(struct early_suspend *h);
static void nvt_ts_late_resume(struct early_suspend *h);
#endif
static void release_touch_event(void);
static void release_pen_event(void);
static int nvt_switch_pen_locked(void);

static void nvt_mask_irq_nosync(void)
{
	if (ts && xchg(&ts->irq_enabled, false)) {
		disable_irq_nosync(ts->client->irq);
	}
}

/* LIUQIN: optional vendor power/display hooks are not present on this base. */
extern void dsi_panel_doubleclick_enable(bool on);
extern void dsi_panel_register_dt2w_cb(void (*cb)(void));
static void nvt_dt2w_enter_cb(void);
static bool nvt_irq_wake_armed;
static bool nvt_pm_irq_wake_armed;
static inline void touch_irq_boost(void) { }
static inline void lpm_disable_for_dev(bool on, char event_dev) { }

uint32_t ENG_RST_ADDR  = 0x7FFF80;
uint32_t SPI_RD_FAST_ADDR = 0;	//read from dtsi

#if TOUCH_KEY_NUM > 0
const uint16_t touch_key_array[TOUCH_KEY_NUM] = {
	KEY_BACK,
	KEY_HOME,
	KEY_MENU
};
#endif

#if WAKEUP_GESTURE
const uint16_t gesture_key_array[] = {
	KEY_POWER,  //GESTURE_WORD_C
	KEY_POWER,  //GESTURE_WORD_W
	KEY_POWER,  //GESTURE_WORD_V
	KEY_WAKEUP,  //GESTURE_DOUBLE_CLICK
	KEY_POWER,  //GESTURE_WORD_Z
	KEY_POWER,  //GESTURE_WORD_M
	KEY_POWER,  //GESTURE_WORD_O
	KEY_POWER,  //GESTURE_WORD_e
	KEY_POWER,  //GESTURE_WORD_S
	KEY_POWER,  //GESTURE_SLIDE_UP
	KEY_POWER,  //GESTURE_SLIDE_DOWN
	KEY_POWER,  //GESTURE_SLIDE_LEFT
	KEY_POWER,  //GESTURE_SLIDE_RIGHT
	KEY_WAKEUP,  //GESTURE_PEN_ONE_CLICK
};
#endif

#ifdef CONFIG_MTK_SPI
const struct mt_chip_conf spi_ctrdata = {
	.setuptime = 25,
	.holdtime = 25,
	.high_time = 5,	/* 10MHz (SPI_SPEED=100M / (high_time+low_time(10ns)))*/
	.low_time = 5,
	.cs_idletime = 2,
	.ulthgh_thrsh = 0,
	.cpol = 0,
	.cpha = 0,
	.rx_mlsb = 1,
	.tx_mlsb = 1,
	.tx_endian = 0,
	.rx_endian = 0,
	.com_mod = DMA_TRANSFER,
	.pause = 0,
	.finish_intr = 1,
	.deassert = 0,
	.ulthigh = 0,
	.tckdly = 0,
};
#endif

#ifdef CONFIG_SPI_MT65XX
const struct mtk_chip_config spi_ctrdata = {
    .rx_mlsb = 1,
    .tx_mlsb = 1,
    .cs_pol = 0,
};
#endif

static uint8_t bTouchIsAwake = 0;

/*******************************************************
Description:
	Novatek touchscreen irq enable/disable function.

return:
	n.a.
*******************************************************/
static void nvt_irq_enable(bool enable)
{
	struct irq_desc *desc;

	if (enable) {
		if (ts->stopping || (!ts->panel_on && !READ_ONCE(ts->db_wakeup)) || !ts->firmware_loaded)
			return;
		if (!xchg(&ts->irq_enabled, true)) {
			enable_irq(ts->client->irq);
		}
		if (READ_ONCE(ts->stopping) || (!READ_ONCE(ts->panel_on) && !READ_ONCE(ts->db_wakeup)))
			nvt_mask_irq_nosync();
	} else {
		if (xchg(&ts->irq_enabled, false)) {
			disable_irq(ts->client->irq);
		}
	}

	desc = irq_to_desc(ts->client->irq);
	if (desc)
		pr_debug("NVT-ts: enable=%d, depth=%d\n", enable, desc->depth);
}

/*******************************************************
Description:
	Novatek touchscreen spi read/write core function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static inline int32_t spi_read_write(struct spi_device *client, uint8_t *buf, size_t len , NVT_SPI_RW rw)
{
	struct spi_message m;
	struct spi_transfer t = {
		.len    = len,
	};

	memset(ts->xbuf, 0, len + DUMMY_BYTES);
	memcpy(ts->xbuf, buf, len);

	switch (rw) {
		case NVTREAD:
			t.tx_buf = ts->xbuf;
			t.rx_buf = ts->rbuf;
			t.len    = (len + DUMMY_BYTES);
			break;

		case NVTWRITE:
			t.tx_buf = ts->xbuf;
			break;
	}

	spi_message_init(&m);
	spi_message_add_tail(&t, &m);
	return spi_sync(client, &m);
}

/*******************************************************
Description:
	Novatek touchscreen spi read function.

return:
	Executive outcomes. 2---succeed. -5---I/O error
*******************************************************/
int32_t CTP_SPI_READ(struct spi_device *client, uint8_t *buf, uint16_t len)
{
	int32_t ret = -1;
	int32_t retries = 0;

	if (len < 2 || len + DUMMY_BYTES > NVT_READ_LEN)
		return -EINVAL;
	mutex_lock(&ts->xbuf_lock);

	buf[0] = SPI_READ_MASK(buf[0]);

	while (retries < 5) {
		ret = spi_read_write(client, buf, len, NVTREAD);
		if (ret == 0) break;
		retries++;
	}

	if (unlikely(retries == 5)) {
		NVT_ERR("read error, ret=%d\n", ret);
		ret = -EIO;
	} else {
		memcpy((buf+1), (ts->rbuf+2), (len-1));
	}

	mutex_unlock(&ts->xbuf_lock);

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen spi write function.

return:
	Executive outcomes. 1---succeed. -5---I/O error
*******************************************************/
int32_t CTP_SPI_WRITE(struct spi_device *client, uint8_t *buf, uint16_t len)
{
	int32_t ret = -1;
	int32_t retries = 0;

	if (!len || len + DUMMY_BYTES > NVT_XBUF_LEN)
		return -EINVAL;
	mutex_lock(&ts->xbuf_lock);

	buf[0] = SPI_WRITE_MASK(buf[0]);

	while (retries < 5) {
		ret = spi_read_write(client, buf, len, NVTWRITE);
		if (ret == 0)	break;
		retries++;
	}

	if (unlikely(retries == 5)) {
		NVT_ERR("error, ret=%d\n", ret);
		ret = -EIO;
	}

	mutex_unlock(&ts->xbuf_lock);

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen set index/page/addr address.

return:
	Executive outcomes. 0---succeed. -5---access fail.
*******************************************************/
int32_t nvt_set_page(uint32_t addr)
{
	uint8_t buf[4] = {0};

	buf[0] = 0xFF;	//set index/page/addr command
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;

	return CTP_SPI_WRITE(ts->client, buf, 3);
}

/*******************************************************
Description:
	Novatek touchscreen write data to specify address.

return:
	Executive outcomes. 0---succeed. -5---access fail.
*******************************************************/
int32_t nvt_write_addr(uint32_t addr, uint8_t data)
{
	int32_t ret = 0;
	uint8_t buf[4] = {0};

	//---set xdata index---
	buf[0] = 0xFF;	//set index/page/addr command
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;
	ret = CTP_SPI_WRITE(ts->client, buf, 3);
	if (ret) {
		NVT_ERR("set page 0x%06X failed, ret = %d\n", addr, ret);
		return ret;
	}

	//---write data to index---
	buf[0] = addr & (0x7F);
	buf[1] = data;
	ret = CTP_SPI_WRITE(ts->client, buf, 2);
	if (ret) {
		NVT_ERR("write data to 0x%06X failed, ret = %d\n", addr, ret);
		return ret;
	}

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen read value to specific register.

return:
	Executive outcomes. 0---succeed. -5---access fail.
*******************************************************/
int32_t nvt_read_reg(nvt_ts_reg_t reg, uint8_t *val)
{
	int32_t ret = 0;
	uint32_t addr = 0;
	uint8_t mask = 0;
	uint8_t shift = 0;
	uint8_t buf[8] = {0};
	uint8_t temp = 0;

	addr = reg.addr;
	mask = reg.mask;
	/* get shift */
	temp = reg.mask;
	shift = 0;
	while (1) {
		if ((temp >> shift) & 0x01)
			break;
		if (shift == 8) {
			NVT_ERR("mask all bits zero!\n");
			ret = -1;
			break;
		}
		shift++;
	}
	/* read the byte of the register is in */
	ret = nvt_set_page(addr);
	if (ret)
		return ret;
	buf[0] = addr & 0xFF;
	buf[1] = 0x00;
	ret = CTP_SPI_READ(ts->client, buf, 2);
	if (ret < 0) {
		NVT_ERR("CTP_SPI_READ failed!(%d)\n", ret);
		goto nvt_read_register_exit;
	}
	/* get register's value in its field of the byte */
	*val = (buf[1] & mask) >> shift;

nvt_read_register_exit:
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen clear status & enable fw crc function.

return:
	N/A.
*******************************************************/
int nvt_fw_crc_enable(void)
{
	uint8_t buf[8] = {0};
	int ret;

	//---set xdata index to EVENT BUF ADDR---
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret)
		return ret;

	//---clear fw reset status---
	buf[0] = EVENT_MAP_RESET_COMPLETE & (0x7F);
	buf[1] = 0x00;
	buf[2] = 0x00;
	buf[3] = 0x00;
	buf[4] = 0x00;
	buf[5] = 0x00;
	buf[6] = 0x00;
	ret = CTP_SPI_WRITE(ts->client, buf, 7);
	if (ret)
		return ret;

	//---enable fw crc---
	buf[0] = EVENT_MAP_HOST_CMD & (0x7F);
	buf[1] = 0xAE;	//enable fw crc command
	buf[2] = 0x00;
	return CTP_SPI_WRITE(ts->client, buf, 3);
}

/*******************************************************
Description:
	Novatek touchscreen set boot ready function.

return:
	N/A.
*******************************************************/
int nvt_boot_ready(void)
{
	int ret;

	//---write BOOT_RDY status cmds---
	ret = nvt_write_addr(ts->mmap->BOOT_RDY_ADDR, 1);
	if (ret)
		return ret;

	mdelay(5);

	if (ts->hw_crc == HWCRC_NOSUPPORT) {
		//---write BOOT_RDY status cmds---
		ret = nvt_write_addr(ts->mmap->BOOT_RDY_ADDR, 0);
		if (ret)
			return ret;

		//---write POR_CD cmds---
		return nvt_write_addr(ts->mmap->POR_CD_ADDR, 0xA0);
	}
	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen enable auto copy mode function.

return:
	N/A.
*******************************************************/
int nvt_tx_auto_copy_mode(void)
{
	if (ts->auto_copy == CHECK_SPI_DMA_TX_INFO) {
		//---write TX_AUTO_COPY_EN cmds---
		return nvt_write_addr(ts->mmap->TX_AUTO_COPY_EN, 0x69);
	} else if (ts->auto_copy == CHECK_TX_AUTO_COPY_EN) {
		//---write SPI_MST_AUTO_COPY cmds---
		return nvt_write_addr(ts->mmap->TX_AUTO_COPY_EN, 0x56);
	}
	return -EOPNOTSUPP;
}

/*******************************************************
Description:
	Novatek touchscreen check spi dma tx info function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_check_spi_dma_tx_info(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	int ret;
	const int32_t retry = 200;

	if (ts->mmap->SPI_DMA_TX_INFO == 0) {
		NVT_ERR("error, SPI_DMA_TX_INFO = 0\n");
		return -1;
	}

	for (i = 0; i < retry; i++) {
		//---set xdata index to SPI_DMA_TX_INFO---
		ret = nvt_set_page(ts->mmap->SPI_DMA_TX_INFO);
		if (ret)
			return ret;

		//---read spi dma status---
		buf[0] = ts->mmap->SPI_DMA_TX_INFO & 0x7F;
		buf[1] = 0xFF;
		ret = CTP_SPI_READ(ts->client, buf, 2);
		if (ret)
			return ret;

		if (buf[1] == 0x00)
			break;

		usleep_range(1000, 1000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen check tx auto copy state function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_check_tx_auto_copy(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	int ret;
	const int32_t retry = 200;

	if (ts->mmap->TX_AUTO_COPY_EN == 0) {
		NVT_ERR("error, TX_AUTO_COPY_EN = 0\n");
		return -1;
	}

	for (i = 0; i < retry; i++) {
		//---set xdata index to SPI_MST_AUTO_COPY---
		ret = nvt_set_page(ts->mmap->TX_AUTO_COPY_EN);
		if (ret)
			return ret;

		//---read auto copy status---
		buf[0] = ts->mmap->TX_AUTO_COPY_EN & 0x7F;
		buf[1] = 0xFF;
		ret = CTP_SPI_READ(ts->client, buf, 2);
		if (ret)
			return ret;

		if (buf[1] == 0x00)
			break;

		usleep_range(1000, 1000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen wait auto copy finished function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_wait_auto_copy(void)
{
	if (ts->auto_copy == CHECK_SPI_DMA_TX_INFO) {
		return nvt_check_spi_dma_tx_info();
	} else if (ts->auto_copy == CHECK_TX_AUTO_COPY_EN) {
		return nvt_check_tx_auto_copy();
	} else {
		NVT_ERR("failed, not support mode %d!\n", ts->auto_copy);
		return -1;
	}
}

/*******************************************************
Description:
	Novatek touchscreen eng reset cmd
    function.

return:
	n.a.
*******************************************************/
void nvt_eng_reset(void)
{
	//---eng reset cmds to ENG_RST_ADDR---
	nvt_write_addr(ENG_RST_ADDR, 0x5A);

	mdelay(1);	//wait tMCU_Idle2TP_REX_Hi after TP_RST
}

/*******************************************************
Description:
	Novatek touchscreen reset MCU
    function.

return:
	n.a.
*******************************************************/
void nvt_sw_reset(void)
{
	//---software reset cmds to SWRST_SIF_ADDR---
	nvt_write_addr(ts->swrst_sif_addr, 0x55);

	msleep(10);
}

/*******************************************************
Description:
	Novatek touchscreen reset MCU then into idle mode
    function.

return:
	n.a.
*******************************************************/
void nvt_sw_reset_idle(void)
{
	//---MCU idle cmds to SWRST_SIF_ADDR---
	nvt_write_addr(ts->swrst_sif_addr, 0xAA);

	msleep(15);
}

/*******************************************************
Description:
	Novatek touchscreen reset MCU (boot) function.

return:
	n.a.
*******************************************************/
int nvt_bootloader_reset(void)
{
	int ret;

	//---reset cmds to SWRST_SIF_ADDR---
	ret = nvt_write_addr(ts->swrst_sif_addr, 0x69);
	if (ret)
		return ret;

	mdelay(5);	//wait tBRST2FR after Bootload RST

	if (SPI_RD_FAST_ADDR) {
		/* disable SPI_RD_FAST */
		ret = nvt_write_addr(SPI_RD_FAST_ADDR, 0x00);
	}

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen clear FW status function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_clear_fw_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	int ret;
	const int32_t retry = 20;

	for (i = 0; i < retry; i++) {
		//---set xdata index to EVENT BUF ADDR---
		ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);
		if (ret)
			return ret;

		//---clear fw status---
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		ret = CTP_SPI_WRITE(ts->client, buf, 2);
		if (ret)
			return ret;

		//---read fw status---
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0xFF;
		ret = CTP_SPI_READ(ts->client, buf, 2);
		if (ret)
			return ret;

		if (buf[1] == 0x00)
			break;

		usleep_range(10000, 10000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen check FW status function.

return:
	Executive outcomes. 0---succeed. -1---failed.
*******************************************************/
int32_t nvt_check_fw_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 50;

	usleep_range(20000, 20000);

	for (i = 0; i < retry; i++) {
		//---set xdata index to EVENT BUF ADDR---
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);

		//---read fw status---
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		CTP_SPI_READ(ts->client, buf, 2);

		if ((buf[1] & 0xF0) == 0xA0)
			break;

		usleep_range(10000, 10000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen check FW reset state function.

return:
	Executive outcomes. 0---succeed. -1---failed.
*******************************************************/
int32_t nvt_check_fw_reset_state(RST_COMPLETE_STATE check_reset_state)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;
	int32_t retry_max = (check_reset_state == RESET_STATE_INIT) ? 10 : 50;

	//---set xdata index to EVENT BUF ADDR---
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_RESET_COMPLETE);
	if (ret)
		return ret;

	while (1) {
		//---read reset state---
		buf[0] = EVENT_MAP_RESET_COMPLETE;
		buf[1] = 0x00;
		ret = CTP_SPI_READ(ts->client, buf, 6);
		if (ret)
			return ret;
		memcpy(ts->last_reset_state, buf + 1, sizeof(ts->last_reset_state));

		if ((buf[1] >= check_reset_state) && (buf[1] <= RESET_STATE_MAX)) {
			ret = 0;
			break;
		}

		retry++;
		if(unlikely(retry > retry_max)) {
			NVT_ERR("error, retry=%d, buf[1]=0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X\n",
				retry, buf[1], buf[2], buf[3], buf[4], buf[5]);
			ret = -1;
			break;
		}

		usleep_range(10000, 10000);
	}

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen get firmware related information
	function.

return:
	Executive outcomes. 0---success. -1---fail.
*******************************************************/
int32_t nvt_get_fw_info(void)
{
	uint8_t buf[64] = {0};
	uint32_t retry_count = 0;
	int32_t ret = 0;
	u16 width, height;

info_retry:
	//---set xdata index to EVENT BUF ADDR---
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_FWINFO);
	if (ret)
		return ret;

	//---read fw info---
	buf[0] = EVENT_MAP_FWINFO;
	ret = CTP_SPI_READ(ts->client, buf, 39);
	if (ret)
		return ret;
	if ((buf[1] + buf[2]) != 0xFF) {
		NVT_ERR("FW info is broken! fw_ver=0x%02X, ~fw_ver=0x%02X\n", buf[1], buf[2]);
		if (retry_count < 3) {
			retry_count++;
			NVT_ERR("retry_count=%d\n", retry_count);
			goto info_retry;
		} else {
			ts->fw_ver = 0;
			ts->abs_x_max = TOUCH_DEFAULT_MAX_WIDTH;
			ts->abs_y_max = TOUCH_DEFAULT_MAX_HEIGHT;
			ts->max_button_num = TOUCH_KEY_NUM;
			NVT_ERR("Set default fw_ver=%d, abs_x_max=%d, abs_y_max=%d, max_button_num=%d!\n",
					ts->fw_ver, ts->abs_x_max, ts->abs_y_max, ts->max_button_num);
			ret = -1;
			goto out;
		}
	}
	ret = nvt_liuqin_fw_extent(buf, sizeof(buf), &width, &height);
	if (ret) {
		NVT_ERR("unexpected FW extent %u x %u (ret=%d)\n",
			((u16)buf[5] << 8) | buf[6],
			((u16)buf[7] << 8) | buf[8], ret);
		goto out;
	}
	ts->fw_ver = buf[1];
	ts->x_num = buf[3];
	ts->y_num = buf[4];
	ts->abs_x_max = width;
	ts->abs_y_max = height;
	ts->max_button_num = buf[11];
	ts->nvt_pid = (uint16_t)((buf[36] << 8) | buf[35]);
	if (ts->pen_support) {
		ts->x_gang_num = buf[37];
		ts->y_gang_num = buf[38];
	}
	NVT_LOG("fw_ver=0x%02X, fw_type=0x%02X, PID=0x%04X, extent=%u x %u\n",
		ts->fw_ver, buf[14], ts->nvt_pid, width, height);

	ret = 0;
out:

	if (nvt_set_page(ts->mmap->EVENT_BUF_ADDR) && !ret)
		ret = -EIO;
	return ret;
}

/*******************************************************
  Create Device Node (Proc Entry)
*******************************************************/
#if NVT_TOUCH_PROC
static struct proc_dir_entry *NVT_proc_entry;
#define DEVICE_NAME	"NVTSPI"

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI read function.

return:
	Executive outcomes. 2---succeed. -5,-14---failed.
*******************************************************/
static ssize_t nvt_flash_read(struct file *file, char __user *buff, size_t count, loff_t *offp)
{
	uint8_t *str = NULL;
	int32_t ret = 0;
	int32_t retries = 0;
	int8_t spi_wr = 0;
	uint8_t *buf;

	if ((count > NVT_TRANSFER_LEN + 3) || (count < 3)) {
		NVT_ERR("invalid transfer len!\n");
		return -EFAULT;
	}

	/* allocate buffer for spi transfer */
	str = (uint8_t *)kzalloc((count), GFP_KERNEL);
	if(str == NULL) {
		NVT_ERR("kzalloc for buf failed!\n");
		ret = -ENOMEM;
		goto kzalloc_failed;
	}

	buf = (uint8_t *)kzalloc((count), GFP_KERNEL | GFP_DMA);
	if(buf == NULL) {
		NVT_ERR("kzalloc for buf failed!\n");
		ret = -ENOMEM;
		kfree(str);
		str = NULL;
		goto kzalloc_failed;
	}

	if (copy_from_user(str, buff, count)) {
		NVT_ERR("copy from user error\n");
		ret = -EFAULT;
		goto out;
	}

#if NVT_TOUCH_ESD_PROTECT
	/*
	 * stop esd check work to avoid case that 0x77 report righ after here to enable esd check again
	 * finally lead to trigger esd recovery bootloader reset
	 */
	cancel_delayed_work_sync(&nvt_esd_check_work);
	nvt_esd_check_enable(false);
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	{
		size_t payload_len = ((str[0] & 0x7F) << 8) | str[1];
		if (payload_len == 0 || payload_len > count - 2 || payload_len > NVT_TRANSFER_LEN) {
			NVT_ERR("invalid payload_len=%zu (count=%zu)\n", payload_len, count);
			ret = -EINVAL;
			goto out;
		}
		spi_wr = str[0] >> 7;
		memcpy(buf, str + 2, payload_len);
	}

	if (spi_wr == NVTWRITE) {	//SPI write
		while (retries < 20) {
			ret = CTP_SPI_WRITE(ts->client, buf, ((str[0] & 0x7F) << 8) | str[1]);
			if (!ret)
				break;
			else
				NVT_ERR("error, retries=%d, ret=%d\n", retries, ret);

			retries++;
		}

		if (unlikely(retries == 20)) {
			NVT_ERR("error, ret = %d\n", ret);
			ret = -EIO;
			goto out;
		}
	} else if (spi_wr == NVTREAD) {	//SPI read
		while (retries < 20) {
			ret = CTP_SPI_READ(ts->client, buf, ((str[0] & 0x7F) << 8) | str[1]);
			if (!ret)
				break;
			else
				NVT_ERR("error, retries=%d, ret=%d\n", retries, ret);

			retries++;
		}

		memcpy(str+2, buf, ((str[0] & 0x7F) << 8) | str[1]);
		// copy buff to user if spi transfer
		if (retries < 20) {
			if (copy_to_user(buff, str, count)) {
				ret = -EFAULT;
				goto out;
			}
		}

		if (unlikely(retries == 20)) {
			NVT_ERR("error, ret = %d\n", ret);
			ret = -EIO;
			goto out;
		}
	} else {
		NVT_ERR("Call error, str[0]=%d\n", str[0]);
		ret = -EFAULT;
		goto out;
	}

out:
	kfree(str);
    kfree(buf);
kzalloc_failed:
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI open function.

return:
	Executive outcomes. 0---succeed. -12---failed.
*******************************************************/
static int32_t nvt_flash_open(struct inode *inode, struct file *file)
{
	struct nvt_flash_data *dev;

	dev = kmalloc(sizeof(struct nvt_flash_data), GFP_KERNEL);
	if (dev == NULL) {
		NVT_ERR("Failed to allocate memory for nvt flash data\n");
		return -ENOMEM;
	}

	rwlock_init(&dev->lock);
	file->private_data = dev;

	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI close function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static int32_t nvt_flash_close(struct inode *inode, struct file *file)
{
	struct nvt_flash_data *dev = file->private_data;

	if (dev)
		kfree(dev);

	return 0;
}

#ifdef HAVE_PROC_OPS
static const struct proc_ops nvt_flash_fops = {
	.proc_open = nvt_flash_open,
	.proc_release = nvt_flash_close,
	.proc_read = nvt_flash_read,
};
#else
static const struct file_operations nvt_flash_fops = {
	.owner = THIS_MODULE,
	.open = nvt_flash_open,
	.release = nvt_flash_close,
	.read = nvt_flash_read,
};
#endif

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI initial function.

return:
	Executive outcomes. 0---succeed. -12---failed.
*******************************************************/
static int32_t nvt_flash_proc_init(void)
{
	/*
	 * Probe can run again after deferred resources become available.
	 * remove_proc_entry() on a missing entry warns in 6.6, so only
	 * remove an entry we actually created.
	 */
	if (NVT_proc_entry) {
		remove_proc_entry(DEVICE_NAME, NULL);
		NVT_proc_entry = NULL;
	}
	NVT_proc_entry = proc_create(DEVICE_NAME, 0444, NULL,&nvt_flash_fops);
	if (NVT_proc_entry == NULL) {
		NVT_ERR("Failed!\n");
		return -ENOMEM;
	} else {
		NVT_LOG("Succeeded!\n");
	}

	NVT_LOG("============================================================\n");
	NVT_LOG("Create /proc/%s\n", DEVICE_NAME);
	NVT_LOG("============================================================\n");

	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI deinitial function.

return:
	n.a.
*******************************************************/
static void nvt_flash_proc_deinit(void)
{
	if (NVT_proc_entry != NULL) {
		remove_proc_entry(DEVICE_NAME, NULL);
		NVT_proc_entry = NULL;
		NVT_LOG("Removed /proc/%s\n", DEVICE_NAME);
	}
}
#endif

#if WAKEUP_GESTURE
#define GESTURE_WORD_C          12
#define GESTURE_WORD_W          13
#define GESTURE_WORD_V          14
#define GESTURE_DOUBLE_CLICK    15
#define GESTURE_WORD_Z          16
#define GESTURE_WORD_M          17
#define GESTURE_WORD_O          18
#define GESTURE_WORD_e          19
#define GESTURE_WORD_S          20
#define GESTURE_SLIDE_UP        21
#define GESTURE_SLIDE_DOWN      22
#define GESTURE_SLIDE_LEFT      23
#define GESTURE_SLIDE_RIGHT     24
#define PEN_GESTURE_ONE_CLICK   25
/* customized gesture id */
#define DATA_PROTOCOL           30

/* function page definition */
#define FUNCPAGE_GESTURE         1

/*******************************************************
Description:
	Novatek touchscreen wake up gesture key report function.

return:
	n.a.
*******************************************************/
void nvt_ts_wakeup_gesture_report(uint8_t gesture_id, uint8_t *data)
{
	uint32_t keycode = 0;
	uint8_t func_type = data[2];
	uint8_t func_id = data[3];

	/* support fw specifal data protocol */
	if ((gesture_id == DATA_PROTOCOL) && (func_type == FUNCPAGE_GESTURE)) {
		gesture_id = func_id;
	} else if (gesture_id > DATA_PROTOCOL) {
		NVT_ERR("gesture_id %d is invalid, func_type=%d, func_id=%d\n", gesture_id, func_type, func_id);
		return;
	}

	NVT_LOG("gesture_id = %d\n", gesture_id);

	switch (gesture_id) {
		case GESTURE_WORD_C:
			NVT_LOG("Gesture : Word-C.\n");
			keycode = gesture_key_array[0];
			break;
		case GESTURE_WORD_W:
			NVT_LOG("Gesture : Word-W.\n");
			keycode = gesture_key_array[1];
			break;
		case GESTURE_WORD_V:
			NVT_LOG("Gesture : Word-V.\n");
			keycode = gesture_key_array[2];
			break;
		case GESTURE_DOUBLE_CLICK:
			NVT_LOG("Gesture : Double Click.\n");
			if (ts->db_wakeup & 0x01) {
				keycode = gesture_key_array[3];
			} else {
				NVT_LOG("Gesture : Double Click Not Enable.\n");
				keycode = 0;
			}
			break;
		case GESTURE_WORD_Z:
			NVT_LOG("Gesture : Word-Z.\n");
			keycode = gesture_key_array[4];
			break;
		case GESTURE_WORD_M:
			NVT_LOG("Gesture : Word-M.\n");
			keycode = gesture_key_array[5];
			break;
		case GESTURE_WORD_O:
			NVT_LOG("Gesture : Word-O.\n");
			keycode = gesture_key_array[6];
			break;
		case GESTURE_WORD_e:
			NVT_LOG("Gesture : Word-e.\n");
			keycode = gesture_key_array[7];
			break;
		case GESTURE_WORD_S:
			NVT_LOG("Gesture : Word-S.\n");
			keycode = gesture_key_array[8];
			break;
		case GESTURE_SLIDE_UP:
			NVT_LOG("Gesture : Slide UP.\n");
			keycode = gesture_key_array[9];
			break;
		case GESTURE_SLIDE_DOWN:
			NVT_LOG("Gesture : Slide DOWN.\n");
			keycode = gesture_key_array[10];
			break;
		case GESTURE_SLIDE_LEFT:
			NVT_LOG("Gesture : Slide LEFT.\n");
			keycode = gesture_key_array[11];
			break;
		case GESTURE_SLIDE_RIGHT:
			NVT_LOG("Gesture : Slide RIGHT.\n");
			keycode = gesture_key_array[12];
			break;
		default:
			break;
	}

	if (keycode > 0) {
		pr_info("NVT-ts: wakeup gesture_id=%u keycode=%u\n", gesture_id, keycode);
		input_report_key(ts->input_dev, keycode, 1);
		input_sync(ts->input_dev);
		input_report_key(ts->input_dev, keycode, 0);
		input_sync(ts->input_dev);
	}
}

/*******************************************************
Description:
	pen gesture key report function 
	feature: off screen shorthand 
return:
	n.a.
*******************************************************/
void nvt_ts_pen_gesture_report(uint8_t pen_gesture_id)
{
	uint32_t keycode = 0;

	NVT_LOG("pen_gesture_id = %d\n", pen_gesture_id);

	switch (pen_gesture_id) {
		case PEN_GESTURE_ONE_CLICK:
			NVT_LOG("Gesture : Pen One Click.\n");
			if (ts->db_wakeup & 0x02) {
				input_report_abs(ts->pen_input_dev, ABS_X, 1);
				input_report_abs(ts->pen_input_dev, ABS_Y, 1);
				input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 1);
				input_report_key(ts->pen_input_dev, BTN_TOUCH, 1);
				input_report_abs(ts->pen_input_dev, ABS_TILT_X, 1);
				input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 1);
				input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 1);
				input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 1);
				input_sync(ts->pen_input_dev);
				//rlease
				input_report_abs(ts->pen_input_dev, ABS_X, 0);
				input_report_abs(ts->pen_input_dev, ABS_Y, 0);
				input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 0);
				input_report_abs(ts->pen_input_dev, ABS_TILT_X, 0);
				input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 0);
				input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 0);
				input_report_key(ts->pen_input_dev, BTN_TOUCH, 0);
				input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 0);
				input_sync(ts->pen_input_dev);
			} else {
				NVT_LOG("Gesture : Pen Click Not Enable.\n");
				keycode = 0;
			}
			break;
		default:
			break;
	}
}
#endif

/* SPI mutex held. Keep mailbox page/write paired even while IRQ is active. */
static int nvt_write_pen_state_locked(void)
{
	u8 buf[3] = {EVENT_MAP_HOST_CMD, 0x7B, 0};
	bool enable;
	int ret;

	if (!ts->pen_support)
		return 0;

	if (READ_ONCE(ts->stopping) || !READ_ONCE(ts->panel_on))
		return -EHOSTDOWN;
	enable = nvt_liuqin_pen_enabled(ts->pen_bluetooth_connect,
					 ts->pen_charge_connect, ts->game_mode_enable);
#ifdef CONFIG_FACTORY_BUILD
	enable = 1;
	ts->pen_bluetooth_connect = 1;
	ts->pen_charge_connect = 0;
#endif
	/* Stock update_pen_status(1) writes 50 7b <current pen state>. The 1
	 * argument forces a resend after download; it does not force pen on.
	 */
	{
		int retry;
		u8 ack[2] = {EVENT_MAP_HOST_CMD, 0xFF};
		bool acked = false;

		for (retry = 0; retry < 3; retry++) {
			ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
			if (ret) break;
			buf[0] = EVENT_MAP_HOST_CMD;
			buf[1] = 0x7B;
			buf[2] = !!enable;
			ret = CTP_SPI_WRITE(ts->client, buf, sizeof(buf));
			if (ret) break;
			msleep(20);
			ack[0] = EVENT_MAP_HOST_CMD;
			ack[1] = 0xFF;
			if (CTP_SPI_READ(ts->client, ack, 2) >= 0 && ack[1] == 0x00) {
				acked = true;
				break;
			}
			msleep(15);
		}
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
		ts->pen_last_ack = ack[1];
		ts->pen_last_retries = retry + 1;
		if (!ret && !acked) {
			ts->pen_cmd_fail++;
			pr_warn_ratelimited("NVT-ts: pen 0x7B=%u not acked (ack=0x%02x)\n", !!enable, ack[1]);
			ret = -ETIMEDOUT;
		} else if (!ret) {
			ts->pen_cmd_ok++;
		} else {
			ts->pen_cmd_fail++;
		}
	}
	if (!ret) {
		ts->pen_input_dev_enable = enable;
		update_pen_connect_strategy_value(enable);
	}
	return ret;
}

static int nvt_apply_pen_state_locked(void)
{
	if (!ts->pen_support)
		return 0;
	msleep(35);
	return nvt_write_pen_state_locked();
}

static int nvt_switch_pen_locked(void)
{
	int ret = 0;
	bool enable;
	static int enable_last_status = -1;

	if (!ts || !bTouchIsAwake || !ts->firmware_loaded || ts->stopping)
		return 0;
	ret = nvt_apply_pen_state_locked();
	if (ret)
		goto nvt_set_pen_enable_out;
	enable = ts->pen_input_dev_enable;

	if (enable_last_status == enable) {
		NVT_LOG("enable_last_status is %d, enable is %d, skip kobj change\n", enable_last_status, enable);
		goto nvt_set_pen_enable_out;
	}
	enable_last_status = enable;

#ifdef CONFIG_TOUCHSCREEN_NEW_PEN_CONNECT_STRATEGY
	update_pen_connect_strategy_value(!!enable);
#endif //CONFIG_TOUCHSCREEN_NEW_PEN_CONNECT_STRATEGY

nvt_set_pen_enable_out:
	NVT_LOG("--\n");

	return ret;
}

int switch_pen_input_device(void)
{
	int ret;

	if (!ts)
		return -ENODEV;
	mutex_lock(&ts->lock);
	ret = nvt_switch_pen_locked();
	mutex_unlock(&ts->lock);
	return ret;
}

/* MIUI TouchFeatureV2 mode ids used by the pen service. */
#define NVT_VENDOR_MODE_STYLUS_POSTURE 20036
#define NVT_VENDOR_MODE_PEN 20

static int nvt_set_dt2w(int v);
static int nvt_vendor_set_mode_value(int mode, int value)
{
	bool enabled = false, notify = false, release = false;
	int ret = 0, id;

	if (!ts)
		return -ENODEV;

	switch (mode) {
	case 14:
		return nvt_set_dt2w(!!value);
	case NVT_VENDOR_MODE_STYLUS_POSTURE:
		mutex_lock(&ts->lock);
		ts->stylus_posture = !!value;
		if (value && ts->pen_support) {
			ts->pen_bluetooth_connect = true;
			enabled = nvt_liuqin_pen_enabled(ts->pen_bluetooth_connect,
							ts->pen_charge_connect,
							ts->game_mode_enable);
			if (!ts->stopping && bTouchIsAwake &&
			    ts->firmware_loaded && ts->panel_on)
				ret = nvt_switch_pen_locked();
			notify = true;
		}
		mutex_unlock(&ts->lock);
		if (notify)
			update_pen_connect_strategy_value(enabled);
		return ret;
	case NVT_VENDOR_MODE_PEN:
		/* Vendor value: bit4 = connected, low nibble = pen generation.
		 * On liuqin (M81), id == 2 is Xiaomi Smart Pen Gen 2 (M81P, supported)
		 * and id == 1 is Gen 1 (K81P, shielded). Match stock nvt_set_cur_value.
		 */
		id = value & 0x0f;
		if (id != 1 && id != 2)
			return -EINVAL;
		mutex_lock(&ts->lock);
		if (value >> 4) {
			if (id == 2)
				ts->pen_count = 1;
			else if (id == 1)
				ts->pen_shield_flag = true;
		} else {
			if (id == 2)
				ts->pen_count = 0;
			else if (id == 1)
				ts->pen_shield_flag = false;
		}
		ts->pen_bluetooth_connect = ts->pen_shield_flag ?
					    false : (ts->pen_count > 0);
		enabled = nvt_liuqin_pen_enabled(ts->pen_bluetooth_connect,
						ts->pen_charge_connect,
						ts->game_mode_enable);
		if (!ts->stopping && bTouchIsAwake &&
		    ts->firmware_loaded && ts->panel_on)
			ret = nvt_switch_pen_locked();
		release = true;
		mutex_unlock(&ts->lock);
		update_pen_connect_strategy_value(enabled);
		if (release)
			release_pen_event();
		return ret;
	default:
		return -EINVAL;
	}
}

static int nvt_vendor_get_mode_value(int mode, int value_type)
{
	if (!ts)
		return -ENODEV;

	if (mode != NVT_VENDOR_MODE_STYLUS_POSTURE)
		return -EINVAL;

	switch (value_type) {
	case 1: /* GET_CUR_VALUE */
		return READ_ONCE(ts->stylus_posture);
	case 2: /* GET_DEF_VALUE */
		return 0;
	case 3: /* GET_MIN_VALUE */
		return 0;
	case 4: /* GET_MAX_VALUE */
		return 1;
	default:
		return -EINVAL;
	}
}

static struct xiaomi_touch_modedata nvt_vendor_modedata = {
	.set_mode_value = nvt_vendor_set_mode_value,
	.get_mode_value = nvt_vendor_get_mode_value,
};
static int nvt_set_dt2w(int v) {
	if (!ts) return -ENODEV;
	mutex_lock(&ts->lock);
	ts->db_wakeup = v ? (ts->db_wakeup | 0x01) : (ts->db_wakeup & ~0x01);
	dsi_panel_doubleclick_enable(!!ts->db_wakeup);
	NVT_LOG("dt2w %s (db=0x%02x)\n", (ts->db_wakeup & 1) ? "ON" : "OFF", ts->db_wakeup);
	mutex_unlock(&ts->lock);
	return 0;
}
static int nvt_xt_set(void *p, enum touch_mode m, int v) { return ((int)m == 14) ? nvt_set_dt2w(!!v) : 0; }
static int nvt_xt_get(void *p, enum touch_mode m) { return ((int)m == 14 && ts) ? !!(ts->db_wakeup & 1) : 0; }
static struct xiaomi_touch_interface nvt_xt_iface = { .set_mode_value = nvt_xt_set, .get_mode_value = nvt_xt_get };

static void release_touch_event(void) {
	int i = 0;

	if (ts) {
		/* release all touches */
#if MT_PROTOCOL_B
		for (i = 0; i < ts->max_touch_num; i++) {
			input_mt_slot(ts->input_dev, i);
			input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0);
			input_report_abs(ts->input_dev, ABS_MT_PRESSURE, 0);
			input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, 0);
		}
#endif
		input_report_key(ts->input_dev, BTN_TOUCH, 0);
#if !MT_PROTOCOL_B
		input_mt_sync(ts->input_dev);
#endif
		input_sync(ts->input_dev);
	}
}

static bool pen_pressure_deglitch = true;
module_param(pen_pressure_deglitch, bool, 0644);
MODULE_PARM_DESC(pen_pressure_deglitch, "Reject 1-2 frame stylus pressure bit-flip spikes");
static uint pen_deglitch_drop_thresh = 100, pen_deglitch_hold_frames = 24, pen_deglitch_down_slew = 35, pen_deglitch_up_slew = 200;
module_param(pen_deglitch_drop_thresh, uint, 0644);
module_param(pen_deglitch_hold_frames, uint, 0644);
module_param(pen_deglitch_down_slew, uint, 0644);
module_param(pen_deglitch_up_slew, uint, 0644);
static void nvt_pen_pressure_reset(struct nvt_ts_data *d) {
	if (!d) return;
	d->pen_p_have = false; d->pen_p_filt = 0;
	d->pen_p_streak_dir = 0; d->pen_p_streak_cnt = 0; d->pen_p_zero_cnt = 0;
	d->pen_p_raw_prev = 0; d->pen_p_win_cnt = 0; d->pen_p_win_idx = 0;
}
static void nvt_pen_drop_record(struct nvt_ts_data *d, u16 raw, u16 prev, u16 filt, u8 st, u8 fl) {
	u32 idx = d->pen_drop_head++ & (NVT_PEN_DROP_RING - 1);
	d->pen_drop_ring[idx].ms = jiffies_to_msecs(jiffies); d->pen_drop_ring[idx].raw = raw;
	d->pen_drop_ring[idx].prev = prev; d->pen_drop_ring[idx].filt = filt;
	d->pen_drop_ring[idx].streak = st; d->pen_drop_ring[idx].flags = fl;
}
static uint32_t nvt_pen_pressure_deglitch(struct nvt_ts_data *d, uint32_t raw, uint32_t dist) {
	u32 pr = d->pen_p_raw_prev, pf = d->pen_p_filt, de, out;
	u32 dth = READ_ONCE(pen_deglitch_drop_thresh), hlim = READ_ONCE(pen_deglitch_hold_frames);
	u32 dslew = READ_ONCE(pen_deglitch_down_slew), uslew = READ_ONCE(pen_deglitch_up_slew);
	u8 zlim;
	d->pen_p_raw_prev = raw;
	if (pr >= 400 && (raw == 0 || (pr > raw && (pr - raw) >= 200))) {
		d->pen_p_hw_drops++;
		nvt_pen_drop_record(d, (u16)raw, (u16)pr, (u16)pf, d->pen_p_streak_cnt, raw == 0 ? 1 : 0);
	}
	if (!READ_ONCE(pen_pressure_deglitch)) {
		d->pen_p_filt = raw; d->pen_p_have = (raw != 0);
		d->pen_p_zero_cnt = d->pen_p_streak_cnt = d->pen_p_win_cnt = d->pen_p_win_idx = 0;
		return raw;
	}
	if (raw == 0) {
		if (!d->pen_p_have) return 0;
		zlim = (dist > 0 || pf < 450) ? 2 : 8;
		if (++d->pen_p_zero_cnt >= zlim) { nvt_pen_pressure_reset(d); return 0; }
		d->pen_p_glitches++; return pf;
	}
	d->pen_p_zero_cnt = 0;
	if (!d->pen_p_have) {
		d->pen_p_have = true; d->pen_p_filt = raw;
		d->pen_p_streak_cnt = d->pen_p_win_cnt = d->pen_p_win_idx = 0;
		return raw;
	}
	if (pr >= 250 && raw < pf) {
		de = (pr * 7U) >> 3;
		if ((raw >= de ? raw - de : de - raw) <= 12U) {
			if (d->pen_p_win_cnt < 250) d->pen_p_win_cnt++;
			d->pen_p_glitches++; return pf;
		}
	}
	d->pen_p_win_cnt = 0;
	if (raw + dth < pf) {
		d->pen_p_win_idx = 0;
		if (dist == 0 && d->pen_p_streak_cnt < hlim) {
			d->pen_p_streak_cnt++; d->pen_p_glitches++; return pf;
		}
		if (dslew < 10) dslew = 10;
		out = (pf > dslew) ? (pf - dslew) : 0;
		if (out < raw) out = raw;
		d->pen_p_filt = out; return out;
	}
	d->pen_p_streak_cnt = 0;
	if (raw > pf + uslew) {
		if (++d->pen_p_win_idx < 2) { d->pen_p_glitches++; return pf; }
		out = pf + uslew; if (out > raw) out = raw;
		d->pen_p_filt = out; return out;
	}
	d->pen_p_win_idx = 0;
	out = (pf + raw * 3U) >> 2;
	d->pen_p_filt = out; return out;
}
static void release_pen_event(void) {
	nvt_pen_pressure_reset(ts);
	if (ts && ts->pen_input_dev) {
		input_report_abs(ts->pen_input_dev, ABS_X, 0);
		input_report_abs(ts->pen_input_dev, ABS_Y, 0);
		input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 0);
		input_report_abs(ts->pen_input_dev, ABS_TILT_X, 0);
		input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 0);
		input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 0);
		input_report_key(ts->pen_input_dev, BTN_TOUCH, 0);
		input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 0);
		input_sync(ts->pen_input_dev);
	}
}

/*******************************************************
Description:
	Novatek touchscreen parse device tree function.

return:
	n.a.
*******************************************************/
#ifdef CONFIG_OF
static int32_t nvt_parse_dt(struct device *dev)
{
	struct nvt_config_info *config_info;
	struct device_node *temp, *np = dev->of_node;
	int32_t ret = 0;
	uint32_t temp_val;

#if NVT_TOUCH_SUPPORT_HW_RST
	ts->reset_gpio = nvt_get_named_gpio_flags(np, "novatek,reset-gpio", 0, &ts->reset_flags);
	NVT_LOG("novatek,reset-gpio=%d\n", ts->reset_gpio);
#endif
	ts->irq_gpio = nvt_get_named_gpio_flags(np, "novatek,irq-gpio", 0, &ts->irq_flags);
	NVT_LOG("novatek,irq-gpio=%d\n", ts->irq_gpio);

	ts->lcd_id_gpio = nvt_get_named_gpio_flags(np, "novatek,lcd_id-gpio", 0, NULL);
	ts->lcd_id_value = -1;
	NVT_LOG("novatek,lcd_id-gpio=%d\n", ts->lcd_id_gpio);
	if (gpio_is_valid(ts->lcd_id_gpio)) {
		if (gpio_request_one(ts->lcd_id_gpio, GPIOF_IN, "NVT-lcd-id") == 0) {
			ts->lcd_id_value = gpio_get_value(ts->lcd_id_gpio);
			gpio_free(ts->lcd_id_gpio);
		} else {
			gpio_direction_input(ts->lcd_id_gpio);
			ts->lcd_id_value = gpio_get_value(ts->lcd_id_gpio);
		}
		NVT_LOG("lcd_id_value=%d (0=CSOT, 1=TM)\n", ts->lcd_id_value);
	}

	ts->pen_support = of_property_read_bool(np, "novatek,pen-support");
	NVT_LOG("novatek,pen-support=%d\n", ts->pen_support);

	ts->stylus_resol_double = of_property_read_bool(np, "novatek,stylus-resol-double");
	NVT_LOG("novatek,stylus-resol-double=%d\n", ts->stylus_resol_double);

	ret = of_property_read_u32(np, "novatek,spi-rd-fast-addr", &SPI_RD_FAST_ADDR);
	if (ret) {
		NVT_LOG("not support novatek,spi-rd-fast-addr\n");
		SPI_RD_FAST_ADDR = 0;
		ret = 0;
	} else {
		NVT_LOG("SPI_RD_FAST_ADDR=0x%06X\n", SPI_RD_FAST_ADDR);
	}

	ret = of_property_read_u32(np, "novatek,config-array-size", &ts->config_array_size);
	if (ret) {
		/* LIUQIN: this board's DT has no per-panel config array.  Keep the
		 * controller's existing firmware and use the default names.
		 */
		NVT_LOG("no novatek,config-array-size, use default fw\n");
		ts->config_array_size = 0;
		ret = 0;
	} else {
		NVT_LOG("config-array-size: %u\n", ts->config_array_size);
	}

#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
	ret = of_property_read_u32_array(np, "novatek,touch-game-param-config1", ts->gamemode_config[0], 5);
	if (ret) {
		NVT_LOG("Failed to get touch-game-param-config1\n");
		SPI_RD_FAST_ADDR = 0;
		ret = 0;
	} else {
		NVT_LOG("read touch gamemode parameter config1:[%d, %d, %d, %d, %d]",
		ts->gamemode_config[0][0], ts->gamemode_config[0][1],
		ts->gamemode_config[0][2], ts->gamemode_config[0][3],
		ts->gamemode_config[0][4]);
	}

	ret = of_property_read_u32_array(np, "novatek,touch-game-param-config2", ts->gamemode_config[1], 5);
	if (ret) {
		NVT_LOG("Failed to get touch-game-param-config2\n");
		SPI_RD_FAST_ADDR = 0;
		ret = 0;
	} else {
		NVT_LOG("read touch gamemode parameter config2:[%d, %d, %d, %d, %d]",
		ts->gamemode_config[1][0], ts->gamemode_config[1][1],
		ts->gamemode_config[1][2], ts->gamemode_config[1][3],
		ts->gamemode_config[1][4]);
	}

	ret = of_property_read_u32_array(np, "novatek,touch-game-param-config3", ts->gamemode_config[2], 5);
	if (ret) {
		NVT_LOG("Failed to get touch-game-param-config3\n");
		SPI_RD_FAST_ADDR = 0;
		ret = 0;
	} else {
		NVT_LOG("read touch gamemode parameter config3:[%d, %d, %d, %d, %d]",
		ts->gamemode_config[2][0], ts->gamemode_config[2][1],
		ts->gamemode_config[2][2], ts->gamemode_config[2][3],
		ts->gamemode_config[2][4]);
	}
#endif	/* #if CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE */

	if (!ts->config_array_size)
		return 0;
	ts->config_array = devm_kzalloc(dev, ts->config_array_size * sizeof(struct nvt_config_info), GFP_KERNEL);
	if (!ts->config_array) {
		NVT_LOG("Unable to allocate memory\n");
		return -ENOMEM;
	}

	config_info = ts->config_array;
	for_each_child_of_node(np, temp) {
		if (config_info - ts->config_array >= ts->config_array_size) {
			NVT_ERR("parse %ld config down\n", config_info - ts->config_array);
			break;
		}

		ret = of_property_read_u32(temp, "novatek,display-maker", &temp_val);
		if (ret) {
			NVT_LOG("Unable to read tp hw version\n");
		} else {
			config_info->display_maker = (u8) temp_val;
			NVT_LOG("tp hw version: %u", config_info->display_maker);
		}

		ret = of_property_read_string(temp, "novatek,fw-name",
						 &config_info->nvt_fw_name);
		if (ret && (ret != -EINVAL)) {
			NVT_LOG("Unable to read fw name\n");
		} else {
			NVT_LOG("fw_name: %s", config_info->nvt_fw_name);
		}

		ret = of_property_read_string(temp, "novatek,mp-name",
						 &config_info->nvt_mp_name);
		if (ret && (ret != -EINVAL)) {
			NVT_LOG("Unable to read mp name\n");
		} else {
			NVT_LOG("mp_name: %s", config_info->nvt_mp_name);
		}

		config_info++;
	}

	return ret;
}
#else
static int32_t nvt_parse_dt(struct device *dev)
{
#if NVT_TOUCH_SUPPORT_HW_RST
	ts->reset_gpio = NVTTOUCH_RST_PIN;
#endif
	ts->irq_gpio = NVTTOUCH_INT_PIN;
	ts->pen_support = false;
	ts->stylus_resol_double = false;
	return 0;
}
#endif

static int nvt_get_panel_type(struct nvt_ts_data *ts_data)
{
	int i = 2;
	u8 *lockdown = ts_data->lockdown_info;
	struct nvt_config_info *panel_list = ts->config_array;

	if (lockdown[1] == 0x42)
		i = 0;
	else if (lockdown[1] == 0x36)
		i = 1;

	ts->panel_index = i;

	if (i >= ts->config_array_size) {
		NVT_ERR("mismatch panel type, use default fw");
		ts->panel_index = -EINVAL;
		return ts->panel_index;
	}

	NVT_LOG("match panle type, fw is [%s], mp is [%s]",
		panel_list[i].nvt_fw_name, panel_list[i].nvt_mp_name);

	return ts->panel_index;
}

bool is_lockdown_empty(u8 *lockdown)
{
	bool ret = true;
	int i;

	for (i = 0; i < NVT_LOCKDOWN_SIZE; i++) {
		if (lockdown[i] != 0) {
			ret = false;
			break;
		}
	}
	return ret;
}

/* LIUQIN: fw_variant override, 0 = derive from the active display panel. */
static int fw_variant;
module_param_named(fw_variant, fw_variant, int, 0444);
MODULE_PARM_DESC(fw_variant, "Touch firmware variant: 0=auto, 1=CSOT, 2=TM");

/* LIUQIN: orientation test knob.
 * bit0 = swap X/Y, bit1 = invert X, bit2 = invert Y
 * 1 = swap, 3 = swap+invX, 5 = swap+invY, 7 = swap+inv both
 */
static int nvt_transform = 0;
module_param_named(transform, nvt_transform, int, 0444);
MODULE_PARM_DESC(transform, "Touch orientation: bit0 swap, bit1 invert X, bit2 invert Y");

static bool pen_default = true;
module_param_named(pen_default, pen_default, bool, 0644);
MODULE_PARM_DESC(pen_default, "Enable active stylus digitizer by default on panel wake (default: 1)");

#define NVT_PANEL_CSOT	1
#define NVT_PANEL_TM	2

static int nvt_detect_panel_variant(void)
{
	struct device_node *chosen;
	const char *bootargs = NULL;
	int variant = fw_variant;

	if (variant)
		return variant == NVT_PANEL_CSOT || variant == NVT_PANEL_TM ?
			variant : 0;

	/* Match stock nt36532_touch.ko: lcd_id_value==0 -> CSOT, !=0 -> TM */
	if (ts && ts->lcd_id_value >= 0) {
		variant = ts->lcd_id_value ? NVT_PANEL_TM : NVT_PANEL_CSOT;
		NVT_LOG("panel variant=%d from lcd_id_gpio=%d (val=%d)\n",
			variant, ts->lcd_id_gpio, ts->lcd_id_value);
		return variant;
	}

	chosen = of_find_node_by_path("/chosen");
	if (chosen) {
		of_property_read_string(chosen, "bootargs", &bootargs);
		of_node_put(chosen);
	}
	if (!bootargs)
		return 0;

	variant = nvt_liuqin_panel_variant(bootargs);

	NVT_LOG("panel variant=%d (1=csot, 2=tm)\n", variant);
	return variant;
}

void nvt_match_fw(void)
{
	int variant;

	NVT_LOG("start match fw name\n");

	/* pipa-style multi-panel DT: keep the original behaviour when present */
	if (ts->config_array_size && !is_lockdown_empty(ts->lockdown_info)) {
		flush_delayed_work(&ts->nvt_lockdown_work);
		if (nvt_get_panel_type(ts) >= 0) {
			ts->fw_name = ts->config_array[ts->panel_index].nvt_fw_name;
			ts->mp_name = ts->config_array[ts->panel_index].nvt_mp_name;
			NVT_LOG("config-array fw [%s]\n", ts->fw_name);
			return;
		}
	}

	variant = nvt_detect_panel_variant();
	if (variant == NVT_PANEL_TM) {
		ts->fw_name = BOOT_UPDATE_FIRMWARE_NAME_TM;
		ts->mp_name = MP_UPDATE_FIRMWARE_NAME_TM;
	} else if (variant == NVT_PANEL_CSOT) {
		ts->fw_name = BOOT_UPDATE_FIRMWARE_NAME;
		ts->mp_name = MP_UPDATE_FIRMWARE_NAME;
	} else {
		ts->fw_name = NULL;
		ts->mp_name = NULL;
		NVT_ERR("unrecognized panel: refusing a guessed firmware image\n");
		return;
	}
	NVT_LOG("selected fw [%s]\n", ts->fw_name);
}

/*******************************************************
Description:
	Novatek touchscreen config and request gpio

return:
	Executive outcomes. 0---succeed. not 0---failed.
*******************************************************/
static int nvt_gpio_config(struct nvt_ts_data *ts)
{
	int32_t ret = 0;

#if NVT_TOUCH_SUPPORT_HW_RST
	/* request RST-pin (Output/High) */
	if (gpio_is_valid(ts->reset_gpio)) {
		ret = gpio_request_one(ts->reset_gpio, GPIOF_OUT_INIT_LOW, "NVT-tp-rst");
		if (ret) {
			NVT_ERR("Failed to request NVT-tp-rst GPIO\n");
			goto err_request_reset_gpio;
		}
	}
#endif

	/* request INT-pin (Input) */
	if (gpio_is_valid(ts->irq_gpio)) {
		ret = gpio_request_one(ts->irq_gpio, GPIOF_IN, "NVT-int");
		if (ret) {
			NVT_ERR("Failed to request NVT-int GPIO\n");
			goto err_request_irq_gpio;
		}
	}

	return ret;

err_request_irq_gpio:
#if NVT_TOUCH_SUPPORT_HW_RST
	gpio_free(ts->reset_gpio);
err_request_reset_gpio:
#endif
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen deconfig gpio

return:
	n.a.
*******************************************************/
static void nvt_gpio_deconfig(struct nvt_ts_data *ts)
{
	if (gpio_is_valid(ts->irq_gpio))
		gpio_free(ts->irq_gpio);
#if NVT_TOUCH_SUPPORT_HW_RST
	if (gpio_is_valid(ts->reset_gpio))
		gpio_free(ts->reset_gpio);
#endif
}

void nvt_set_dbgfw_status(bool enable)
{
	ts->fw_debug = enable;
}

bool nvt_get_dbgfw_status(void)
{
	return ts->fw_debug;
}

static uint8_t nvt_fw_recovery(uint8_t *point_data)
{
	uint8_t i = 0;
	uint8_t detected = true;

	/* check pattern */
	for (i=1 ; i<7 ; i++) {
		if (point_data[i] != 0x77) {
			detected = false;
			break;
		}
	}

	return detected;
}

#if NVT_TOUCH_ESD_PROTECT
void nvt_esd_check_enable(uint8_t enable)
{
	/* update interrupt timer */
	irq_timer = jiffies;
	/* clear esd_retry counter, if protect function is enabled */
	esd_retry = enable ? 0 : esd_retry;
	/* enable/disable esd check flag */
	esd_check = enable;
}

static void nvt_esd_check_func(struct work_struct *work)
{
	unsigned int timer = jiffies_to_msecs(jiffies - irq_timer);

	//NVT_LOG("esd_check = %d (retry %d)\n", esd_check, esd_retry);	//DEBUG

	if ((timer > NVT_TOUCH_ESD_CHECK_PERIOD) && esd_check) {
		mutex_lock(&ts->lock);
		NVT_ERR("do ESD recovery, timer = %d, retry = %d\n", timer, esd_retry);
		/* do esd recovery, reload fw */
		if (nvt_get_dbgfw_status()) {
			if (nvt_update_firmware(DEFAULT_DEBUG_FW_NAME) < 0) {
				NVT_ERR("use built-in fw");
				nvt_update_firmware(ts->fw_name);
			}
		} else {
			nvt_update_firmware(ts->fw_name);
		}
		mutex_unlock(&ts->lock);
		/* update interrupt timer */
		irq_timer = jiffies;
		/* update esd_retry counter */
		esd_retry++;
	}

	queue_delayed_work(nvt_esd_check_wq, &nvt_esd_check_work,
			msecs_to_jiffies(NVT_TOUCH_ESD_CHECK_PERIOD));
}
#endif /* #if NVT_TOUCH_ESD_PROTECT */

#define PEN_DATA_LEN 14
#if CHECK_PEN_DATA_CHECKSUM
static int32_t nvt_ts_pen_data_checksum(uint8_t *buf, uint8_t length)
{
	uint8_t checksum = 0;
	int32_t i = 0;

	// Calculate checksum
	for (i = 0; i < length - 1; i++) {
		checksum += buf[i];
	}
	checksum = (~checksum + 1);

	// Compare ckecksum and dump fail data
	if (checksum != buf[length - 1]) {
		NVT_ERR("pen packet checksum not match. (buf[%d]=0x%02X, checksum=0x%02X)\n",
			length - 1, buf[length - 1], checksum);
		//--- dump pen buf ---
		for (i = 0; i < length; i++) {
			printk("%02X ", buf[i]);
		}
		printk("\n");

		return -1;
	}

	return 0;
}
#endif // #if CHECK_PEN_DATA_CHECKSUM

#if NVT_TOUCH_WDT_RECOVERY
static uint8_t nvt_wdt_fw_recovery(uint8_t *point_data)
{
	return nvt_liuqin_reset_confirmed(point_data,
					&ts->consecutive_reset_packets);
}

void nvt_read_fw_history(uint32_t fw_history_addr)
{
	uint8_t i = 0;
	uint8_t buf[65];
	char str[128];

	if (fw_history_addr == 0)
		return;

    nvt_set_page(fw_history_addr);

    buf[0] = (uint8_t) (fw_history_addr & 0x7F);
    CTP_SPI_READ(ts->client, buf, 64+1);	//read 64bytes history

	//print all data
	NVT_LOG("fw history 0x%X: \n", fw_history_addr);
	for (i = 0; i < 4; i++) {
		snprintf(str, sizeof(str),
				"%02X %02X %02X %02X %02X %02X %02X %02X  "
				"%02X %02X %02X %02X %02X %02X %02X %02X\n",
				buf[1+i*16], buf[2+i*16], buf[3+i*16], buf[4+i*16],
				buf[5+i*16], buf[6+i*16], buf[7+i*16], buf[8+i*16],
				buf[9+i*16], buf[10+i*16], buf[11+i*16], buf[12+i*16],
				buf[13+i*16], buf[14+i*16], buf[15+i*16], buf[16+i*16]);
		NVT_LOG("%s", str);
	}

	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
}
#endif	/* #if NVT_TOUCH_WDT_RECOVERY */

#if POINT_DATA_CHECKSUM
static int32_t nvt_ts_point_data_checksum(uint8_t *buf, uint8_t length)
{
	uint8_t checksum = 0;
	int32_t i = 0;

	// Generate checksum
	for (i = 0; i < length - 1; i++) {
		checksum += buf[i + 1];
	}
	checksum = (~checksum + 1);

	// Compare ckecksum and dump fail data
	if (checksum != buf[length]) {
		pr_warn_ratelimited("NVT-ts: bad point checksum: got=%02x expected=%02x\n",
				    buf[length], checksum);
		return -1;
	}

	return 0;
}
#endif /* POINT_DATA_CHECKSUM */

/* Called with the SPI mutex held by the IRQ thread. Never wait for that IRQ. */
static void nvt_request_recovery(int error)
{
	pr_warn_ratelimited("NVT-ts: recovery requested: error=%d reset_byte=%02x attempts=%u/%u\n", error, ts->recovery_reset_byte, ts->recovery_attempts, NVT_LIUQIN_MAX_RECOVERIES);
	ts->last_fw_error = error;
	ts->reset_packets++;
	ts->firmware_loaded = false;
	ts->consecutive_reset_packets = 0;
	if (error != -EILSEQ)
		ts->recovery_reset_byte = 0;
	bTouchIsAwake = 0;
	nvt_mask_irq_nosync();
	release_touch_event();
	release_pen_event();
	if (!nvt_liuqin_recovery_allowed(ts->stopping, ts->panel_on,
					ts->recovery_attempts)) {
		NVT_ERR("touch stopped: recovery budget exhausted (error=%d)\n", error);
		return;
	}
	if (!ts->recovery_pending) {
		ts->recovery_pending = true;
		queue_delayed_work(ts->event_wq, &nvt_reinit_work,
				   msecs_to_jiffies(error == -EILSEQ ? 15 : 300));
	}
}

/* Called with the SPI mutex held. Skip every reset report as a non-event,
 * but preserve the stock confirmation threshold before requesting recovery.
 */
static bool nvt_handle_reset_report_locked(u8 *point_data, u16 report_length)
{
	bool signature = nvt_liuqin_reset_signature(point_data);
	bool confirmed = nvt_wdt_fw_recovery(point_data);

	if (!signature)
		return false;
	ts->reset_signature_packets++;
	nvt_liuqin_capture_report(&ts->first_reset_report, point_data,
				report_length, -EILSEQ, ts->firmware_attempts);
	if (confirmed) {
		static unsigned long last_hist_dump;
		if (ts->mmap && (!last_hist_dump || time_after(jiffies, last_hist_dump + 2 * HZ))) {
			u8 hist[65];
			int hi;
			last_hist_dump = jiffies;
			if (ts->mmap->MMAP_HISTORY_EVENT0 &&
			    !nvt_set_page(ts->mmap->MMAP_HISTORY_EVENT0)) {
				memset(hist, 0, sizeof(hist));
				hist[0] = (u8)(ts->mmap->MMAP_HISTORY_EVENT0 & 0x7F);
				if (!CTP_SPI_READ(ts->client, hist, sizeof(hist))) {
					for (hi = 0; hi < 4; hi++)
						pr_warn("NVT-ts: fw_hist0[%02x]=%*ph\n", hi * 16, 16, hist + 1 + hi * 16);
				}
			}
			if (ts->mmap->MMAP_HISTORY_EVENT1 &&
			    !nvt_set_page(ts->mmap->MMAP_HISTORY_EVENT1)) {
				memset(hist, 0, sizeof(hist));
				hist[0] = (u8)(ts->mmap->MMAP_HISTORY_EVENT1 & 0x7F);
				if (!CTP_SPI_READ(ts->client, hist, sizeof(hist))) {
					for (hi = 0; hi < 4; hi++)
						pr_warn("NVT-ts: fw_hist1[%02x]=%*ph\n", hi * 16, 16, hist + 1 + hi * 16);
				}
			}
			nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
			pr_warn("NVT-ts: fw_pkt[00]=%*ph fw_pkt[40]=%*ph\n",
				16, point_data + 1, 16, point_data + 65);
		}
		nvt_liuqin_capture_report(&ts->confirmed_reset_report, point_data,
					report_length, -EILSEQ, ts->firmware_attempts);
		ts->recovery_reset_byte = point_data[1];
		nvt_request_recovery(-EILSEQ);
	}
	return true;
}

/* Stock resume enables IRQ before the 35-ms pen resend. Sleep outside the SPI
 * mutex so the report handler can run, then serialize the actual mailbox IO.
 * The control mutex is held by the boot/recovery caller throughout.
 */
static void nvt_pen_verify_work_fn(struct work_struct *work)
{
	int ret;
	if (!ts || !ts->pen_support) return;
	mutex_lock(&ts->lock);
	if (ts->stopping || !ts->panel_on || !ts->firmware_loaded || ts->recovery_pending) {
		mutex_unlock(&ts->lock);
		return;
	}
	ret = nvt_write_pen_state_locked();
	if (ret == -ETIMEDOUT && ts->pen_verify_retries < 4) {
		ts->pen_verify_retries++;
		mod_delayed_work(ts->event_wq, &ts->pen_verify_work, msecs_to_jiffies(300));
	}
	mutex_unlock(&ts->lock);
}

static int nvt_restore_pen_after_irq(void)
{
	int ret;
	if (!ts->pen_support) return 0;
	msleep(35);
	mutex_lock(&ts->lock);
	if (ts->stopping || !ts->panel_on) {
		ret = -EHOSTDOWN;
		nvt_request_recovery(ret);
	} else if (!ts->firmware_loaded || ts->recovery_pending) {
		ret = ts->last_fw_error ? ts->last_fw_error : -EAGAIN;
	} else {
		ts->pen_verify_retries = 0;
		ret = nvt_write_pen_state_locked();
		if (ret == -ETIMEDOUT) {
			ts->pen_verify_retries = 1;
			mod_delayed_work(ts->event_wq, &ts->pen_verify_work, msecs_to_jiffies(250));
			ret = 0;
		} else if (ret) {
			nvt_request_recovery(ret);
		}
		ts->is_usb_exist = -1;
		if (ts->event_wq)
			queue_work(ts->event_wq, &ts->power_supply_work);
	}
	mutex_unlock(&ts->lock);
	return ret;
}

/* The original confirmed-FE path writes AA, not an engineering or CRC escape
 * reset. Keep it in the drained, bounded recovery worker and check its result.
 */
static int nvt_confirmed_reset_idle_locked(u8 reset_byte)
{
	int ret;

	if (reset_byte != 0xfe)
		return 0;
	if (ts->stopping || !ts->panel_on)
		return -EHOSTDOWN;
	ret = nvt_write_addr(ts->swrst_sif_addr, 0xaa);
	if (ret)
		return ret;
	msleep(15);
	return ts->stopping || !ts->panel_on ? -EHOSTDOWN : 0;
}

/*******************************************************
Description:
	Novatek touchscreen work function.

return:
	n.a.
*******************************************************/
static irqreturn_t nvt_ts_work_func(int irq, void *data)
{
	int32_t ret = -1;
	uint8_t point_data[POINT_DATA_LEN + PEN_DATA_LEN + 1 + DUMMY_BYTES] = {0};
	u16 report_length = POINT_DATA_LEN + 1;
	uint32_t position = 0;
	uint32_t input_x = 0;
	uint32_t input_y = 0;
	uint32_t input_w = 0;
	uint32_t input_p = 0;
	uint8_t input_id = 0;
#if MT_PROTOCOL_B
	uint8_t press_id[TOUCH_MAX_FINGER_NUM] = {0};
#endif /* MT_PROTOCOL_B */
	int32_t i = 0;
	int32_t finger_cnt = 0;
	uint8_t pen_format_id = 0;
	uint32_t pen_x = 0;
	uint32_t pen_y = 0;
	uint32_t pen_pressure = 0;
	uint32_t pen_distance = 0;
	int8_t pen_tilt_x = 0;
	int8_t pen_tilt_y = 0;
	uint32_t pen_btn1 = 0;
	uint32_t pen_btn2 = 0;
	uint32_t pen_battery = 0;

#if WAKEUP_GESTURE
	if (bTouchIsAwake == 0) {
		pm_wakeup_event(&ts->input_dev->dev, 500);
	}
#endif

	touch_irq_boost();
	lpm_disable_for_dev(true, 0x1);

	mutex_lock(&ts->lock);
	if (ts->stopping || !ts->firmware_loaded || (!ts->panel_on && !READ_ONCE(ts->db_wakeup))) {
		nvt_mask_irq_nosync();
		goto XFER_ERROR;
	}

	if (ts->dev_pm_suspend) {
		ret = wait_for_completion_timeout(&ts->dev_pm_suspend_completion, msecs_to_jiffies(500));
		if (!ret) {
			NVT_ERR("system(spi) can't finished resuming procedure, skip it\n");
			goto XFER_ERROR;
		}
	}

	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret) {
		nvt_request_recovery(ret);
		goto XFER_ERROR;
	}
#if !NVT_SUPER_RESOLUTION_N
	if (ts->pen_support)
		report_length += PEN_DATA_LEN;
#endif
	ret = CTP_SPI_READ(ts->client, point_data, report_length);
	if (ret < 0) {
		nvt_request_recovery(ret);
		goto XFER_ERROR;
	}
	if (bTouchIsAwake == 0)
		pr_info_ratelimited("NVT-ts: lp_irq pkt=%02x %02x %02x %02x %02x\n",
			point_data[1], point_data[2], point_data[3], point_data[4], point_data[5]);
/*
	//--- dump SPI buf ---
	for (i = 0; i < 10; i++) {
		printk("%02X %02X %02X %02X %02X %02X  ",
			point_data[1+i*6], point_data[2+i*6], point_data[3+i*6], point_data[4+i*6], point_data[5+i*6], point_data[6+i*6]);
	}
	printk("\n");
*/

#if NVT_TOUCH_WDT_RECOVERY
	/* Reset signatures are never contacts, even before confirmation. */
	if (nvt_handle_reset_report_locked(point_data, report_length)) {
		goto XFER_ERROR;
	}
#endif /* #if NVT_TOUCH_WDT_RECOVERY */

	/* ESD protect by FW handshake: 0x77x6 is normal alive heartbeat (matches stock). */
	if (nvt_fw_recovery(point_data)) {
		ts->esd_heartbeat_packets++;
#if NVT_TOUCH_ESD_PROTECT
		nvt_esd_check_enable(true);
#endif
		goto XFER_ERROR;
	}

#if POINT_DATA_CHECKSUM
   if (POINT_DATA_LEN >= POINT_DATA_CHECKSUM_LEN) {
         ret = nvt_ts_point_data_checksum(point_data, POINT_DATA_CHECKSUM_LEN);
         if (ret) {
			nvt_liuqin_capture_report(&ts->first_bad_report, point_data,
					report_length, -EBADMSG, ts->firmware_attempts);
			ts->bad_packets++;
			if (++ts->consecutive_bad_packets >= 16)
				nvt_request_recovery(-EBADMSG);
            goto XFER_ERROR;
       }
   }
#endif /* POINT_DATA_CHECKSUM */
	ts->valid_packets++;
	ts->consecutive_bad_packets = 0;

#if WAKEUP_GESTURE
	if (bTouchIsAwake == 0) {
		pm_wakeup_event(&ts->input_dev->dev, 5000);
		input_id = (uint8_t)(point_data[1] >> 3);
		nvt_ts_wakeup_gesture_report(input_id, point_data);
		if (ts->pen_support) {
			pen_format_id = point_data[66];
			nvt_ts_pen_gesture_report(pen_format_id);
		}
		mutex_unlock(&ts->lock);
		lpm_disable_for_dev(false, 0x1);
		return IRQ_HANDLED;
	}
#endif

	finger_cnt = 0;

	for (i = 0; i < ts->max_touch_num; i++) {
		position = 1 + 6 * i;
		input_id = (uint8_t)(point_data[position + 0] >> 3);
		if ((input_id == 0) || (input_id > ts->max_touch_num))
			continue;

		if (((point_data[position] & 0x07) == 0x01) || ((point_data[position] & 0x07) == 0x02)) {	//finger down (enter & moving)
#if NVT_TOUCH_ESD_PROTECT
			/* update interrupt timer */
			irq_timer = jiffies;
#endif /* #if NVT_TOUCH_ESD_PROTECT */
#if NVT_SUPER_RESOLUTION_N
			ret = nvt_liuqin_contact(point_data, i, ts->abs_x_max,
						ts->abs_y_max, &input_x, &input_y);
			if (ret)
				continue;
			input_w = (uint32_t)(point_data[position + 5]);
			if (input_w == 0)
				input_w = 1;
			input_p = (uint32_t)(point_data[1 + 98 + i]);
			if (input_p == 0)
				input_p = 1;
#else /* #if NVT_SUPER_RESOLUTION_N */
			input_x = (uint32_t)(point_data[position + 1] << 4) + (uint32_t) (point_data[position + 3] >> 4);
			input_y = (uint32_t)(point_data[position + 2] << 4) + (uint32_t) (point_data[position + 3] & 0x0F);
			if ((input_x < 0) || (input_y < 0))
				continue;
			if ((input_x > ts->abs_x_max - 1) || (input_y > ts->abs_y_max - 1))
				continue;
			input_w = (uint32_t)(point_data[position + 4]);
			if (input_w == 0)
				input_w = 1;
			if (i < 2) {
				input_p = (uint32_t)(point_data[position + 5]) + (uint32_t)(point_data[i + 63] << 8);
				if (input_p > TOUCH_FORCE_NUM)
					input_p = TOUCH_FORCE_NUM;
			} else {
				input_p = (uint32_t)(point_data[position + 5]);
			}
			if (input_p == 0)
				input_p = 1;
#endif /* #if NVT_SUPER_RESOLUTION_N */

#if MT_PROTOCOL_B
			press_id[input_id - 1] = 1;
			input_mt_slot(ts->input_dev, input_id - 1);
			input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, true);
#else /* MT_PROTOCOL_B */
			input_report_abs(ts->input_dev, ABS_MT_TRACKING_ID, input_id - 1);
			input_report_key(ts->input_dev, BTN_TOUCH, 1);
#endif /* MT_PROTOCOL_B */

			/* LIUQIN: configurable orientation mapping. */
			{
				uint32_t dx = input_x, dy = input_y;

				if (nvt_transform & 1) {
					dx = input_y;
					dy = input_x;
				}
				if (nvt_transform & 2)
					dx = ((nvt_transform & 1) ?
						(ts->abs_y_max * NVT_SUPER_RESOLUTION_N - 1) :
						(ts->abs_x_max * NVT_SUPER_RESOLUTION_N - 1)) - dx;
				if (nvt_transform & 4)
					dy = ((nvt_transform & 1) ?
						(ts->abs_x_max * NVT_SUPER_RESOLUTION_N - 1) :
						(ts->abs_y_max * NVT_SUPER_RESOLUTION_N - 1)) - dy;

				input_report_abs(ts->input_dev, ABS_MT_POSITION_X, dx);
				input_report_abs(ts->input_dev, ABS_MT_POSITION_Y, dy);
			}
#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
			if (TOUCH_MAJOR_MAX_VALUE == input_w) {
				input_w = TOUCH_MAJOR_MAX_VALUE + 1;
				NVT_LOG("palm event detected");
			}
#endif //CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
			input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, input_w);
			input_report_abs(ts->input_dev, ABS_MT_PRESSURE, input_p);

#if MT_PROTOCOL_B
#else /* MT_PROTOCOL_B */
			input_mt_sync(ts->input_dev);
#endif /* MT_PROTOCOL_B */

			finger_cnt++;
		}
	}

#if MT_PROTOCOL_B
	for (i = 0; i < ts->max_touch_num; i++) {
		if (press_id[i] != 1) {
			input_mt_slot(ts->input_dev, i);
			input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0);
			input_report_abs(ts->input_dev, ABS_MT_PRESSURE, 0);
			input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, false);
		}
	}

	input_report_key(ts->input_dev, BTN_TOUCH, (finger_cnt > 0));
#else /* MT_PROTOCOL_B */
	if (finger_cnt == 0) {
		input_report_key(ts->input_dev, BTN_TOUCH, 0);
		input_mt_sync(ts->input_dev);
	}
#endif /* MT_PROTOCOL_B */

#if TOUCH_KEY_NUM > 0
	if (point_data[61] == 0xF8) {
#if NVT_TOUCH_ESD_PROTECT
		/* update interrupt timer */
		irq_timer = jiffies;
#endif /* #if NVT_TOUCH_ESD_PROTECT */
		for (i = 0; i < ts->max_button_num; i++) {
			input_report_key(ts->input_dev, touch_key_array[i], ((point_data[62] >> i) & 0x01));
		}
	} else {
		for (i = 0; i < ts->max_button_num; i++) {
			input_report_key(ts->input_dev, touch_key_array[i], 0);
		}
	}
#endif

	input_sync(ts->input_dev);

	if (ts->pen_support && ts->pen_input_dev_enable) {
/*
		//--- dump pen buf ---
		printk("%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n",
			point_data[66], point_data[67], point_data[68], point_data[69], point_data[70],
			point_data[71], point_data[72], point_data[73], point_data[74], point_data[75],
			point_data[76], point_data[77], point_data[78], point_data[79]);
*/
#if CHECK_PEN_DATA_CHECKSUM
		if (nvt_ts_pen_data_checksum(&point_data[66], PEN_DATA_LEN)) {
			// pen data packet checksum not match, skip it
			goto XFER_ERROR;
		}
#endif // #if CHECK_PEN_DATA_CHECKSUM

		// parse and handle pen report
		pen_format_id = point_data[66];
		if (pen_format_id != 0xFF) {
			if (pen_format_id == 0x01) {
				ts->pen_pkt_01++;
				// report pen data
				pen_x = (uint32_t)(point_data[67] << 8) + (uint32_t)(point_data[68]);
				pen_y = (uint32_t)(point_data[69] << 8) + (uint32_t)(point_data[70]);
				pen_pressure = (uint32_t)(point_data[71] << 8) + (uint32_t)(point_data[72]);
				if (pen_pressure > PEN_PRESSURE_MAX) pen_pressure = PEN_PRESSURE_MAX;
				pen_distance = (uint32_t)(point_data[75] << 8) + (uint32_t)(point_data[76]);
				pen_pressure = nvt_pen_pressure_deglitch(ts, pen_pressure, pen_distance);
				ts->pen_p_last = pen_pressure;
				if (pen_pressure > ts->pen_p_max) ts->pen_p_max = pen_pressure;
				pen_tilt_x = (int32_t)(int8_t)point_data[73];
				pen_tilt_y = (int32_t)(int8_t)point_data[74];
				pen_btn1 = (uint32_t)(point_data[77] & 0x01);
				pen_btn2 = (uint32_t)((point_data[77] >> 1) & 0x01);
				pen_battery = (uint32_t)point_data[78];
//				printk("x=%d,y=%d,p=%d,tx=%d,ty=%d,d=%d,b1=%d,b2=%d,bat=%d\n", pen_x, pen_y, pen_pressure,
//						pen_tilt_x, pen_tilt_y, pen_distance, pen_btn1, pen_btn2, pen_battery);

				input_report_abs(ts->pen_input_dev, ABS_X, pen_x);
				input_report_abs(ts->pen_input_dev, ABS_Y, pen_y);
				input_report_abs(ts->pen_input_dev, ABS_PRESSURE, pen_pressure);
				input_report_key(ts->pen_input_dev, BTN_TOUCH, !!pen_pressure);
				input_report_abs(ts->pen_input_dev, ABS_TILT_X, pen_tilt_x);
				input_report_abs(ts->pen_input_dev, ABS_TILT_Y, pen_tilt_y);
				input_report_abs(ts->pen_input_dev, ABS_DISTANCE, pen_distance);
				input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, !!pen_distance || !!pen_pressure);
				// TBD: pen battery event report
				// NVT_LOG("pen_battery=%d\n", pen_battery);
			} else if (pen_format_id == 0xF0) {
				ts->pen_pkt_f0++;
			} else {
				ts->pen_pkt_unk++;
				NVT_ERR("Unknown pen format id!\n");
				goto XFER_ERROR;
			}
		} else { // pen_format_id = 0xFF, i.e. no pen present
			ts->pen_pkt_ff++;
			nvt_pen_pressure_reset(ts);
			/* Stock releases the full pen state, including coordinates,
			 * on lift.  Keep that order so hover consumers see the same
			 * final state as the vendor driver.
			 */
			input_report_abs(ts->pen_input_dev, ABS_X, 0);
			input_report_abs(ts->pen_input_dev, ABS_Y, 0);
			input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 0);
			input_report_abs(ts->pen_input_dev, ABS_TILT_X, 0);
			input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 0);
			input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 0);
			input_report_key(ts->pen_input_dev, BTN_TOUCH, 0);
			input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 0);
		}

		input_sync(ts->pen_input_dev);
	} /* if (ts->pen_support) */

XFER_ERROR:

	mutex_unlock(&ts->lock);
	lpm_disable_for_dev(false, 0x1);
	return IRQ_HANDLED;
}


/*******************************************************
Description:
	Novatek touchscreen check chip version trim function.

return:
	Executive outcomes. 0---NVT IC. -1---not NVT IC.
*******************************************************/
static int32_t nvt_ts_check_chip_ver_trim(struct nvt_ts_hw_reg_addr_info hw_regs)
{
	uint8_t buf[8] = {0};
	int32_t retry = 0;
	int32_t list = 0;
	int32_t i = 0;
	int32_t found_nvt_chip = 0;
	int32_t ret = -1;
	uint8_t enb_casc = 0;

	/* hw reg mapping */
	ts->chip_ver_trim_addr = hw_regs.chip_ver_trim_addr;
	ts->swrst_sif_addr = hw_regs.swrst_sif_addr;
	ts->crc_err_flag_addr = hw_regs.crc_err_flag_addr;

	NVT_LOG("check chip ver trim with chip_ver_trim_addr=0x%06x, "
			"swrst_sif_addr=0x%06x, crc_err_flag_addr=0x%06x\n",
			ts->chip_ver_trim_addr, ts->swrst_sif_addr, ts->crc_err_flag_addr);

	//---Check for 5 times---
	for (retry = 5; retry > 0; retry--) {

		ret = nvt_bootloader_reset();
		if (ret)
			return ret;

		ret = nvt_set_page(ts->chip_ver_trim_addr);
		if (ret)
			return ret;

		buf[0] = ts->chip_ver_trim_addr & 0x7F;
		buf[1] = 0x00;
		buf[2] = 0x00;
		buf[3] = 0x00;
		buf[4] = 0x00;
		buf[5] = 0x00;
		buf[6] = 0x00;
		ret = CTP_SPI_WRITE(ts->client, buf, 7);
		if (ret)
			return ret;

		buf[0] = ts->chip_ver_trim_addr & 0x7F;
		buf[1] = 0x00;
		buf[2] = 0x00;
		buf[3] = 0x00;
		buf[4] = 0x00;
		buf[5] = 0x00;
		buf[6] = 0x00;
		ret = CTP_SPI_READ(ts->client, buf, 7);
		if (ret)
			return ret;
		NVT_LOG("buf[1]=0x%02X, buf[2]=0x%02X, buf[3]=0x%02X, buf[4]=0x%02X, buf[5]=0x%02X, buf[6]=0x%02X\n",
			buf[1], buf[2], buf[3], buf[4], buf[5], buf[6]);

		// compare read chip id on supported list
		for (list = 0; list < (sizeof(trim_id_table) / sizeof(struct nvt_ts_trim_id_table)); list++) {
			found_nvt_chip = 0;

			// compare each byte
			for (i = 0; i < NVT_ID_BYTE_MAX; i++) {
				if (trim_id_table[list].mask[i]) {
					if (buf[i + 1] != trim_id_table[list].id[i])
						break;
				}
			}

			if (i == NVT_ID_BYTE_MAX) {
				found_nvt_chip = 1;
			}

			if (found_nvt_chip) {
				NVT_LOG("This is NVT touch IC\n");
				if (trim_id_table[list].mmap->ENB_CASC_REG.addr) {
					/* check single or cascade */
					nvt_read_reg(trim_id_table[list].mmap->ENB_CASC_REG, &enb_casc);
					/* NVT_LOG("ENB_CASC=0x%02X\n", enb_casc); */
					if (enb_casc & 0x01) {
						NVT_LOG("Single Chip\n");
						ts->mmap = trim_id_table[list].mmap;
					} else {
						NVT_LOG("Cascade Chip\n");
						ts->mmap = trim_id_table[list].mmap_casc;
					}
				} else {
					/* for chip that do not have ENB_CASC */
					ts->mmap = trim_id_table[list].mmap;
				}
				ts->hw_crc = trim_id_table[list].hwinfo->hw_crc;
				ts->auto_copy = trim_id_table[list].hwinfo->auto_copy;

				/* hw reg re-mapping */
				ts->chip_ver_trim_addr = trim_id_table[list].hwinfo->hw_regs->chip_ver_trim_addr;
				ts->swrst_sif_addr = trim_id_table[list].hwinfo->hw_regs->swrst_sif_addr;
				ts->crc_err_flag_addr = trim_id_table[list].hwinfo->hw_regs->crc_err_flag_addr;

				NVT_LOG("set reg chip_ver_trim_addr=0x%06x, "
						"swrst_sif_addr=0x%06x, crc_err_flag_addr=0x%06x\n",
						ts->chip_ver_trim_addr, ts->swrst_sif_addr, ts->crc_err_flag_addr);

				ret = 0;
				goto out;
			} else {
				ts->mmap = NULL;
				ret = -1;
			}
		}

		msleep(10);
	}

out:
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen check chip version trim loop
	function. Check chip version trim via hw regs table.

return:
	Executive outcomes. 0---NVT IC. -1---not NVT IC.
*******************************************************/
static int32_t nvt_ts_check_chip_ver_trim_loop(void) {
    uint8_t i = 0;
	int32_t ret = 0;

	struct nvt_ts_hw_reg_addr_info hw_regs_table[] = {
		hw_reg_addr_info,
		hw_reg_addr_info_old_w_isp,
		hw_reg_addr_info_legacy_w_isp
	};

    for (i = 0; i < (sizeof(hw_regs_table) / sizeof(struct nvt_ts_hw_reg_addr_info)); i++) {
        //---check chip version trim---
        ret = nvt_ts_check_chip_ver_trim(hw_regs_table[i]);
		if (!ret) {
			break;
		}
    }

	return ret;
}

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
static int nvt_ts_check_dt(struct device_node *np)
{
	int i;
	int count;
	struct device_node *node;
	struct drm_panel *panel;

	count = of_count_phandle_with_args(np, "panel", NULL);
	if (count <= 0)
		return 0;

	for (i = 0; i < count; i++) {
		node = of_parse_phandle(np, "panel", i);
		panel = of_drm_find_panel(node);
		of_node_put(node);
		if (!IS_ERR(panel)) {
			active_panel = panel;
			return 0;
		}
	}

	return PTR_ERR(panel);
}
#endif

#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
static struct xiaomi_touch_interface xiaomi_touch_interfaces;

static void nvt_init_touchmode_data(void)
{
	int i;

	NVT_LOG("%s,ENTER\n", __func__);
	/* Touch Game Mode Switch */
	xiaomi_touch_interfaces.touch_mode[Touch_Game_Mode][GET_MAX_VALUE] = 1;
	xiaomi_touch_interfaces.touch_mode[Touch_Game_Mode][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Game_Mode][GET_DEF_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Game_Mode][SET_CUR_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Game_Mode][GET_CUR_VALUE] = 0;

	/* Acitve Mode */
	xiaomi_touch_interfaces.touch_mode[Touch_Active_MODE][GET_MAX_VALUE] = 1;
	xiaomi_touch_interfaces.touch_mode[Touch_Active_MODE][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Active_MODE][GET_DEF_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Active_MODE][SET_CUR_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Active_MODE][GET_CUR_VALUE] = 0;

	/* Tap Sensivity */
	xiaomi_touch_interfaces.touch_mode[Touch_UP_THRESHOLD][GET_MAX_VALUE] = 4;
	xiaomi_touch_interfaces.touch_mode[Touch_UP_THRESHOLD][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_UP_THRESHOLD][GET_DEF_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_UP_THRESHOLD][SET_CUR_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_UP_THRESHOLD][GET_CUR_VALUE] = 2;

	/* Touch Tolerance */
	xiaomi_touch_interfaces.touch_mode[Touch_Tolerance][GET_MAX_VALUE] = 4;
	xiaomi_touch_interfaces.touch_mode[Touch_Tolerance][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Tolerance][GET_DEF_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Tolerance][SET_CUR_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Tolerance][GET_CUR_VALUE] = 2;

	/* Touch Aim Sensitivity */
	xiaomi_touch_interfaces.touch_mode[Touch_Aim_Sensitivity][GET_MAX_VALUE] = 4;
	xiaomi_touch_interfaces.touch_mode[Touch_Aim_Sensitivity][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Aim_Sensitivity][GET_DEF_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Aim_Sensitivity][SET_CUR_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Aim_Sensitivity][GET_CUR_VALUE] = 2;

	/* [Touch Tap Stability */
	xiaomi_touch_interfaces.touch_mode[Touch_Tap_Stability][GET_MAX_VALUE] = 4;
	xiaomi_touch_interfaces.touch_mode[Touch_Tap_Stability][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Tap_Stability][GET_DEF_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Tap_Stability][SET_CUR_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Tap_Stability][GET_CUR_VALUE] = 2;

	xiaomi_touch_interfaces.touch_mode[Touch_Expert_Mode][GET_MAX_VALUE] = 3;
	xiaomi_touch_interfaces.touch_mode[Touch_Expert_Mode][GET_MIN_VALUE] = 1;
	xiaomi_touch_interfaces.touch_mode[Touch_Expert_Mode][GET_DEF_VALUE] = 1;
	xiaomi_touch_interfaces.touch_mode[Touch_Expert_Mode][SET_CUR_VALUE] = 1;
	xiaomi_touch_interfaces.touch_mode[Touch_Expert_Mode][GET_CUR_VALUE] = 1;

	/* Panel orientation*/
	xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_MAX_VALUE] = 3;
	xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_DEF_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][SET_CUR_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_CUR_VALUE] = 0;

	/* Edge filter area*/
	xiaomi_touch_interfaces.touch_mode[Touch_Edge_Filter][GET_MAX_VALUE] = 3;
	xiaomi_touch_interfaces.touch_mode[Touch_Edge_Filter][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Edge_Filter][GET_DEF_VALUE] = 2;
	xiaomi_touch_interfaces.touch_mode[Touch_Edge_Filter][SET_CUR_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Edge_Filter][GET_CUR_VALUE] = 0;

	/* Resist RF interference*/
	xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_MAX_VALUE] = 1;
	xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_MIN_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_DEF_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][SET_CUR_VALUE] = 0;
	xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_CUR_VALUE] = 0;

	for (i = 0; i < Touch_Mode_NUM; i++) {
		NVT_LOG("mode:%d, set cur:%d, get cur:%d, def:%d min:%d max:%d\n",
			i,
			xiaomi_touch_interfaces.touch_mode[i][SET_CUR_VALUE],
			xiaomi_touch_interfaces.touch_mode[i][GET_CUR_VALUE],
			xiaomi_touch_interfaces.touch_mode[i][GET_DEF_VALUE],
			xiaomi_touch_interfaces.touch_mode[i][GET_MIN_VALUE],
			xiaomi_touch_interfaces.touch_mode[i][GET_MAX_VALUE]);
	}

	return;
}

static int nvt_touchfeature_cmd_xsfer(uint8_t *touchfeature)
{
	int ret;
	uint8_t buf[8] = {0};

	NVT_LOG("++\n");
	NVT_LOG("cmd xsfer:%02x, %02x", touchfeature[0], touchfeature[1]);
	/* ---set xdata index to EVENT BUF ADDR--- */
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0) {
		NVT_ERR("Set event buffer index fail!\n");
		goto nvt_touchfeature_cmd_xsfer_out;
	}

	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = touchfeature[0];
	buf[2] = touchfeature[1];

	ret = CTP_SPI_WRITE(ts->client, buf, 3);
	if (ret < 0) {
		NVT_ERR("Write sensitivity switch command fail!\n");
		goto nvt_touchfeature_cmd_xsfer_out;
	}

nvt_touchfeature_cmd_xsfer_out:
	NVT_LOG("--\n");
	return ret;
}

static int nvt_touchfeature_set(uint8_t *touchfeature)
{
	int ret;
	if (mutex_lock_interruptible(&ts->lock)) {
		return -ERESTARTSYS;
	}

#if NVT_TOUCH_ESD_PROTECT
	nvt_esd_check_enable(false);
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	ret = nvt_touchfeature_cmd_xsfer(touchfeature);
	if (ret < 0)
		NVT_ERR("send cmd via SPI failed, errno:%d", ret);

	mutex_unlock(&ts->lock);
	msleep(35);
	return ret;
}

#define PANEL_ORIENTATION_DEGREE_0		0	/* normal portrait orientation */
#define PANEL_ORIENTATION_DEGREE_90		1	/* anticlockwise 90 degrees */
#define PANEL_ORIENTATION_DEGREE_180	2	/* anticlockwise 180 degrees */
#define PANEL_ORIENTATION_DEGREE_270	3	/* anticlockwise 270 degrees */

static void update_touchfeature_value_work(struct work_struct *work) {
	uint8_t ret = 0;
	uint8_t i = 0;
	uint8_t nvt_game_value[2] = {0};
	int size = 6;
	enum MODE_TYPE mode_type[6] = {Touch_Game_Mode, Touch_UP_THRESHOLD, Touch_Tolerance, Touch_Tap_Stability,
				Touch_Aim_Sensitivity, Touch_Edge_Filter};
	uint8_t touchfeature_addr[6] = {0x7A, 0x71, 0x78, 0x70, 0x79, 0x72};
	uint8_t temp_set_value;
	uint8_t temp_get_value;

	NVT_LOG("enter");
	for (i = 0; i < size; i++) {
		temp_get_value = xiaomi_touch_interfaces.touch_mode[mode_type[i]][GET_CUR_VALUE];
		temp_set_value = xiaomi_touch_interfaces.touch_mode[mode_type[i]][SET_CUR_VALUE];
		if (temp_get_value == temp_set_value)
			continue;
		nvt_game_value[0] = touchfeature_addr[i];
		nvt_game_value[1] = temp_set_value;
		ret = nvt_touchfeature_set(nvt_game_value);
		msleep(40);
		if (ret < 0) {
			NVT_ERR("change game mode fail, mode is %d", mode_type[i]);
			return;
		}
		xiaomi_touch_interfaces.touch_mode[mode_type[i]][GET_CUR_VALUE] = temp_set_value;
		if (mode_type[i] == Touch_Game_Mode) {
			ts->game_mode_enable = temp_set_value;
			switch_pen_input_device();
		}
		NVT_LOG("set mode:%d = %d", mode_type[i], temp_set_value);
	}
	/* orientation set */
	temp_get_value = xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_CUR_VALUE];
	temp_set_value = xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][SET_CUR_VALUE];
	if (temp_get_value != temp_set_value) {
		if (temp_set_value == PANEL_ORIENTATION_DEGREE_0) {
			nvt_game_value[0] = 0xBA;
		} else if (temp_set_value == PANEL_ORIENTATION_DEGREE_90) {
			nvt_game_value[0] = 0xBC;
		} else if (temp_set_value == PANEL_ORIENTATION_DEGREE_270) {
			nvt_game_value[0] = 0xBB;
		} else if (temp_set_value == PANEL_ORIENTATION_DEGREE_180) {
			nvt_game_value[0] = 0xBD;
		}
		nvt_game_value[1] = 0;
		ret = nvt_touchfeature_set(nvt_game_value);
		if (ret < 0) {
			NVT_ERR("change panel orientation mode fail");
			return;
		}
		xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_CUR_VALUE] = temp_set_value;
		NVT_LOG("set mode:%d = %d", Touch_Panel_Orientation, temp_set_value);
	}

	/* RF set */
	temp_get_value = xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_CUR_VALUE];
	temp_set_value = xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][SET_CUR_VALUE];
	if (temp_get_value != temp_set_value) {
		if (temp_set_value == 0) {
			nvt_game_value[0] = 0x76;
		} else if (temp_set_value == 1) {
			nvt_game_value[0] = 0x75;
		}
		nvt_game_value[1] = 0;
		ret = nvt_touchfeature_set(nvt_game_value);
		if (ret < 0) {
			NVT_ERR("change panel RF mode fail");
			return;
		}
		xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_CUR_VALUE] = temp_set_value;
		NVT_LOG("set mode:%d = %d", Touch_Resist_RF, temp_set_value);
	}
	NVT_LOG("exit");
}

static void nvt_set_gesture_mode()
{
	NVT_LOG("%s double click wakeup", ts->db_wakeup ? "ENABLE" : "DISABLE");
	if (ts->ic_state <= NVT_IC_SUSPEND_OUT && ts->ic_state != NVT_IC_INIT ) {
		ts->gesture_command_delayed = ts->db_wakeup;
		NVT_LOG("Panel off, don't set dbclick gesture flag util panel on");
		ts->db_wakeup = 0;
	} else  if (ts->ic_state >= NVT_IC_RESUME_IN){
		dsi_panel_doubleclick_enable(!!ts->db_wakeup);
	}
}

static int nvt_set_cur_value(int nvt_mode, int nvt_value)
{
	if (nvt_mode >= Touch_Mode_NUM && nvt_mode < 0) {
		NVT_ERR("%s, nvt mode is error:%d", __func__, nvt_mode);
		return -EINVAL;
	}

	NVT_LOG("mode:%d, value:%d", nvt_mode, nvt_value);
	if (nvt_mode == Touch_Doubletap_Mode && ts && nvt_value >= 0) {
		ts-> db_wakeup = nvt_value ? (ts-> db_wakeup | 0x01) : (ts-> db_wakeup & 0xFE);
		nvt_set_gesture_mode();
		return 0;
	} else if (nvt_mode == Touch_Pen_ENABLE && ts && nvt_value >= 0) {
#if defined(NVT_PEN_CONNECT_STRATEGY)
		if(!!(nvt_value >> 4)) {
			/* connect logic */
			if((nvt_value & 0x0F) == 2){
				ts->pen_count ++ ;
			} else if((nvt_value & 0x0F) == 1) {
				ts->pen_shield_flag = 1;//shield K81P
				NVT_LOG("Xiaomi stylus Generation one connect, sheild pen connection");
			}
		} else {
			/* disconnect logic */
			if((nvt_value & 0x0F) == 2){
				ts->pen_count -- ;
			} else if((nvt_value & 0x0F) == 1) {
				ts->pen_shield_flag = 0;//open it
				NVT_LOG("Xiaomi stylus Generation one disconnect, open pen connection");
			}
		}

		if(ts->pen_shield_flag){
			/* sheild pen connection */
			ts->pen_bluetooth_connect = 0;
		} else {
			if(!!ts->pen_count){
				/* M81P connect num >= 1 */
				ts->pen_bluetooth_connect = 1;
			} else {
				/* M81P connect num = 0 */
				ts->pen_bluetooth_connect = 0;
			}

		}
		ts->db_wakeup = ts->db_wakeup & 0xFD; /* close off screen short hand by defalut */
		dsi_panel_doubleclick_enable(!!ts->db_wakeup);
		NVT_LOG("nvt_value is 0x%02X, pen status is %s, pen id is %d, pen_bluetooth_connect is %d, pen_count is %d, db_wakeup is 0x%02X",
					nvt_value, (nvt_value >> 4) ? "connect":"disconnct", nvt_value & 0x0F, ts->pen_bluetooth_connect, ts->pen_count, ts->db_wakeup);
#endif

		switch_pen_input_device();
		release_pen_event();
		return 0;
	}

	if (nvt_value > xiaomi_touch_interfaces.touch_mode[nvt_mode][GET_MAX_VALUE]) {
		nvt_value = xiaomi_touch_interfaces.touch_mode[nvt_mode][GET_MAX_VALUE];
	} else if (nvt_value < xiaomi_touch_interfaces.touch_mode[nvt_mode][GET_MIN_VALUE]) {
		nvt_value = xiaomi_touch_interfaces.touch_mode[nvt_mode][GET_MIN_VALUE];
	}
	xiaomi_touch_interfaces.touch_mode[nvt_mode][SET_CUR_VALUE] = nvt_value;

	if (nvt_mode == Touch_Expert_Mode) {
		NVT_LOG("This is Expert Mode, mode is %d", nvt_value);
		xiaomi_touch_interfaces.touch_mode[Touch_UP_THRESHOLD][SET_CUR_VALUE] =
			ts->gamemode_config[nvt_value - 1][0];
		xiaomi_touch_interfaces.touch_mode[Touch_Tolerance][SET_CUR_VALUE] =
			ts->gamemode_config[nvt_value - 1][1];
		xiaomi_touch_interfaces.touch_mode[Touch_Aim_Sensitivity][SET_CUR_VALUE] =
			ts->gamemode_config[nvt_value - 1][2];
		xiaomi_touch_interfaces.touch_mode[Touch_Tap_Stability][SET_CUR_VALUE] =
			ts->gamemode_config[nvt_value - 1][3];
		xiaomi_touch_interfaces.touch_mode[Touch_Edge_Filter][SET_CUR_VALUE] =
			ts->gamemode_config[nvt_value - 1][4];
	}

	if (bTouchIsAwake) {
		queue_work(ts->set_touchfeature_wq, &ts->set_touchfeature_work);
	}

	return 0;
}

static int nvt_get_mode_value(int mode, int value_type)
{
	int value = -1;

	if (mode < Touch_Mode_NUM && mode >= 0)
		value = xiaomi_touch_interfaces.touch_mode[mode][value_type];
	else
		NVT_ERR("%s, don't support\n", __func__);

	return value;
}

static int nvt_get_mode_all(int mode, int *value)
{
	if (mode < Touch_Mode_NUM && mode >= 0) {
		value[0] = xiaomi_touch_interfaces.touch_mode[mode][GET_CUR_VALUE];
		value[1] = xiaomi_touch_interfaces.touch_mode[mode][GET_DEF_VALUE];
		value[2] = xiaomi_touch_interfaces.touch_mode[mode][GET_MIN_VALUE];
		value[3] = xiaomi_touch_interfaces.touch_mode[mode][GET_MAX_VALUE];
	} else {
		NVT_ERR("%s, don't support\n",  __func__);
	}
	NVT_LOG("%s, mode:%d, value:%d:%d:%d:%d\n", __func__, mode, value[0],
					value[1], value[2], value[3]);

	return 0;
}

static void nvt_game_mode_recovery(void)
{
	xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_CUR_VALUE] =
		xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_DEF_VALUE];

	queue_work(ts->set_touchfeature_wq, &ts->set_touchfeature_work);
}

static void nvt_all_para_recovery(void)
{
	int i = 0;
	NVT_LOG("nvt_all_para_recovery enter,ts->game_mode_enable = %d\n",ts->game_mode_enable);
	if(ts->game_mode_enable == 1)
	{
		for (i = 0; i < Touch_Mode_NUM; i++) {
			xiaomi_touch_interfaces.touch_mode[i][GET_CUR_VALUE] =
				xiaomi_touch_interfaces.touch_mode[i][GET_DEF_VALUE];
		}
	} else {
		xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_CUR_VALUE] =
			xiaomi_touch_interfaces.touch_mode[Touch_Panel_Orientation][GET_DEF_VALUE];
		xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_CUR_VALUE] =
			xiaomi_touch_interfaces.touch_mode[Touch_Resist_RF][GET_DEF_VALUE];
	}

	ts->is_usb_exist = -1;
	queue_work(ts->event_wq, &ts->power_supply_work);
	queue_work(ts->set_touchfeature_wq, &ts->set_touchfeature_work);
}

static int nvt_reset_mode(int mode)
{
	int i = 0;
	NVT_LOG("nvt_reset_mode enter\n");

	if (mode < Touch_Report_Rate && mode > 0) {
		xiaomi_touch_interfaces.touch_mode[mode][SET_CUR_VALUE] =
			xiaomi_touch_interfaces.touch_mode[mode][GET_DEF_VALUE];
		nvt_set_cur_value(mode, xiaomi_touch_interfaces.touch_mode[mode][SET_CUR_VALUE]);
	} else if (mode == 0) {
		for (i = 0; i <= Touch_Report_Rate; i++) {
			if (i == Touch_Panel_Orientation) {
				xiaomi_touch_interfaces.touch_mode[i][SET_CUR_VALUE] =
					xiaomi_touch_interfaces.touch_mode[i][GET_CUR_VALUE];
			} else {
				xiaomi_touch_interfaces.touch_mode[i][SET_CUR_VALUE] =
					xiaomi_touch_interfaces.touch_mode[i][GET_DEF_VALUE];
			}
			if (i == Touch_Expert_Mode) {
				continue;
			}
			nvt_set_cur_value(i, xiaomi_touch_interfaces.touch_mode[i][SET_CUR_VALUE]);
		}
	} else {
		NVT_ERR("%s, don't support\n",  __func__);
	}

	NVT_ERR("%s, mode:%d\n",  __func__, mode);
	return 0;
}

static char nvt_touch_vendor_read(void)
{
	char value = '4';
	NVT_LOG("%s Get touch vendor: %c\n", __func__, value);
	return value;
}

static u8 nvt_panel_vendor_read(void)
{
	char value = '0';
	int ret = 0;
	if (!ts)
		return value;
	if (ts->lkdown_readed) {
		value = ts->lockdown_info[0];
	} else {
		ret = dsi_panel_lockdown_info_read(ts->lockdown_info);
		if (ret <= 0) {
			NVT_ERR("can't get lockdown info");
			return value;
		}
		value = ts->lockdown_info[0];
		ts->lkdown_readed = true;
	}
	NVT_LOG("%s Get panel vendor: %d\n", __func__, value);

	return value;
}

static u8 nvt_panel_color_read(void)
{
	char value = '2';
	return value;
}

static u8 nvt_panel_display_read(void)
{
	char value = '0';
	int ret = 0;
	if (!ts)
		return value;

	if (ts->lkdown_readed) {
		value = ts->lockdown_info[1];
	} else {
		ret = dsi_panel_lockdown_info_read(ts->lockdown_info);
		if (ret <= 0) {
			NVT_ERR("can't get lockdown info");
			return value;
		}
		value = ts->lockdown_info[1];
		ts->lkdown_readed = true;
	}
	NVT_LOG("%s Get panel display: %d\n", __func__, value);
	return value;
}
#endif

#if defined(NVT_PEN_CONNECT_STRATEGY)
static int nvt_pen_charge_state_notifier_callback(struct notifier_block *self, unsigned long event, void *data) {
	//ts->pen_is_charge = !!event;
	ts->pen_charge_connect = !!event;
	release_pen_event();
	schedule_work(&ts->pen_charge_state_change_work);
	return 0;
}

static void nvt_pen_charge_state_change_work(struct work_struct *work)
{
	NVT_LOG("++\n");
	if(!ts) {
		NVT_LOG("ts is not exist, stop work");
		goto nvt_pen_charge_state_change_work_out;
	}
	switch_pen_input_device();

nvt_pen_charge_state_change_work_out:
	NVT_LOG("--\n");
}
#endif

static int nvt_power_supply_event(struct notifier_block *nb,
				  unsigned long event, void *ptr)
{
	struct nvt_ts_data *ts =
	    container_of(nb, struct nvt_ts_data, power_supply_notifier);

	if (ts && ts->event_wq != NULL)
		queue_work(ts->event_wq, &ts->power_supply_work);

	return 0;
}

static void nvt_power_supply_work(struct work_struct *work)
{
	struct nvt_ts_data *ts =
		container_of(work, struct nvt_ts_data, power_supply_work);
	int is_usb_exist = 0;
	uint8_t buf[3] = {0};
	int32_t ret;

	mutex_lock(&ts->power_supply_lock);
	is_usb_exist = !!power_supply_is_system_supplied();
	mutex_lock(&ts->lock);
	if (bTouchIsAwake && ts->firmware_loaded && !ts->stopping) {
		if (is_usb_exist != ts->is_usb_exist || ts->is_usb_exist < 0) {
			NVT_LOG("Power_supply_event:%d", is_usb_exist);
			buf[0] = EVENT_MAP_HOST_CMD;
			buf[1] = is_usb_exist ? 0x53 : 0x51;
			buf[2] = 0x00;
			ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
			if (!ret)
				ret = CTP_SPI_WRITE(ts->client, buf, 3);
			if (!ret) {
				ts->is_usb_exist = is_usb_exist;
				msleep(15);
			}
			nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
			if (ret) {
				NVT_ERR("USB status set failed, ret = %d!", ret);
			}
		}
	}
	mutex_unlock(&ts->lock);
	mutex_unlock(&ts->power_supply_lock);
}

static void get_lockdown_info(struct work_struct *work)
{
	int ret = 0;

	NVT_LOG("lkdown_readed = %d", ts->lkdown_readed);

	if (!ts->lkdown_readed) {
		ret = dsi_panel_lockdown_info_read(ts->lockdown_info);
		if (ret < 0) {
			NVT_ERR("can't get lockdown info");
		} else {
			NVT_LOG("Lockdown:0x%02x,0x%02x\n",
			ts->lockdown_info[0], ts->lockdown_info[1]);
		}
		ts->lkdown_readed = true;
		NVT_LOG("READ LOCKDOWN!!!");
	} else {
		NVT_LOG("use lockdown info that readed before");
		NVT_LOG("Lockdown:0x%02x,0x%02x\n",
			ts->lockdown_info[0], ts->lockdown_info[1]);
	}
}

#ifdef CONFIG_TOUCHSCREEN_NVT_DEBUG_FS

static void tpdbg_shutdown(struct nvt_ts_data *ts_core, bool enable)
{
	mutex_lock(&ts->lock);
	if (enable) {
		if (nvt_write_addr(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD, 0x1A) < 0) {
			NVT_ERR("disable tp sensor failed!");
		}
	} else {
		if (nvt_write_addr(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD, 0x15) < 0) {
			NVT_ERR("enable tp sensor failed!");
		}
	}
	mutex_unlock(&ts->lock);
}

static void tpdbg_suspend(struct nvt_ts_data *ts_core, bool enable)
{
	if (enable)
		nvt_ts_suspend(&ts_core->client->dev);
	else
		nvt_ts_resume(&ts_core->client->dev);
}

static int tpdbg_open(struct inode *inode, struct file *file)
{
	file->private_data = inode->i_private;

	return 0;
}

static ssize_t tpdbg_read(struct file *file, char __user *buf, size_t size,
			  loff_t *ppos)
{
	const char *str = "cmd support as below:\n \
				echo \"irq-disable\" or \"irq-enable\" to ctrl irq\n \
				echo \"tp-sd-en\" or \"tp-sd-off\" to ctrl panel on or off sensor\n \
				echo \"tp-suspend-en\" or \"tp-suspend-off\" to ctrl panel in or off suspend status\n \
				echo \"fw-debug-on\" or \"fw-debug-off\" to on or off fw debug function\n";

	loff_t pos = *ppos;
	int len = strlen(str);

	if (pos < 0)
		return -EINVAL;
	if (pos >= len)
		return 0;

	if (copy_to_user(buf, str, len))
		return -EFAULT;

	*ppos = pos + len;

	return len;
}

static ssize_t tpdbg_write(struct file *file, const char __user *buf,
			   size_t size, loff_t *ppos)
{
	struct nvt_ts_data *ts_core = file->private_data;
	char *cmd = kzalloc(size + 1, GFP_KERNEL);
	int ret = size;

	if (!cmd)
		return -ENOMEM;

	if (copy_from_user(cmd, buf, size)) {
		ret = -EFAULT;
		goto out;
	}

#if NVT_TOUCH_ESD_PROTECT
	cancel_delayed_work_sync(&nvt_esd_check_work);
	nvt_esd_check_enable(false);
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	cmd[size] = '\0';

	if (!strncmp(cmd, "irq-disable", 11))
		nvt_irq_enable(false);
	else if (!strncmp(cmd, "irq-enable", 10))
		nvt_irq_enable(true);
	else if (!strncmp(cmd, "tp-sd-en", 8))
		tpdbg_shutdown(ts_core, true);
	else if (!strncmp(cmd, "tp-sd-off", 9))
		tpdbg_shutdown(ts_core, false);
	else if (!strncmp(cmd, "tp-suspend-en", 13))
		tpdbg_suspend(ts_core, true);
	else if (!strncmp(cmd, "tp-suspend-off", 14))
		tpdbg_suspend(ts_core, false);
	else if (!strncmp(cmd, "fw-debug-on", 11))
		nvt_set_dbgfw_status(true);
	else if (!strncmp(cmd, "fw-debug-off", 12))
		nvt_set_dbgfw_status(false);
out:
	kfree(cmd);

	return ret;
}

static int tpdbg_release(struct inode *inode, struct file *file)
{
	file->private_data = NULL;

	return 0;
}

static ssize_t  nvt_touch_test_write(struct file *file, const char __user *buf,
		size_t count, loff_t *pos){
	int retval = -1;
	uint8_t cmd[8] = { 0 };
	if (count == 0 || count >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, buf, count)) {
		retval = -EFAULT;
		goto out;
	}
	switch(cmd[0]) {
		case '0':
			ts->debug_flag = 0;
			break;
		case '1':
			ts->debug_flag = 1;
			break;
		case '2':
			ts->debug_flag = 2;
			break;
		default:
			NVT_LOG("%s invalid input cmd, set default value\n", __func__);
			ts->debug_flag = 2;
	}
	NVT_LOG("%s set touch boost debug flag to %d\n", __func__, ts->debug_flag);
	retval = count;
out:
	return retval;
}

static const struct file_operations nvt_touch_test_fops = {
	.owner = THIS_MODULE,
	.write = nvt_touch_test_write,
};

static const struct file_operations tpdbg_ops = {
	.owner = THIS_MODULE,
	.open = tpdbg_open,
	.read = tpdbg_read,
	.write = tpdbg_write,
	.release = tpdbg_release,
};
#endif


static void nvt_resume_work(struct work_struct *work)
{
	struct nvt_ts_data *ts_core = container_of(work, struct nvt_ts_data, resume_work);
	nvt_ts_resume(&ts_core->client->dev);
}

/* Caller holds control_lock and the SPI mutex, with the IRQ already drained. */
static int nvt_boot_firmware_locked(void)
{
	int ret;

	ts->firmware_loaded = false;
	bTouchIsAwake = 0;
	if (ts->stopping || !ts->panel_on)
		return -EHOSTDOWN;
	if (!ts->fw_name)
		return -ENODEV;
	if (!ts->hw_crc)
		return -EOPNOTSUPP;
	if (ts->ts_pinctrl) {
		ret = pinctrl_select_state(ts->ts_pinctrl,
					   ts->pinctrl_state_active);
		if (ret)
			return ret;
	}
	/* Engineering reset also resets this TDDI panel. The display owns it;
	 * after panel-on use the ordinary hardware-CRC download, not reprobe.
	 */
	ts->firmware_attempts++;
	ret = nvt_update_firmware(ts->fw_name);
	if (ret)
		return ret;
	ret = nvt_check_fw_reset_state(RESET_STATE_REK);
	if (ret)
		return ret;
	/* Stock normal resume receives reports after checked ReK, not A3.
	 * A3-before-IRQ was a non-stock v39 gate and did not pass on this panel.
	 * These fields mean the checked firmware may receive reports, not that
	 * any contact has been validated. The IRQ still checks every real packet.
	 */
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret)
		return ret;
	if (ts->stopping || !ts->panel_on)
		return -EHOSTDOWN;
	ts->firmware_loaded = true;
	ts->consecutive_bad_packets = 0;
	ts->consecutive_reset_packets = 0;
	bTouchIsAwake = 1;
	return 0;
}

int nvt_start_touch(void)
{
	int ret;
	bool resend_pen = false;

	if (!ts)
		return -ENODEV;
	mutex_lock(&ts->control_lock);
	if (ts->stopping || !ts->panel_on) {
		ret = -EHOSTDOWN;
		goto out_control;
	}
	if (nvt_irq_wake_armed) { disable_irq_wake(ts->client->irq); nvt_irq_wake_armed = false; }
	nvt_irq_enable(false);
	synchronize_irq(ts->client->irq);
	mutex_lock(&ts->lock);
	if (!bTouchIsAwake) ts->firmware_loaded = false;
	ts->recovery_attempts = 0;
	if (ts->recovery_pending) {
		ret = -EAGAIN;
	} else if (!ts->firmware_loaded &&
		   ts->recovery_attempts >= NVT_LIUQIN_MAX_RECOVERIES) {
		ret = ts->last_fw_error ? ts->last_fw_error : -EIO;
	} else if (ts->firmware_loaded) {
		resend_pen = true;
		ret = 0;
	} else {
		ret = nvt_boot_firmware_locked();
		ts->last_fw_error = ret;
		if (ret) {
			NVT_ERR("firmware/handshake failed: %d (IRQ off)\n", ret);
			if (ret != -EHOSTDOWN)
				nvt_request_recovery(ret);
		} else {
			resend_pen = true;
			NVT_LOG("firmware started (contacts unverified): %s, PID=%04x, extent=%ux%u\n",
				ts->fw_name, ts->nvt_pid, ts->abs_x_max,
				ts->abs_y_max);
		}
	}
	mutex_unlock(&ts->lock);
	if (!ret)
		nvt_irq_enable(true);
	if (!ret && resend_pen)
		ret = nvt_restore_pen_after_irq();
out_control:
	mutex_unlock(&ts->control_lock);
	return ret;
}

static void nvt_reinit_work_fn(struct work_struct *work)
{
	int ret;
	u8 reset_byte;
	bool resend_pen = false;

	if (!ts)
		return;
	mutex_lock(&ts->control_lock);
	nvt_irq_enable(false);
	synchronize_irq(ts->client->irq);
	mutex_lock(&ts->lock);
	ts->recovery_pending = false;
	reset_byte = ts->recovery_reset_byte;
	ts->recovery_reset_byte = 0;
	if (!nvt_liuqin_recovery_allowed(ts->stopping, ts->panel_on,
					ts->recovery_attempts))
		goto out;
	NVT_LOG("bounded recovery %u/%u\n", ts->recovery_attempts + 1,
		NVT_LIUQIN_MAX_RECOVERIES);
	ret = nvt_confirmed_reset_idle_locked(reset_byte);
	if (!ret)
		ret = nvt_boot_firmware_locked();
	ts->last_fw_error = ret;
	if (ret) {
		ts->recovery_attempts++;
		NVT_ERR("bounded recovery failed (%u/%u): %d\n",
			ts->recovery_attempts, NVT_LIUQIN_MAX_RECOVERIES, ret);
		if (ret != -EHOSTDOWN)
			nvt_request_recovery(ret);
	} else {
		ts->recovery_attempts = 0;
		resend_pen = true;
	}
out:
	mutex_unlock(&ts->lock);
	nvt_irq_enable(true); /* Guarded: never enables after a failed download. */
	if (resend_pen)
		nvt_restore_pen_after_irq();
	mutex_unlock(&ts->control_lock);
}

static struct drm_panel *nvt_find_drm_panel(struct device_node *np)
{
	struct drm_panel *panel;
	struct device_node *node;
	int i, count;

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

static void nvt_panel_on_work_fn(struct work_struct *work)
{
	if (!ts)
		return;

	NVT_LOG("panel unblank\n");
	nvt_start_touch();
}

static void nvt_panel_off_work_fn(struct work_struct *work)
{
	/* A newer unblank supersedes an off-work item that has not run yet. */
	if (!ts || READ_ONCE(ts->panel_on) || READ_ONCE(ts->stopping))
		return;

	NVT_LOG("panel blank\n");
	nvt_ts_suspend(&ts->client->dev);
}

static void nvt_panel_event_callback(enum panel_event_notifier_tag tag,
		struct panel_event_notification *notification, void *pvt_data)
{
	if (!notification || !ts || !ts->event_wq || READ_ONCE(ts->stopping))
		return;

	switch (notification->notif_type) {
	case DRM_PANEL_EVENT_UNBLANK:
		if (notification->notif_data.early_trigger)
			break;
		WRITE_ONCE(ts->panel_on, true);
		/* Post-commit unblank: restore CS pinctrl and reload FW promptly. */
		mod_delayed_work(ts->event_wq, &nvt_panel_on_work,
				   msecs_to_jiffies(20));
		break;
	case DRM_PANEL_EVENT_BLANK:
	case DRM_PANEL_EVENT_BLANK_LP:
		if (notification->notif_data.early_trigger) {
			WRITE_ONCE(ts->panel_on, false);
			if (!READ_ONCE(ts->db_wakeup))
				nvt_mask_irq_nosync();
			cancel_delayed_work_sync(&nvt_panel_on_work);
			cancel_delayed_work_sync(&ts->pen_verify_work);
			cancel_delayed_work_sync(&nvt_reinit_work);
			nvt_ts_suspend(&ts->client->dev);
		} else if (READ_ONCE(ts->db_wakeup) && READ_ONCE(ts->firmware_loaded)) {
			pr_info("NVT-ts: dt2w post-off: irq=%u db=0x%02x\n",
				READ_ONCE(ts->irq_enabled), READ_ONCE(ts->db_wakeup));
		}
		break;
	default:
		break;
	}
}

static void nvt_panel_register_fn(struct work_struct *work)
{
	void *cookie;

	if (!ts || ts->stopping || nvt_panel_cookie)
		return;

	if (!nvt_active_panel)
		nvt_active_panel = nvt_find_drm_panel(ts->client->dev.of_node);

	if (!nvt_active_panel) {
		if (++nvt_panel_register_retries < 40)
			queue_delayed_work(ts->event_wq, &nvt_panel_register_work,
					   msecs_to_jiffies(500));
		else
			NVT_ERR("no drm panel found, unblank handling disabled\n");
		return;
	}

	cookie = panel_event_notifier_register(PANEL_EVENT_NOTIFICATION_PRIMARY,
			PANEL_EVENT_NOTIFIER_CLIENT_XIAOMI_TOUCH_PRIMARY,
			nvt_active_panel, nvt_panel_event_callback, ts);
	if (IS_ERR(cookie)) {
		NVT_ERR("register panel notifier failed. ret=%ld\n", PTR_ERR(cookie));
		return;
	}

	nvt_panel_cookie = cookie;
	NVT_LOG("panel notifier registered, panel=%p\n", nvt_active_panel);
}

static int nvt_pinctrl_init(struct nvt_ts_data *nvt_data)
{
	int retval = 0;
	/* Get pinctrl if target uses pinctrl */
	nvt_data->ts_pinctrl = devm_pinctrl_get(&nvt_data->client->dev);
	NVT_LOG("%s Enter\n", __func__);
	if (IS_ERR_OR_NULL(nvt_data->ts_pinctrl)) {
		retval = PTR_ERR(nvt_data->ts_pinctrl);
		NVT_ERR("Target does not use pinctrl %d\n", retval);
		goto err_pinctrl_get;
	}

	nvt_data->pinctrl_state_active
		= pinctrl_lookup_state(nvt_data->ts_pinctrl, PINCTRL_STATE_ACTIVE);

	if (IS_ERR_OR_NULL(nvt_data->pinctrl_state_active)) {
		retval = PTR_ERR(nvt_data->pinctrl_state_active);
		NVT_ERR("Can not lookup %s pinstate %d\n",
			PINCTRL_STATE_ACTIVE, retval);
		goto err_pinctrl_lookup;
	}

	nvt_data->pinctrl_state_suspend
		= pinctrl_lookup_state(nvt_data->ts_pinctrl, PINCTRL_STATE_SUSPEND);

	if (IS_ERR_OR_NULL(nvt_data->pinctrl_state_suspend)) {
		retval = PTR_ERR(nvt_data->pinctrl_state_suspend);
		NVT_ERR("Can not lookup %s pinstate %d\n",
			PINCTRL_STATE_SUSPEND, retval);
		goto err_pinctrl_lookup;
	}

	return 0;
err_pinctrl_lookup:
	devm_pinctrl_put(nvt_data->ts_pinctrl);
err_pinctrl_get:
	nvt_data->ts_pinctrl = NULL;
	return retval;
}

static ssize_t pen_enabled_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct nvt_ts_data *data = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", READ_ONCE(data->pen_input_dev_enable));
}

static ssize_t pen_enabled_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct nvt_ts_data *data = dev_get_drvdata(dev);
	bool connected, old_connected;
	int ret;

	ret = kstrtobool(buf, &connected);
	if (ret)
		return ret;

	mutex_lock(&data->lock);
	if (READ_ONCE(data->stopping)) {
		ret = -ENODEV;
	} else if (!bTouchIsAwake || !data->firmware_loaded ||
		   !READ_ONCE(data->panel_on)) {
		data->pen_bluetooth_connect = connected;
		ret = 0;
	} else {
		old_connected = data->pen_bluetooth_connect;
		data->pen_bluetooth_connect = connected;
		ret = nvt_switch_pen_locked();
		if (ret) {
			data->pen_bluetooth_connect = old_connected;
		} else {
			if (!connected)
				release_pen_event();
			update_pen_connect_strategy_value(
				READ_ONCE(data->pen_input_dev_enable));
		}
	}
	mutex_unlock(&data->lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(pen_enabled);

static ssize_t pen_status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct nvt_ts_data *d = dev_get_drvdata(dev);
	if (!d) return -ENODEV;
	return sysfs_emit(buf,
		"bt=%u charge=%u game=%u enabled=%u ack_ok=%u ack_fail=%u last_ack=%02x retries=%u usb=%d hb=%u pen_01=%u pen_f0=%u pen_ff=%u pen_unk=%u p_last=%u p_max=%u glitches=%u hw_drops=%u hw_leaks=%u rf=%u deglitch=%u\n",
		READ_ONCE(d->pen_bluetooth_connect), READ_ONCE(d->pen_charge_connect),
		READ_ONCE(d->game_mode_enable), READ_ONCE(d->pen_input_dev_enable),
		READ_ONCE(d->pen_cmd_ok), READ_ONCE(d->pen_cmd_fail),
		READ_ONCE(d->pen_last_ack), READ_ONCE(d->pen_last_retries),
		READ_ONCE(d->is_usb_exist), READ_ONCE(d->esd_heartbeat_packets),
		READ_ONCE(d->pen_pkt_01), READ_ONCE(d->pen_pkt_f0),
		READ_ONCE(d->pen_pkt_ff), READ_ONCE(d->pen_pkt_unk),
		READ_ONCE(d->pen_p_last), READ_ONCE(d->pen_p_max), READ_ONCE(d->pen_p_glitches), READ_ONCE(d->pen_p_hw_drops), READ_ONCE(d->pen_p_hw_leaks), READ_ONCE(d->pen_rf_mode), READ_ONCE(pen_pressure_deglitch));
}
static DEVICE_ATTR_RO(pen_status);
static ssize_t pen_rf_show(struct device *dev, struct device_attribute *attr, char *buf) {
	struct nvt_ts_data *d = dev_get_drvdata(dev);
	return d ? sysfs_emit(buf, "rf=%u rc=%d\n", READ_ONCE(d->pen_rf_mode), READ_ONCE(d->pen_rf_rc)) : -ENODEV;
}
static ssize_t pen_rf_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count) {
	struct nvt_ts_data *d = dev_get_drvdata(dev); unsigned int v = 0; u8 cmd[2] = {0, 0}; int rc;
	if (!d) return -ENODEV;
	if (kstrtouint(buf, 0, &v) || v > 1) return -EINVAL;
	cmd[0] = v ? 0x75 : 0x76;
	if (mutex_lock_interruptible(&d->lock)) return -ERESTARTSYS;
	rc = nvt_set_page(d->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (rc >= 0) { u8 b[3] = {EVENT_MAP_HOST_CMD, cmd[0], 0}; rc = CTP_SPI_WRITE(d->client, b, 3); }
	mutex_unlock(&d->lock); msleep(35);
	WRITE_ONCE(d->pen_rf_rc, rc); if (rc >= 0) WRITE_ONCE(d->pen_rf_mode, (u8)v);
	NVT_LOG("pen_rf=%u cmd=0x%02x rc=%d\n", v, cmd[0], rc); return count;
}
static DEVICE_ATTR_RW(pen_rf);
static ssize_t pen_drops_show(struct device *dev, struct device_attribute *attr, char *buf) {
	struct nvt_ts_data *d = dev_get_drvdata(dev); u32 head, i, n; int len = 0;
	if (!d) return -ENODEV;
	head = READ_ONCE(d->pen_drop_head); n = head < 32 ? head : 32;
	len += sysfs_emit_at(buf, len, "total=%u hw_drops=%u hw_leaks=%u rf=%u\n", head, READ_ONCE(d->pen_p_hw_drops), READ_ONCE(d->pen_p_hw_leaks), READ_ONCE(d->pen_rf_mode));
	for (i = head - n; i < head && len < PAGE_SIZE - 64; i++) {
		u32 idx = i & (NVT_PEN_DROP_RING - 1);
		len += sysfs_emit_at(buf, len, "%u raw=%u prev=%u filt=%u st=%u fl=%u\n", d->pen_drop_ring[idx].ms, d->pen_drop_ring[idx].raw, d->pen_drop_ring[idx].prev, d->pen_drop_ring[idx].filt, d->pen_drop_ring[idx].streak, d->pen_drop_ring[idx].flags);
	}
	return len;
}
static ssize_t pen_drops_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count) {
	struct nvt_ts_data *d = dev_get_drvdata(dev);
	if (!d) return -ENODEV;
	WRITE_ONCE(d->pen_pkt_01, 0); WRITE_ONCE(d->pen_p_glitches, 0); WRITE_ONCE(d->pen_p_hw_drops, 0); WRITE_ONCE(d->pen_p_hw_leaks, 0); WRITE_ONCE(d->pen_drop_head, 0);
	return count;
}
static DEVICE_ATTR_RW(pen_drops);

/* Cached facts only: reading diagnostics must not issue an SPI transaction. */
static ssize_t bringup_status_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct nvt_ts_data *data = dev_get_drvdata(dev);

	if (!data)
		return -ENODEV;
	return sysfs_emit(buf,
		"firmware=%s loaded=%u error=%d irq=%u panel_on=%u stopping=%u "
		"recoveries=%u/%u valid=%u bad=%u resets=%u extent=%ux%u pid=%04x attempts=%u "
		"reset_frames=%u reset_streak=%u/%u lcd_id=%d\n",
		data->fw_name ? data->fw_name : "none",
		READ_ONCE(data->firmware_loaded), READ_ONCE(data->last_fw_error),
		READ_ONCE(data->irq_enabled), READ_ONCE(data->panel_on),
		READ_ONCE(data->stopping), READ_ONCE(data->recovery_attempts),
		NVT_LIUQIN_MAX_RECOVERIES, READ_ONCE(data->valid_packets),
		READ_ONCE(data->bad_packets), READ_ONCE(data->reset_packets),
		READ_ONCE(data->abs_x_max), READ_ONCE(data->abs_y_max),
		READ_ONCE(data->nvt_pid), READ_ONCE(data->firmware_attempts),
		READ_ONCE(data->reset_signature_packets), READ_ONCE(data->consecutive_reset_packets),
		NVT_LIUQIN_RESET_CONFIRM_FRAMES, data->lcd_id_value);
}
static DEVICE_ATTR_RO(bringup_status);

/* Only copies packets/reset reads already observed by the normal SPI path. */
static ssize_t bringup_reports_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct nvt_ts_data *data = dev_get_drvdata(dev);
	struct nvt_liuqin_report_snapshot bad, reset, confirmed;
	u8 state[5];
	unsigned int bad_head, reset_head, confirmed_head;

	if (!data)
		return -ENODEV;
	mutex_lock(&data->lock);
	bad = data->first_bad_report;
	reset = data->first_reset_report;
	confirmed = data->confirmed_reset_report;
	memcpy(state, data->last_reset_state, sizeof(state));
	mutex_unlock(&data->lock);
	/* Kernel %phN caps a single field at 64 bytes. Keep the 108-byte tail. */
	bad_head = min_t(unsigned int, bad.length, 64);
	reset_head = min_t(unsigned int, reset.length, 64);
	confirmed_head = min_t(unsigned int, confirmed.length, 64);
	return sysfs_emit(buf,
		"first_bad_valid=%u error=%d attempt=%u length=%u data=%*phN%*phN\n"
		"first_reset_valid=%u error=%d attempt=%u length=%u data=%*phN%*phN\n"
		"confirmed_reset_valid=%u error=%d attempt=%u length=%u data=%*phN%*phN\n"
		"last_reset_state=%*phN\n",
		bad.valid, bad.error, bad.firmware_attempt, bad.length,
		(int)bad_head, bad.data, (int)(bad.length - bad_head), bad.data + bad_head,
		reset.valid, reset.error, reset.firmware_attempt, reset.length,
		(int)reset_head, reset.data, (int)(reset.length - reset_head), reset.data + reset_head,
		confirmed.valid, confirmed.error, confirmed.firmware_attempt, confirmed.length,
		(int)confirmed_head, confirmed.data, (int)(confirmed.length - confirmed_head), confirmed.data + confirmed_head,
		(int)sizeof(state), state);
}
static DEVICE_ATTR_RO(bringup_reports);

/*******************************************************
Description:
	Novatek touchscreen driver probe function.

return:
	Executive outcomes. 0---succeed. negative---failed
*******************************************************/
static int32_t nvt_ts_probe(struct spi_device *client)
{
	int32_t ret = 0;
	int i = 0;
#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	struct device_node *dp = NULL;
#endif
#if ((TOUCH_KEY_NUM > 0) || WAKEUP_GESTURE)
	int32_t retry = 0;
#endif

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	dp = client->dev.of_node;

	ret = nvt_ts_check_dt(dp);
	if (ret == -EPROBE_DEFER) {
		return ret;
	}

	if (ret) {
		ret = -ENODEV;
		return ret;
	}
#endif

	NVT_LOG("start\n");

	ts = (struct nvt_ts_data *)kzalloc(sizeof(struct nvt_ts_data), GFP_KERNEL);
	if (ts == NULL) {
		NVT_ERR("failed to allocated memory for nvt ts data\n");
		return -ENOMEM;
	}

	ts->xbuf = (uint8_t *)kzalloc(NVT_XBUF_LEN, GFP_KERNEL);
	if (ts->xbuf == NULL) {
		NVT_ERR("kzalloc for xbuf failed!\n");
		ret = -ENOMEM;
		goto err_malloc_xbuf;
	}

	ts->rbuf = (uint8_t *)kzalloc(NVT_READ_LEN, GFP_KERNEL);
	if(ts->rbuf == NULL) {
		NVT_ERR("kzalloc for rbuf failed!\n");
		ret = -ENOMEM;
		goto err_malloc_rbuf;
	}

	ts->client = client;
	spi_set_drvdata(client, ts);

	//---prepare for spi parameter---
	if (ts->client->master->flags & SPI_MASTER_HALF_DUPLEX) {
		NVT_ERR("Full duplex not supported by master\n");
		ret = -EIO;
		goto err_ckeck_full_duplex;
	}
	ts->client->bits_per_word = 8;
	ts->client->mode = SPI_MODE_0;

	ret = spi_setup(ts->client);
	if (ret < 0) {
		NVT_ERR("Failed to perform SPI setup\n");
		goto err_spi_setup;
	}

#ifdef CONFIG_MTK_SPI
    /* old usage of MTK spi API */
    memcpy(&ts->spi_ctrl, &spi_ctrdata, sizeof(struct mt_chip_conf));
    ts->client->controller_data = (void *)&ts->spi_ctrl;
#endif

#ifdef CONFIG_SPI_MT65XX
    /* new usage of MTK spi API */
    memcpy(&ts->spi_ctrl, &spi_ctrdata, sizeof(struct mtk_chip_config));
    ts->client->controller_data = (void *)&ts->spi_ctrl;
#endif

	NVT_LOG("mode=%d, max_speed_hz=%d\n", ts->client->mode, ts->client->max_speed_hz);

	//---parse dts---
	ret = nvt_parse_dt(&client->dev);
	if (ret) {
		NVT_ERR("parse dt error\n");
		goto err_spi_setup;
	}

	ret = nvt_pinctrl_init(ts);
	if (!ret && ts->ts_pinctrl) {
		pr_info("NVT-ts: pinctrl initialized (pmx_ts_active/pmx_ts_suspend)\n");
		ret = pinctrl_select_state(ts->ts_pinctrl, ts->pinctrl_state_active);
		if (ret < 0) {
			NVT_ERR("Failed to select %s pinstate %d\n",
				PINCTRL_STATE_ACTIVE, ret);
		}
	} else {
		NVT_ERR("Failed to init pinctrl\n");
	}

	//---request and config GPIOs---
	ret = nvt_gpio_config(ts);
	if (ret) {
		NVT_ERR("gpio config error!\n");
		goto err_gpio_config_failed;
	}

	mutex_init(&ts->lock);
	mutex_init(&ts->xbuf_lock);
	mutex_init(&ts->control_lock);
	/* An ABL splash is not proof that DRM has completed the TDDI reset.
	 * Wait for the actual primary-panel post-unblank before host download.
	 */
	ts->panel_on = false;

	//---eng reset before TP_RESX high
	nvt_eng_reset();

#if NVT_TOUCH_SUPPORT_HW_RST
	gpio_set_value(ts->reset_gpio, 1);
#endif

	// need 10ms delay after POR(power on reset)
	msleep(10);

	//---check chip version trim---
	ret = nvt_ts_check_chip_ver_trim_loop();
	if (ret) {
		NVT_ERR("chip is not identified\n");
		ret = -EINVAL;
		goto err_chipvertrim_failed;
	}

	ts->abs_x_max = TOUCH_DEFAULT_MAX_WIDTH;
	ts->abs_y_max = TOUCH_DEFAULT_MAX_HEIGHT;

	//---allocate input device---
	ts->input_dev = input_allocate_device();
	if (ts->input_dev == NULL) {
		NVT_ERR("allocate input device failed\n");
		ret = -ENOMEM;
		goto err_input_dev_alloc_failed;
	}

	ts->max_touch_num = TOUCH_MAX_FINGER_NUM;

#if TOUCH_KEY_NUM > 0
	ts->max_button_num = TOUCH_KEY_NUM;
#endif

	ts->int_trigger_type = INT_TRIGGER_TYPE;


	//---set input device info.---
	ts->input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
	ts->input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
	ts->input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);
	ts->db_wakeup = 0;
	
	for (i = 0; i < 8; i++) {
		ts->lockdown_info[i] = 0;
	}

#if MT_PROTOCOL_B
	input_mt_init_slots(ts->input_dev, ts->max_touch_num, 0);
#endif

	input_set_abs_params(ts->input_dev, ABS_MT_PRESSURE, 0, TOUCH_FORCE_NUM, 0, 0);    //pressure = TOUCH_FORCE_NUM

#if TOUCH_MAX_FINGER_NUM > 1
#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
	input_set_abs_params(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0, TOUCH_MAJOR_MAX_VALUE, 0, 0);
#else
	input_set_abs_params(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);    //area = 255
#endif //CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE

#if NVT_SUPER_RESOLUTION_N
	/* LIUQIN: advertise the axis ranges that match the selected
	 * orientation (portrait identity by default, swap when requested).
	 */
	{
		u32 xmax = (nvt_transform & 1) ? ts->abs_y_max : ts->abs_x_max;
		u32 ymax = (nvt_transform & 1) ? ts->abs_x_max : ts->abs_y_max;

		input_set_abs_params(ts->input_dev, ABS_MT_POSITION_X, 0,
				     xmax * NVT_SUPER_RESOLUTION_N - 1, 0, 0);
		input_set_abs_params(ts->input_dev, ABS_MT_POSITION_Y, 0,
				     ymax * NVT_SUPER_RESOLUTION_N - 1, 0, 0);
	}
#else /* #if NVT_SUPER_RESOLUTION_N */
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_X, 0, ts->abs_x_max - 1, 0, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_Y, 0, ts->abs_y_max - 1, 0, 0);
#endif /* #if NVT_SUPER_RESOLUTION_N */
#if MT_PROTOCOL_B
	// no need to set ABS_MT_TRACKING_ID, input_mt_init_slots() already set it
#else
	input_set_abs_params(ts->input_dev, ABS_MT_TRACKING_ID, 0, ts->max_touch_num, 0, 0);
#endif //MT_PROTOCOL_B
#endif //TOUCH_MAX_FINGER_NUM > 1

#if TOUCH_KEY_NUM > 0
	for (retry = 0; retry < ts->max_button_num; retry++) {
		input_set_capability(ts->input_dev, EV_KEY, touch_key_array[retry]);
	}
#endif

#if WAKEUP_GESTURE
	for (retry = 0; retry < (sizeof(gesture_key_array) / sizeof(gesture_key_array[0])); retry++) {
		input_set_capability(ts->input_dev, EV_KEY, gesture_key_array[retry]);
	}
#endif

	sprintf(ts->phys, "input/ts");
	ts->input_dev->name = NVT_TS_NAME;
	ts->input_dev->phys = ts->phys;
	ts->input_dev->id.bustype = BUS_SPI;

	//---register input device---
	ret = input_register_device(ts->input_dev);
	if (ret) {
		NVT_ERR("register input device (%s) failed. ret=%d\n", ts->input_dev->name, ret);
		goto err_input_register_device_failed;
	}

	if (ts->pen_support) {
		//---allocate pen input device---
		ts->pen_input_dev = input_allocate_device();
		if (ts->pen_input_dev == NULL) {
			NVT_ERR("allocate pen input device failed\n");
			ret = -ENOMEM;
			goto err_pen_input_dev_alloc_failed;
		}

		//---set pen input device info.---
		ts->pen_input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_TOOL_PEN)] |= BIT_MASK(BTN_TOOL_PEN);
		//ts->pen_input_dev->keybit[BIT_WORD(BTN_TOOL_RUBBER)] |= BIT_MASK(BTN_TOOL_RUBBER);
		ts->pen_input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);

#if NVT_SUPER_RESOLUTION_N
		input_set_abs_params(ts->pen_input_dev, ABS_X, 0, ts->abs_x_max * NVT_SUPER_RESOLUTION_N - 1, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, ts->abs_y_max * NVT_SUPER_RESOLUTION_N - 1, 0, 0);
#else /* #if NVT_SUPER_RESOLUTION_N */
		if (ts->stylus_resol_double) {
			input_set_abs_params(ts->pen_input_dev, ABS_X, 0, ts->abs_x_max * 2 - 1, 0, 0);
			input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, ts->abs_y_max * 2 - 1, 0, 0);
		} else {
			input_set_abs_params(ts->pen_input_dev, ABS_X, 0, ts->abs_x_max - 1, 0, 0);
			input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, ts->abs_y_max - 1, 0, 0);
		}
#endif /* #if NVT_SUPER_RESOLUTION_N */
		input_set_abs_params(ts->pen_input_dev, ABS_PRESSURE, 0, PEN_PRESSURE_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_DISTANCE, 0, PEN_DISTANCE_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_TILT_X, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_TILT_Y, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);

#if WAKEUP_GESTURE
		input_set_capability(ts->pen_input_dev, EV_KEY, KEY_WAKEUP);
#endif

		sprintf(ts->pen_phys, "input/pen");
		ts->pen_input_dev->name = NVT_PEN_NAME;
		ts->pen_input_dev->phys = ts->pen_phys;
		ts->pen_input_dev->id.bustype = BUS_SPI;

		//---register pen input device---
		ret = input_register_device(ts->pen_input_dev);
		if (ret) {
			NVT_ERR("register pen input device (%s) failed. ret=%d\n", ts->pen_input_dev->name, ret);
			goto err_pen_input_register_device_failed;
		}
	} /* if (ts->pen_support) */

	//---set int-pin & request irq---
	client->irq = gpio_to_irq(ts->irq_gpio);
	if (client->irq < 0) {
		ret = client->irq;
		goto err_int_request_failed;
	}
	{
		NVT_LOG("int_trigger_type=%d\n", ts->int_trigger_type);
		ts->irq_enabled = false;
		ret = request_threaded_irq(client->irq, NULL, nvt_ts_work_func,
				ts->int_trigger_type | IRQF_ONESHOT | IRQF_NO_AUTOEN,
				NVT_SPI_NAME, ts);
		if (ret != 0) {
			NVT_ERR("request irq failed. ret=%d\n", ret);
			goto err_int_request_failed;
		} else {
			NVT_LOG("request irq %d succeed\n", client->irq);
		}
	}

	ts->ic_state = NVT_IC_INIT;
	ts->dev_pm_suspend = false;
	init_completion(&ts->dev_pm_suspend_completion);
	ts->gesture_command_delayed = -1;
	ts->fw_debug = false;
	ts->pen_input_dev_enable = 0;

	ts->lkdown_readed = false;
	nvt_lockdown_wq = alloc_workqueue("nvt_lockdown_wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	if (!nvt_lockdown_wq) {
		NVT_ERR("nvt_lockdown_wq create workqueue failed\n");
		ret = -ENOMEM;
		goto err_create_nvt_lockdown_wq_failed;
	} else {
		NVT_LOG("nvt_lockdown_wq create workqueue successful!\n");
	}
	INIT_DELAYED_WORK(&ts->nvt_lockdown_work, get_lockdown_info);
	/* LIUQIN: resolve the panel/firmware variant before the first
	 * unblank event can race with the boot firmware update.
	 */
	nvt_match_fw();

#if WAKEUP_GESTURE
	device_init_wakeup(&ts->input_dev->dev, 1);
#endif

#if BOOT_UPDATE_FIRMWARE
	nvt_fwu_wq = alloc_workqueue("nvt_fwu_wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	if (!nvt_fwu_wq) {
		NVT_ERR("nvt_fwu_wq create workqueue failed\n");
		ret = -ENOMEM;
		goto err_create_nvt_fwu_wq_failed;
	}
	INIT_DELAYED_WORK(&ts->nvt_fwu_work, Boot_Update_Firmware);
#endif

	NVT_LOG("NVT_TOUCH_ESD_PROTECT is %d\n", NVT_TOUCH_ESD_PROTECT);
#if NVT_TOUCH_ESD_PROTECT
	INIT_DELAYED_WORK(&nvt_esd_check_work, nvt_esd_check_func);
	nvt_esd_check_wq = alloc_workqueue("nvt_esd_check_wq", WQ_MEM_RECLAIM, 1);
	if (!nvt_esd_check_wq) {
		NVT_ERR("nvt_esd_check_wq create workqueue failed\n");
		ret = -ENOMEM;
		goto err_create_nvt_esd_check_wq_failed;
	}
	queue_delayed_work(nvt_esd_check_wq, &nvt_esd_check_work,
			msecs_to_jiffies(NVT_TOUCH_ESD_CHECK_PERIOD));
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	//---set device node---
#if NVT_TOUCH_PROC
	ret = nvt_flash_proc_init();
	if (ret != 0) {
		NVT_ERR("nvt flash proc init failed. ret=%d\n", ret);
		goto err_flash_proc_init_failed;
	}
#endif

#if NVT_TOUCH_EXT_PROC
	ret = nvt_extra_proc_init();
	if (ret != 0) {
		NVT_ERR("nvt extra proc init failed. ret=%d\n", ret);
		goto err_extra_proc_init_failed;
	}
#endif

#if NVT_TOUCH_MP
	ret = nvt_mp_proc_init();
	if (ret != 0) {
		NVT_ERR("nvt mp proc init failed. ret=%d\n", ret);
		goto err_mp_proc_init_failed;
	}
#endif

	ts->event_wq = alloc_workqueue("nvt-event-queue",
		WQ_UNBOUND | WQ_HIGHPRI | WQ_CPU_INTENSIVE, 1);
	if (!ts->event_wq) {
		NVT_ERR("Can not create work thread for suspend/resume!!");
		ret = -ENOMEM;
		goto err_alloc_work_thread_failed;
	}

	INIT_WORK(&ts->resume_work, nvt_resume_work);
	INIT_DELAYED_WORK(&nvt_reinit_work, nvt_reinit_work_fn);
	INIT_DELAYED_WORK(&nvt_panel_register_work, nvt_panel_register_fn);
	INIT_DELAYED_WORK(&nvt_panel_on_work, nvt_panel_on_work_fn);
	INIT_DELAYED_WORK(&ts->pen_verify_work, nvt_pen_verify_work_fn);
	INIT_WORK(&nvt_panel_off_work, nvt_panel_off_work_fn);
	nvt_active_panel = NULL;
	nvt_panel_cookie = NULL;
	nvt_panel_register_retries = 0;

#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
	ts->set_touchfeature_wq = create_singlethread_workqueue("nvt-set-touchfeature-queue");
	if (!ts->set_touchfeature_wq) {
		NVT_ERR("create set touch feature workqueue fail");
		ret = -ENOMEM;
		goto err_create_set_touchfeature_work_queue;
	}
	INIT_WORK(&ts->set_touchfeature_work, update_touchfeature_value_work);
#endif

#if defined(NVT_PEN_CONNECT_STRATEGY)
	ts->pen_bluetooth_connect = pen_default;
	ts->pen_charge_connect = false;
	ts->game_mode_enable = 0;
	ts->pen_count = 0;
	ts->pen_shield_flag = 0;
	mutex_init(&ts->pen_switch_lock);
	INIT_WORK(&ts->pen_charge_state_change_work, nvt_pen_charge_state_change_work);
	ts->pen_charge_state_notifier.notifier_call = nvt_pen_charge_state_notifier_callback;
	ret = pen_charge_state_notifier_register_client(&ts->pen_charge_state_notifier);
	if(ret) {
		NVT_ERR("register pen charge state change notifier failed. ret=%d\n", ret);
		goto err_register_pen_charge_state_failed;
	}

#endif

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	ts->drm_panel_notif.notifier_call = nvt_drm_panel_notifier_callback;
	ret = mi_drm_register_client(&ts->drm_panel_notif);
	if(ret) {
		NVT_ERR("register drm_notifier failed. ret=%d\n", ret);
		goto err_register_drm_panel_notif_failed;
	}
#elif defined(_MSM_DRM_NOTIFY_H_)
	ts->drm_notif.notifier_call = nvt_drm_notifier_callback;
	ret = msm_drm_register_client(&ts->drm_notif);
	if(ret) {
		NVT_ERR("register drm_notifier failed. ret=%d\n", ret);
		goto err_register_drm_notif_failed;
	}
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	ts->fb_notif.notifier_call = nvt_fb_notifier_callback;
	ret = fb_register_client(&ts->fb_notif);
	if(ret) {
		NVT_ERR("register fb_notifier failed. ret=%d\n", ret);
		goto err_register_fb_notif_failed;
	}
#elif defined(CONFIG_HAS_EARLYSUSPEND)
	ts->early_suspend.level = EARLY_SUSPEND_LEVEL_BLANK_SCREEN + 1;
	ts->early_suspend.suspend = nvt_ts_early_suspend;
	ts->early_suspend.resume = nvt_ts_late_resume;
	ret = register_early_suspend(&ts->early_suspend);
	if(ret) {
		NVT_ERR("register early suspend failed. ret=%d\n", ret);
		goto err_register_early_suspend_failed;
	}
#endif

	/* is usb exit init */
	ts->is_usb_exist = -1;
	mutex_init(&ts->power_supply_lock);
	INIT_WORK(&ts->power_supply_work, nvt_power_supply_work);
	ts->power_supply_notifier.notifier_call = nvt_power_supply_event;
	ret = power_supply_reg_notifier(&ts->power_supply_notifier);
	if (ret) {
		NVT_ERR("register power_supply_notifier failed. ret=%d\n", ret);
		goto err_register_power_supply_notif_failed;
	}

#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
	xiaomi_touch_interfaces.touch_vendor_read = nvt_touch_vendor_read;
	xiaomi_touch_interfaces.panel_display_read = nvt_panel_display_read;
	xiaomi_touch_interfaces.panel_vendor_read = nvt_panel_vendor_read;
	xiaomi_touch_interfaces.panel_color_read = nvt_panel_color_read;
	xiaomi_touch_interfaces.setModeValue = nvt_set_cur_value;
	xiaomi_touch_interfaces.getModeValue = nvt_get_mode_value;
	xiaomi_touch_interfaces.resetMode = nvt_reset_mode;
	xiaomi_touch_interfaces.getModeAll = nvt_get_mode_all;
	nvt_init_touchmode_data();
	xiaomitouch_register_modedata(&xiaomi_touch_interfaces);
#endif

#ifdef CONFIG_TOUCHSCREEN_NVT_DEBUG_FS
	ts->debugfs = debugfs_create_dir("tp_debug", NULL);
	if (ts->debugfs) {
		debugfs_create_file("switch_state", 0660, ts->debugfs, ts, &tpdbg_ops);
		debugfs_create_file("touch_boost", 0660, ts->debugfs, ts, &nvt_touch_test_fops);
	}
#endif

	bTouchIsAwake = 0;
	NVT_LOG("end\n");
	/* Remain masked until the downloaded image passes the real handshake. */
	ret = device_create_file(&client->dev, &dev_attr_bringup_status);
	if (ret)
		NVT_ERR("cached diagnostics unavailable: %d\n", ret);
	ret = device_create_file(&client->dev, &dev_attr_bringup_reports);
	if (ret)
		NVT_ERR("cached report diagnostics unavailable: %d\n", ret);
	queue_delayed_work(ts->event_wq, &nvt_panel_register_work,
			   msecs_to_jiffies(1000));
	queue_delayed_work(nvt_lockdown_wq, &ts->nvt_lockdown_work,
			   msecs_to_jiffies(5000));
#if BOOT_UPDATE_FIRMWARE
	queue_delayed_work(nvt_fwu_wq, &ts->nvt_fwu_work,
			   msecs_to_jiffies(14000));
#endif

	if (ts->pen_support) {
		ret = device_create_file(&client->dev, &dev_attr_pen_enabled);
		(void)device_create_file(&client->dev, &dev_attr_pen_status);
		(void)device_create_file(&client->dev, &dev_attr_pen_rf);
		(void)device_create_file(&client->dev, &dev_attr_pen_drops);
		if (ret)
			NVT_ERR("failed to create pen control: %d", ret);
		ret = xiaomitouch_register_modedata(&nvt_vendor_modedata);
		if (ret) NVT_ERR("vendor modedata err: %d", ret);
		nvt_xt_iface.private = ts;
		register_xiaomi_touch_client(TOUCH_ID_PRIMARY, &nvt_xt_iface);
		device_init_wakeup(&client->dev, 1);
		dsi_panel_register_dt2w_cb(nvt_dt2w_enter_cb);
	}

	return 0;

err_register_power_supply_notif_failed:
	mutex_destroy(&ts->power_supply_lock);
#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
err_register_drm_panel_notif_failed:
#elif defined(_MSM_DRM_NOTIFY_H_)
	if (mi_drm_unregister_client(&ts->drm_notif))
		NVT_ERR("Error occurred while unregistering drm_notifier.\n");
err_register_drm_notif_failed:
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	if (fb_unregister_client(&ts->fb_notif))
		NVT_ERR("Error occurred while unregistering fb_notifier.\n");
err_register_fb_notif_failed:
#elif defined(CONFIG_HAS_EARLYSUSPEND)
	unregister_early_suspend(&ts->early_suspend);
err_register_early_suspend_failed:
#endif
#if defined(NVT_PEN_CONNECT_STRATEGY)
if (pen_charge_state_notifier_unregister_client(&ts->pen_charge_state_notifier))
		NVT_ERR("Error occurred while unregistering pen charge state notifier.\n");
err_register_pen_charge_state_failed:
#endif
	mutex_destroy(&ts->pen_switch_lock);
#if defined(CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE)
	if (ts->set_touchfeature_wq) {
		destroy_workqueue(ts->set_touchfeature_wq);
		ts->set_touchfeature_wq = NULL;
	}
err_create_set_touchfeature_work_queue:
#endif
	if (ts->event_wq) {
		destroy_workqueue(ts->event_wq);
		ts->event_wq = NULL;
	}
err_alloc_work_thread_failed:

#if NVT_TOUCH_MP
	nvt_mp_proc_deinit();
err_mp_proc_init_failed:
#endif
#if NVT_TOUCH_EXT_PROC
	nvt_extra_proc_deinit();
err_extra_proc_init_failed:
#endif
#if NVT_TOUCH_PROC
	nvt_flash_proc_deinit();
err_flash_proc_init_failed:
#endif
#if NVT_TOUCH_ESD_PROTECT
	if (nvt_esd_check_wq) {
		cancel_delayed_work_sync(&nvt_esd_check_work);
		destroy_workqueue(nvt_esd_check_wq);
		nvt_esd_check_wq = NULL;
	}
err_create_nvt_esd_check_wq_failed:
#endif
#if BOOT_UPDATE_FIRMWARE
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
err_create_nvt_fwu_wq_failed:
	if (nvt_lockdown_wq) {
		cancel_delayed_work_sync(&ts->nvt_lockdown_work);
		destroy_workqueue(nvt_lockdown_wq);
		nvt_lockdown_wq = NULL;
	}
#endif
#if WAKEUP_GESTURE
	device_init_wakeup(&ts->input_dev->dev, 0);
#endif
err_create_nvt_lockdown_wq_failed:
#if WAKEUP_GESTURE
	device_init_wakeup(&ts->input_dev->dev, 0);
#endif
	free_irq(client->irq, ts);
err_int_request_failed:
	if (ts->pen_support) {
		input_unregister_device(ts->pen_input_dev);
		ts->pen_input_dev = NULL;
	}
err_pen_input_register_device_failed:
	if (ts->pen_support) {
		if (ts->pen_input_dev) {
			input_free_device(ts->pen_input_dev);
			ts->pen_input_dev = NULL;
		}
	}
err_pen_input_dev_alloc_failed:
	input_unregister_device(ts->input_dev);
	ts->input_dev = NULL;
err_input_register_device_failed:
	if (ts->input_dev) {
		input_free_device(ts->input_dev);
		ts->input_dev = NULL;
	}
err_input_dev_alloc_failed:
err_chipvertrim_failed:
	mutex_destroy(&ts->control_lock);
	mutex_destroy(&ts->xbuf_lock);
	mutex_destroy(&ts->lock);
	nvt_gpio_deconfig(ts);
err_gpio_config_failed:
err_spi_setup:
err_ckeck_full_duplex:
	spi_set_drvdata(client, NULL);
	if (ts->rbuf) {
		kfree(ts->rbuf);
		ts->rbuf = NULL;
	}
err_malloc_rbuf:
	if (ts->xbuf) {
		kfree(ts->xbuf);
		ts->xbuf = NULL;
	}
err_malloc_xbuf:
	if (ts) {
		kfree(ts);
		ts = NULL;
	}
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen driver release function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static void nvt_ts_remove(struct spi_device *client)
{
	NVT_LOG("Removing driver...\n");
	dsi_panel_register_dt2w_cb(NULL);
	unregister_xiaomi_touch_client(TOUCH_ID_PRIMARY);
	xiaomitouch_unregister_modedata(&nvt_vendor_modedata);
	device_remove_file(&client->dev, &dev_attr_pen_drops);
	device_remove_file(&client->dev, &dev_attr_pen_rf);
	device_remove_file(&client->dev, &dev_attr_pen_status);
	device_remove_file(&client->dev, &dev_attr_pen_enabled);
	device_remove_file(&client->dev, &dev_attr_bringup_reports);
	device_remove_file(&client->dev, &dev_attr_bringup_status);
	dsi_panel_register_dt2w_cb(NULL);
	dsi_panel_doubleclick_enable(false);
	WRITE_ONCE(ts->stopping, true);
	WRITE_ONCE(ts->panel_on, false);
	nvt_irq_enable(false);
	synchronize_irq(client->irq);

	if (ts->power_supply_notifier.notifier_call) {
		power_supply_unreg_notifier(&ts->power_supply_notifier);
		ts->power_supply_notifier.notifier_call = NULL;
	}

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	if (active_panel) {
		if (mi_drm_unregister_client(&ts->drm_panel_notif))
			NVT_ERR("Error occurred while unregistering drm_panel_notifier.\n");
	}
#elif defined(_MSM_DRM_NOTIFY_H_)
	if (msm_drm_unregister_client(&ts->drm_notif))
		NVT_ERR("Error occurred while unregistering drm_notifier.\n");
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	if (fb_unregister_client(&ts->fb_notif))
		NVT_ERR("Error occurred while unregistering fb_notifier.\n");
#elif defined(CONFIG_HAS_EARLYSUSPEND)
	unregister_early_suspend(&ts->early_suspend);
#endif

#if NVT_TOUCH_MP
	nvt_mp_proc_deinit();
#endif
#if NVT_TOUCH_EXT_PROC
	nvt_extra_proc_deinit();
#endif
#if NVT_TOUCH_PROC
	nvt_flash_proc_deinit();
#endif

#if defined(NVT_PEN_CONNECT_STRATEGY)
	if (pen_charge_state_notifier_unregister_client(&ts->pen_charge_state_notifier))
		NVT_ERR("Error occurred while unregistering pen status switch state notifier.\n");
#endif
	cancel_delayed_work_sync(&nvt_panel_register_work);
	if (nvt_panel_cookie) {
		panel_event_notifier_unregister(nvt_panel_cookie);
		nvt_panel_cookie = NULL;
	}
	cancel_delayed_work_sync(&nvt_panel_on_work);
	cancel_delayed_work_sync(&ts->pen_verify_work);
	cancel_work_sync(&nvt_panel_off_work);
	cancel_delayed_work_sync(&nvt_reinit_work);
	if (ts->pen_charge_state_change_work.func)
		cancel_work_sync(&ts->pen_charge_state_change_work);
	nvt_active_panel = NULL;

	destroy_workqueue(ts->event_wq);
	ts->event_wq = NULL;

#if defined(CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE)
	if (ts->set_touchfeature_wq) {
		destroy_workqueue(ts->set_touchfeature_wq);
		ts->set_touchfeature_wq = NULL;
	}
#endif
#ifdef CONFIG_TOUCHSCREEN_NVT_DEBUG_FS
	if (!IS_ERR_OR_NULL(ts->debugfs)) {
		debugfs_remove_recursive(ts->debugfs);
		ts->debugfs = NULL;
	}
#endif

#if NVT_TOUCH_ESD_PROTECT
	if (nvt_esd_check_wq) {
		cancel_delayed_work_sync(&nvt_esd_check_work);
		nvt_esd_check_enable(false);
		destroy_workqueue(nvt_esd_check_wq);
		nvt_esd_check_wq = NULL;
	}
#endif

#if BOOT_UPDATE_FIRMWARE
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
#endif

	if (nvt_lockdown_wq) {
		cancel_delayed_work_sync(&ts->nvt_lockdown_work);
		destroy_workqueue(nvt_lockdown_wq);
		nvt_lockdown_wq = NULL;
	}

#if WAKEUP_GESTURE
	device_init_wakeup(&ts->input_dev->dev, 0);
#endif

	nvt_irq_enable(false);
	free_irq(client->irq, ts);

	mutex_destroy(&ts->pen_switch_lock);
	mutex_destroy(&ts->power_supply_lock);
	mutex_destroy(&ts->control_lock);
	mutex_destroy(&ts->xbuf_lock);
	mutex_destroy(&ts->lock);

	nvt_gpio_deconfig(ts);

	if (ts->pen_support) {
		if (ts->pen_input_dev) {
			input_unregister_device(ts->pen_input_dev);
			ts->pen_input_dev = NULL;
		}
	}

	if (ts->input_dev) {
		input_unregister_device(ts->input_dev);
		ts->input_dev = NULL;
	}

	spi_set_drvdata(client, NULL);

	nvt_fwu_free_buf();
	if (ts->xbuf) {
		kfree(ts->xbuf);
		ts->xbuf = NULL;
	}
	kfree(ts->rbuf);
	ts->rbuf = NULL;

	if (ts) {
		kfree(ts);
		ts = NULL;
	}
}

static void nvt_ts_shutdown(struct spi_device *client)
{
	NVT_LOG("Shutdown driver...\n");
	device_remove_file(&client->dev, &dev_attr_pen_enabled);
	device_remove_file(&client->dev, &dev_attr_bringup_reports);
	device_remove_file(&client->dev, &dev_attr_bringup_status);
	WRITE_ONCE(ts->stopping, true);
	WRITE_ONCE(ts->panel_on, false);

	nvt_irq_enable(false);
	synchronize_irq(client->irq);
	cancel_delayed_work_sync(&nvt_panel_register_work);
	if (nvt_panel_cookie) {
		panel_event_notifier_unregister(nvt_panel_cookie);
		nvt_panel_cookie = NULL;
	}
	cancel_delayed_work_sync(&nvt_panel_on_work);
	cancel_work_sync(&nvt_panel_off_work);
	cancel_delayed_work_sync(&nvt_reinit_work);

	if (ts->power_supply_notifier.notifier_call) {
		power_supply_unreg_notifier(&ts->power_supply_notifier);
		ts->power_supply_notifier.notifier_call = NULL;
	}

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	if (active_panel) {
		if (mi_drm_unregister_client(&ts->drm_panel_notif))
			NVT_ERR("Error occurred while unregistering drm_panel_notifier.\n");
	}
#elif defined(_MSM_DRM_NOTIFY_H_)
	if (msm_drm_unregister_client(&ts->drm_notif))
		NVT_ERR("Error occurred while unregistering drm_notifier.\n");
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	if (fb_unregister_client(&ts->fb_notif))
		NVT_ERR("Error occurred while unregistering fb_notifier.\n");
#elif defined(CONFIG_HAS_EARLYSUSPEND)
	unregister_early_suspend(&ts->early_suspend);
#endif

#if NVT_TOUCH_MP
	nvt_mp_proc_deinit();
#endif
#if NVT_TOUCH_EXT_PROC
	nvt_extra_proc_deinit();
#endif
#if NVT_TOUCH_PROC
	nvt_flash_proc_deinit();
#endif

#if defined(NVT_PEN_CONNECT_STRATEGY)
	if (pen_charge_state_notifier_unregister_client(&ts->pen_charge_state_notifier))
		NVT_ERR("Error occurred while unregistering pen status switch state notifier.\n");
#endif
	if (ts->pen_charge_state_change_work.func)
		cancel_work_sync(&ts->pen_charge_state_change_work);
	destroy_workqueue(ts->event_wq);
	ts->event_wq = NULL;

#if CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
	if (ts->set_touchfeature_wq)
		destroy_workqueue(ts->set_touchfeature_wq);
#endif


#if NVT_TOUCH_ESD_PROTECT
	if (nvt_esd_check_wq) {
		cancel_delayed_work_sync(&nvt_esd_check_work);
		nvt_esd_check_enable(false);
		destroy_workqueue(nvt_esd_check_wq);
		nvt_esd_check_wq = NULL;
	}
#endif /* #if NVT_TOUCH_ESD_PROTECT */

#if BOOT_UPDATE_FIRMWARE
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
#endif

	if (nvt_lockdown_wq) {
		cancel_delayed_work_sync(&ts->nvt_lockdown_work);
		destroy_workqueue(nvt_lockdown_wq);
		nvt_lockdown_wq = NULL;
	}

#if WAKEUP_GESTURE
	device_init_wakeup(&ts->input_dev->dev, 0);
#endif
}

/*******************************************************
Description:
	Novatek touchscreen driver suspend function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static int32_t __maybe_unused nvt_ts_suspend(struct device *dev)
{
	uint8_t ret = 0;
	uint8_t buf[4] = {0};
#if MT_PROTOCOL_B
	uint32_t i = 0;
	int enable = 0;
#endif

	mutex_lock(&ts->control_lock);
	pm_stay_awake(dev);
	ts->ic_state = NVT_IC_SUSPEND_IN;

	if (!ts->db_wakeup) {
		nvt_irq_enable(false);
		synchronize_irq(ts->client->irq);
	}

#if NVT_TOUCH_ESD_PROTECT
	NVT_LOG("cancel delayed work sync\n");
	cancel_delayed_work_sync(&nvt_esd_check_work);
	nvt_esd_check_enable(false);
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	mutex_lock(&ts->lock);

	NVT_LOG("start\n");

	if (!ts->firmware_loaded)
		goto suspend_quiet;

	bTouchIsAwake = 0;
	if (ts->db_wakeup & 0x01 || ts->db_wakeup & 0x02) {
		int pg_rc, wr_rc, wr7b_rc;
		pg_rc = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0x13;
		wr_rc = CTP_SPI_WRITE(ts->client, buf, 2);
		if (!nvt_irq_wake_armed && enable_irq_wake(ts->client->irq) == 0)
			nvt_irq_wake_armed = true;
		enable = (ts->db_wakeup & 0x02);
		memset(buf, 0, sizeof(buf));
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0x7B;
		buf[2] = !!enable;
		msleep(250);
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
		wr7b_rc = CTP_SPI_WRITE(ts->client, buf, 3);
		pr_info("NVT-ts: dt2w suspend 0x13+0x7B(%d): pg=%d w13=%d w7b=%d irq=%u db=0x%02x\n",
			!!enable, pg_rc, wr_rc, wr7b_rc, READ_ONCE(ts->irq_enabled), ts->db_wakeup);
	} else if (ts->db_wakeup == 0) {
		/*---write command to enter "deep sleep mode"---*/
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0x11;
		CTP_SPI_WRITE(ts->client, buf, 2);
		if (ts->ts_pinctrl) {
			ret = pinctrl_select_state(ts->ts_pinctrl, ts->pinctrl_state_suspend);
			if (ret < 0) {
				NVT_ERR("Failed to select %s pinstate %d\n",
					PINCTRL_STATE_SUSPEND, ret);
			}
		} else {
			NVT_ERR("Failed to init pinctrl\n");
		}
	}
suspend_quiet:
	bTouchIsAwake = 0;
	if (!ts->db_wakeup) ts->firmware_loaded = false;
	mutex_unlock(&ts->lock);

	/* release all touches */
#if MT_PROTOCOL_B
	for (i = 0; i < ts->max_touch_num; i++) {
		input_mt_slot(ts->input_dev, i);
		input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0);
		input_report_abs(ts->input_dev, ABS_MT_PRESSURE, 0);
		input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, 0);
	}
#endif
	input_report_key(ts->input_dev, BTN_TOUCH, 0);
#if !MT_PROTOCOL_B
	input_mt_sync(ts->input_dev);
#endif
	input_sync(ts->input_dev);

	/* release pen event */
	if (ts->pen_support) {
		input_report_abs(ts->pen_input_dev, ABS_X, 0);
		input_report_abs(ts->pen_input_dev, ABS_Y, 0);
		input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 0);
		input_report_abs(ts->pen_input_dev, ABS_TILT_X, 0);
		input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 0);
		input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 0);
		input_report_key(ts->pen_input_dev, BTN_TOUCH, 0);
		input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 0);
		input_sync(ts->pen_input_dev);
	}

	msleep(50);

	if (likely(ts->ic_state == NVT_IC_SUSPEND_IN))
		ts->ic_state = NVT_IC_SUSPEND_OUT;
	else
		NVT_ERR("IC state may error,caused by suspend/resume flow, please CHECK!!");

	NVT_LOG("end\n");
	pm_relax(dev);
	mutex_unlock(&ts->control_lock);

	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen driver resume function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static int32_t __maybe_unused nvt_ts_resume(struct device *dev)
{
	return nvt_start_touch();
}


#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
static int nvt_drm_panel_notifier_callback(struct notifier_block *self, unsigned long event, void *data)
{
	//struct drm_panel_notifier *evdata = data;
	struct mi_drm_notifier *evdata = data;
	int *blank;
	struct nvt_ts_data *ts =
		container_of(self, struct nvt_ts_data, drm_panel_notif);

	if (!evdata)
		return 0;

	if (evdata->data && ts) {
		blank = evdata->data;
		if (event == MI_DRM_PRE_EVENT_BLANK) {
			if (*blank == MI_DRM_BLANK_POWERDOWN) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				flush_workqueue(ts->event_wq);
				nvt_ts_suspend(&ts->client->dev);
			}
		} else if (event == MI_DRM_EVENT_BLANK) {
			if (*blank == MI_DRM_BLANK_UNBLANK) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				flush_workqueue(ts->event_wq);
				queue_work(ts->event_wq, &ts->resume_work);
			}
		}
	}

	return 0;
}
#elif defined(_MSM_DRM_NOTIFY_H_)
static int nvt_drm_notifier_callback(struct notifier_block *self, unsigned long event, void *data)
{
	struct msm_drm_notifier *evdata = data;
	int *blank;
	struct nvt_ts_data *ts =
		container_of(self, struct nvt_ts_data, drm_notif);

	if (!evdata || (evdata->id != 0))
		return 0;

	if (evdata->data && ts) {
		blank = evdata->data;
		if (event == MSM_DRM_EARLY_EVENT_BLANK) {
			if (*blank == MSM_DRM_BLANK_POWERDOWN) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				nvt_ts_suspend(&ts->client->dev);
			}
		} else if (event == MSM_DRM_EVENT_BLANK) {
			if (*blank == MSM_DRM_BLANK_UNBLANK) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				nvt_ts_resume(&ts->client->dev);
			}
		}
	}

	return 0;
}
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
static int nvt_fb_notifier_callback(struct notifier_block *self, unsigned long event, void *data)
{
	struct fb_event *evdata = data;
	int *blank;
	struct nvt_ts_data *ts =
		container_of(self, struct nvt_ts_data, fb_notif);

	if (evdata && evdata->data && event == FB_EARLY_EVENT_BLANK) {
		blank = evdata->data;
		if (*blank == FB_BLANK_POWERDOWN) {
			NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
			nvt_ts_suspend(&ts->client->dev);
		}
	} else if (evdata && evdata->data && event == FB_EVENT_BLANK) {
		blank = evdata->data;
		if (*blank == FB_BLANK_UNBLANK) {
			NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
			nvt_ts_resume(&ts->client->dev);
		}
	}

	return 0;
}
#elif defined(CONFIG_HAS_EARLYSUSPEND)
/*******************************************************
Description:
	Novatek touchscreen driver early suspend function.

return:
	n.a.
*******************************************************/
static void nvt_ts_early_suspend(struct early_suspend *h)
{
	nvt_ts_suspend(ts->client, PMSG_SUSPEND);
}

/*******************************************************
Description:
	Novatek touchscreen driver late resume function.

return:
	n.a.
*******************************************************/
static void nvt_ts_late_resume(struct early_suspend *h)
{
	nvt_ts_resume(ts->client);
}
#endif

static const struct spi_device_id nvt_ts_id[] = {
	{ NVT_SPI_NAME, 0 },
	{ "NVT-ts-spi", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, nvt_ts_id);

#ifdef CONFIG_OF
static struct of_device_id nvt_match_table[] = {
	{ .compatible = "novatek,NVT-ts-spi",},
	{ },
};
MODULE_DEVICE_TABLE(of, nvt_match_table);
#endif

#ifdef CONFIG_PM
static int nvt_pm_suspend(struct device *dev)
{
	NVT_LOG("system enters into pm_suspend");
	if (device_may_wakeup(dev) && ts->db_wakeup && !nvt_pm_irq_wake_armed) {
		NVT_LOG("enable touch irq wake\n");
		if (enable_irq_wake(ts->client->irq) == 0)
			nvt_pm_irq_wake_armed = true;
	}
	ts->dev_pm_suspend = true;
	reinit_completion(&ts->dev_pm_suspend_completion);
	NVT_LOG("system enters into pm_suspend2");
	return 0;
}

static int nvt_pm_resume(struct device *dev)
{
	NVT_LOG("system resume from pm_suspend");
	if (nvt_pm_irq_wake_armed) {
		NVT_LOG("disable touch irq wake\n");
		disable_irq_wake(ts->client->irq);
		nvt_pm_irq_wake_armed = false;
	}
	ts->dev_pm_suspend = false;
	complete(&ts->dev_pm_suspend_completion);
	NVT_LOG("system resume from pm_suspend2");
	return 0;
}

static const struct dev_pm_ops nvt_dev_pm_ops = {
	.suspend = nvt_pm_suspend,
	.resume = nvt_pm_resume,
};
#endif

static struct spi_driver nvt_spi_driver = {
	.probe		= nvt_ts_probe,
	.remove		= nvt_ts_remove,
	.shutdown	= nvt_ts_shutdown,
	.id_table	= nvt_ts_id,
	.driver = {
		.name	= NVT_SPI_NAME,
		.owner	= THIS_MODULE,
#ifdef CONFIG_OF
		.of_match_table = nvt_match_table,
#endif
#ifdef CONFIG_PM
		.pm = &nvt_dev_pm_ops,
#endif
	},
};

static bool nvt_off_charger_mode(void)
{
	bool charger_mode = false;
	char charger_node[8] = {'\0'};
	char *chose = (char *) strnstr("",
				"androidboot.mode=", 0);
	if (chose) {
		memcpy(charger_node, (chose + strlen("androidboot.mode=")),
			sizeof(charger_node) - 1);
		NVT_LOG("%s: charger_node is %s\n", __func__, charger_node);
		if (!strncmp(charger_node, "charger", strlen("charger"))) {
			charger_mode = true;
		}
	}
	return charger_mode;
}

/*******************************************************
Description:
	Driver Install function.

return:
	Executive Outcomes. 0---succeed. not 0---failed.
********************************************************/
static int32_t __init nvt_driver_init(void)
{
	int32_t ret = 0;

	NVT_LOG("start\n");

	if (nvt_off_charger_mode()) {
		NVT_LOG("off_charger states, %s exit", __func__);
		return 0;
	}

	//---add spi driver---
	ret = spi_register_driver(&nvt_spi_driver);
	if (ret) {
		NVT_ERR("failed to add spi driver");
		goto err_driver;
	}

	NVT_LOG("finished\n");

err_driver:
	return ret;
}

/*******************************************************
Description:
	Driver uninstall function.

return:
	n.a.
********************************************************/
static void __exit nvt_driver_exit(void)
{
	spi_unregister_driver(&nvt_spi_driver);
}

#if (defined(CONFIG_DRM_PANEL) && !defined(NVT_NO_DISPLAY_NOTIFIER))
late_initcall(nvt_driver_init);
#else
module_init(nvt_driver_init);
#endif
module_exit(nvt_driver_exit);

MODULE_DESCRIPTION("Novatek Touchscreen Driver");
MODULE_LICENSE("GPL");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 4, 0)
MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
#endif
