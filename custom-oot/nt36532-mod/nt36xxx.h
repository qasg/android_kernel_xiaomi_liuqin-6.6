/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 *
 * $Revision: 103375 $
 * $Date: 2022-07-29 10:34:16 +0800 (週五, 29 七月 2022) $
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
#ifndef 	_LINUX_NVT_TOUCH_H
#define		_LINUX_NVT_TOUCH_H

#include <linux/delay.h>
#include <linux/input.h>
#include <linux/of.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/power_supply.h>

#ifdef CONFIG_HAS_EARLYSUSPEND
#include <linux/earlysuspend.h>
#endif

#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
#include "../xiaomi/xiaomi_touch.h"
#endif

#include "nt36xxx_mem_map.h"

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
#define HAVE_PROC_OPS
#define liuqin_stub_dsi_lockdown 1
/* LIUQIN: provided by the vendor display driver on stock; optional here. */
static inline int dsi_panel_lockdown_info_read(unsigned char *plockdowninfo)
{
	return -ENODEV;
}
#endif

#ifdef CONFIG_MTK_SPI
/* Please copy mt_spi.h file under mtk spi driver folder */
#include "mt_spi.h"
#endif

#ifdef CONFIG_SPI_MT65XX
#include <linux/platform_data/spi-mt65xx.h>
#endif

#define NVT_DEBUG 1

//---GPIO number---
#define NVTTOUCH_RST_PIN 980
#define NVTTOUCH_INT_PIN 943

#define NVT_LOCKDOWN_SIZE 8
#define PINCTRL_STATE_ACTIVE		"pmx_ts_active"
#define PINCTRL_STATE_SUSPEND		"pmx_ts_suspend"

//---INT trigger mode---
//#define IRQ_TYPE_EDGE_RISING 1
//#define IRQ_TYPE_EDGE_FALLING 2
#define INT_TRIGGER_TYPE IRQ_TYPE_EDGE_RISING

//---bus transfer length---
#define BUS_TRANSFER_LENGTH  256

//---SPI driver info.---
#define NVT_SPI_NAME "NVT-ts"

/*
 * Probe/status chatter is debug-only: the vendor driver printed every probe
 * step at KERN_ERR, which filled several screens of the boot log.  Real
 * failures still use NVT_ERR below.  Enable these with dynamic debug, e.g.
 *   echo 'file nt36xxx.c +p' > /sys/kernel/debug/dynamic_debug/control
 */
#define NVT_LOG(fmt, args...)    pr_debug("[%s] %s %d: " fmt, NVT_SPI_NAME, __func__, __LINE__, ##args)
#define NVT_ERR(fmt, args...)    pr_err("[%s] %s %d: " fmt, NVT_SPI_NAME, __func__, __LINE__, ##args)

//---Input device info.---
#define NVT_TS_NAME "NVTCapacitiveTouchScreen"
#define NVT_PEN_NAME "NVTCapacitivePen"

//---Touch info.---
#define TOUCH_DEFAULT_MAX_WIDTH 1800
#define TOUCH_DEFAULT_MAX_HEIGHT 2880
#define TOUCH_MAX_FINGER_NUM 10
#define TOUCH_KEY_NUM 0
#if TOUCH_KEY_NUM > 0
extern const uint16_t touch_key_array[TOUCH_KEY_NUM];
#endif
#define TOUCH_FORCE_NUM 1000
//---for Pen---
#define PEN_PRESSURE_MAX (4095)
#define PEN_DISTANCE_MAX (1)
#define PEN_TILT_MIN (-60)
#define PEN_TILT_MAX (60)

/* Enable only when module have tp reset pin and connected to host */
#define NVT_TOUCH_SUPPORT_HW_RST 0

//---Customerized func.---
#define NVT_TOUCH_PROC 1
#define NVT_TOUCH_EXT_PROC 1
#define NVT_TOUCH_MP 0
#define NVT_SAVE_TEST_DATA_IN_FILE 0
#define MT_PROTOCOL_B 1
#define WAKEUP_GESTURE 1
#if WAKEUP_GESTURE
extern const uint16_t gesture_key_array[];
#endif
#define BOOT_UPDATE_FIRMWARE 1
/* LIUQIN: this is a host-download (RAM code) controller.  The stock vendor
 * image ships m81 images for both panel suppliers; nvt_match_fw() picks the
 * one selected by the display panel node in the boot arguments.
 */
#define BOOT_UPDATE_FIRMWARE_NAME "novatek_nt36532_m81_fw_csot.bin"
#define MP_UPDATE_FIRMWARE_NAME   "novatek_nt36532_m81_mp_csot.bin"
#define BOOT_UPDATE_FIRMWARE_NAME_TM "novatek_nt36532_m81_fw_tm.bin"
#define MP_UPDATE_FIRMWARE_NAME_TM   "novatek_nt36532_m81_mp_tm.bin"
#define DEFAULT_DEBUG_FW_NAME     "novatek_debug_fw.bin"
#define DEFAULT_DEBUG_MP_NAME     "novatek_debug_mp.bin"
#define NVT_SUPER_RESOLUTION_N 10
#if NVT_SUPER_RESOLUTION_N
#define POINT_DATA_LEN 108
#else
#define POINT_DATA_LEN 65
#endif
#define POINT_DATA_CHECKSUM 1
#define POINT_DATA_CHECKSUM_LEN 65

//---ESD Protect.---
#define NVT_TOUCH_ESD_PROTECT 0
#define NVT_TOUCH_ESD_CHECK_PERIOD 1500	/* ms */
#define NVT_TOUCH_WDT_RECOVERY 1

#define CHECK_PEN_DATA_CHECKSUM 0
#define NVT_PEN_CONNECT_STRATEGY

#if BOOT_UPDATE_FIRMWARE
#define SIZE_4KB 4096
#define FLASH_SECTOR_SIZE SIZE_4KB
#define FW_BIN_VER_OFFSET (fw_need_write_size - SIZE_4KB)
#define FW_BIN_VER_BAR_OFFSET (FW_BIN_VER_OFFSET + 1)
#define NVT_FLASH_END_FLAG_LEN 3
#define NVT_FLASH_END_FLAG_ADDR (fw_need_write_size - NVT_FLASH_END_FLAG_LEN)
#endif

enum nvt_ic_state {
	NVT_IC_SUSPEND_IN,
	NVT_IC_SUSPEND_OUT,
	NVT_IC_RESUME_IN,
	NVT_IC_RESUME_OUT,
	NVT_IC_INIT,
};

struct nvt_config_info {
	u8 tp_vendor;
	u8 tp_color;
	u8 display_maker;
	u8 glass_vendor;
	const char *nvt_fw_name;
	const char *nvt_mp_name;
	const char *nvt_limit_name;
};

#include "nt36xxx_liuqin.h"

struct nvt_ts_data {
	struct spi_device *client;
	struct input_dev *input_dev;
	/* Control workers serialize IRQ masking before taking the SPI mutex. */
	struct mutex control_lock;
	bool stopping;
	bool panel_on;
	bool firmware_loaded;
	bool recovery_pending;
	u32 recovery_attempts;
	u32 valid_packets;
	u32 bad_packets;
	u32 consecutive_bad_packets;
	u32 reset_packets;
	u32 firmware_attempts;
	u32 reset_signature_packets;
	u8 consecutive_reset_packets;
	u8 recovery_reset_byte;
	u8 last_reset_state[5];
	struct nvt_liuqin_report_snapshot first_bad_report;
	struct nvt_liuqin_report_snapshot first_reset_report;
	struct nvt_liuqin_report_snapshot confirmed_reset_report;
	int last_fw_error;
	struct delayed_work nvt_fwu_work;
	struct delayed_work nvt_lockdown_work;
	struct mutex power_supply_lock;
	struct work_struct power_supply_work;
	struct notifier_block power_supply_notifier;
	int is_usb_exist;
	int db_wakeup;
#if defined(NVT_PEN_CONNECT_STRATEGY)
	struct work_struct pen_charge_state_change_work;
	struct notifier_block pen_charge_state_notifier;
	bool pen_bluetooth_connect;
	bool pen_charge_connect;
	bool game_mode_enable;
	struct device *dev;
	int pen_count;
	bool pen_shield_flag;
#endif
	struct mutex pen_switch_lock;
	int ic_state;
	int gesture_command_delayed;
	bool dev_pm_suspend;
	struct completion dev_pm_suspend_completion;
	uint16_t addr;
	int8_t phys[32];
#if defined(CONFIG_DRM_PANEL)
	struct notifier_block drm_panel_notif;
#elif defined(_MSM_DRM_NOTIFY_H_)
	struct notifier_block drm_notif;
#elif (defined(CONFIG_FB) && !defined(NVT_NO_DISPLAY_NOTIFIER))
	struct notifier_block fb_notif;
#elif defined(CONFIG_HAS_EARLYSUSPEND)
	struct early_suspend early_suspend;
#endif
	uint32_t config_array_size;
	struct nvt_config_info *config_array;
	const char *fw_name;
	const char *mp_name;
	bool lkdown_readed;
	u8 lockdown_info[NVT_LOCKDOWN_SIZE];
	uint8_t fw_ver;
	uint8_t x_num;
	uint8_t y_num;
	uint16_t abs_x_max;
	uint16_t abs_y_max;
	uint8_t max_touch_num;
	uint8_t max_button_num;
	uint32_t int_trigger_type;
#ifdef CONFIG_TOUCHSCREEN_XIAOMI_TOUCHFEATURE
	u32 gamemode_config[3][5];
	struct workqueue_struct *set_touchfeature_wq;
	struct work_struct set_touchfeature_work;
#endif
	int32_t irq_gpio;
	uint32_t irq_flags;
	int32_t reset_gpio;
	uint32_t reset_flags;
	int32_t lcd_id_gpio;
	int32_t lcd_id_value;
	struct mutex lock;
	const struct nvt_ts_mem_map *mmap;
	uint8_t hw_crc;
	uint8_t auto_copy;
	uint16_t nvt_pid;
	uint8_t *rbuf;
	uint8_t *xbuf;
	struct mutex xbuf_lock;
	bool irq_enabled;
	bool pen_support;
	bool stylus_resol_double;
	bool fw_debug;
	uint8_t x_gang_num;
	uint8_t y_gang_num;
	uint8_t debug_flag;
	struct input_dev *pen_input_dev;
	bool pen_input_dev_enable;
	bool stylus_posture;
	struct delayed_work pen_verify_work;
	u8 pen_verify_retries, pen_last_ack, pen_last_retries;
	u32 pen_cmd_ok, pen_cmd_fail, pen_pkt_01, pen_pkt_f0, pen_pkt_ff, pen_pkt_unk;
	u32 esd_heartbeat_packets;
	u32 pen_p_last;
	u32 pen_p_max;
	bool pen_p_have;
	u32 pen_p_filt;
	s8 pen_p_streak_dir;
	u8 pen_p_streak_cnt;
	u8 pen_p_zero_cnt;
	u32 pen_p_glitches;
	u32 pen_p_hw_drops, pen_p_hw_leaks, pen_p_raw_prev;
	u8 pen_rf_mode;
	int pen_rf_rc;
#define NVT_PEN_DROP_RING 64
	struct { u32 ms; u16 raw, prev, filt; u8 streak, flags; } pen_drop_ring[NVT_PEN_DROP_RING];
	u32 pen_drop_head;
#define NVT_PEN_MED_WIN 7
	u16 pen_p_win[NVT_PEN_MED_WIN];
	u8 pen_p_win_cnt, pen_p_win_idx;
	int8_t pen_phys[32];
	int result_type;
	int panel_index;
#ifdef CONFIG_TOUCHSCREEN_NVT_DEBUG_FS
	struct dentry *debugfs;
#endif
	uint32_t chip_ver_trim_addr;
	uint32_t swrst_sif_addr;
	uint32_t crc_err_flag_addr;
#ifdef CONFIG_MTK_SPI
	struct mt_chip_conf spi_ctrl;
#endif
#ifdef CONFIG_SPI_MT65XX
    struct mtk_chip_config spi_ctrl;
#endif
	struct pinctrl *ts_pinctrl;
	struct pinctrl_state *pinctrl_state_active;
	struct pinctrl_state *pinctrl_state_suspend;
	struct workqueue_struct *event_wq;
	struct work_struct resume_work;
};

#if NVT_TOUCH_PROC
struct nvt_flash_data{
	rwlock_t lock;
};
#endif

typedef enum {
	RESET_STATE_INIT = 0xA0,// IC reset
	RESET_STATE_REK,		// ReK baseline
	RESET_STATE_REK_FINISH,	// baseline is ready
	RESET_STATE_NORMAL_RUN,	// normal run
	RESET_STATE_MAX  = 0xAF
} RST_COMPLETE_STATE;

typedef enum {
    EVENT_MAP_HOST_CMD                      = 0x50,
    EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE   = 0x51,
    EVENT_MAP_RESET_COMPLETE                = 0x60,
    EVENT_MAP_FWINFO                        = 0x78,
    EVENT_MAP_PROJECTID                     = 0x9A,
} SPI_EVENT_MAP;

//---SPI READ/WRITE---
#define SPI_WRITE_MASK(a)	(a | 0x80)
#define SPI_READ_MASK(a)	(a & 0x7F)

#define DUMMY_BYTES (1)
#define NVT_TRANSFER_LEN	(63*1024)
#define NVT_READ_LEN		(2*1024)
#define NVT_XBUF_LEN		(NVT_TRANSFER_LEN+1+DUMMY_BYTES)

typedef enum {
	NVTWRITE = 0,
	NVTREAD  = 1
} NVT_SPI_RW;

//---extern structures---
extern struct nvt_ts_data *ts;

//---extern functions---
int32_t CTP_SPI_READ(struct spi_device *client, uint8_t *buf, uint16_t len);
int32_t CTP_SPI_WRITE(struct spi_device *client, uint8_t *buf, uint16_t len);
int nvt_bootloader_reset(void);
void nvt_eng_reset(void);
void nvt_sw_reset(void);
void nvt_sw_reset_idle(void);
int nvt_boot_ready(void);
int nvt_fw_crc_enable(void);
int nvt_tx_auto_copy_mode(void);
void nvt_read_fw_history(uint32_t fw_history_addr);
void nvt_match_fw(void);
int nvt_start_touch(void);
int32_t nvt_update_firmware(const char *firmware_name);
void nvt_fwu_free_buf(void);
int32_t nvt_check_fw_reset_state(RST_COMPLETE_STATE check_reset_state);
int32_t nvt_get_fw_info(void);
int32_t nvt_clear_fw_status(void);
int32_t nvt_check_fw_status(void);
int32_t nvt_set_page(uint32_t addr);
int32_t nvt_wait_auto_copy(void);
int32_t nvt_write_addr(uint32_t addr, uint8_t data);
bool nvt_get_dbgfw_status(void);
#if NVT_TOUCH_ESD_PROTECT
extern void nvt_esd_check_enable(uint8_t enable);
#endif /* #if NVT_TOUCH_ESD_PROTECT */
int switch_pen_input_device(void);
#endif /* _LINUX_NVT_TOUCH_H */
