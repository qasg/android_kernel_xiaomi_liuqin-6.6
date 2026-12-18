/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _NVT_LIUQIN_PROTOCOL_H
#define _NVT_LIUQIN_PROTOCOL_H

#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>

#define NVT_LIUQIN_WIDTH 1800U
#define NVT_LIUQIN_HEIGHT 2880U
#define NVT_LIUQIN_COORD_SCALE 10U
#define NVT_LIUQIN_MAX_RECOVERIES 32U
#define NVT_LIUQIN_REPORT_BYTES 108U
#define NVT_LIUQIN_RESET_CONFIRM_FRAMES 11U

struct nvt_liuqin_report_snapshot {
	bool valid;
	u16 length;
	int error;
	u32 firmware_attempt;
	u8 data[NVT_LIUQIN_REPORT_BYTES];
};

/* Keep the first observed packet, not a later copy after firmware recovery. */
static inline bool nvt_liuqin_capture_report(
		struct nvt_liuqin_report_snapshot *snapshot, const u8 *buf,
		size_t wire_length, int error, u32 firmware_attempt)
{
	if (!snapshot || !buf || wire_length < 2 ||
	    wire_length > NVT_LIUQIN_REPORT_BYTES + 1 || snapshot->valid)
		return false;
	memcpy(snapshot->data, buf + 1, wire_length - 1);
	snapshot->length = wire_length - 1;
	snapshot->error = error;
	snapshot->firmware_attempt = firmware_attempt;
	snapshot->valid = true;
	return true;
}

static inline bool nvt_liuqin_pen_enabled(bool bluetooth, bool charging,
					 bool game_mode)
{
	return bluetooth && !charging && !game_mode;
}

/* The bootloader's module ID is independent of screen rotation. */
static inline int nvt_liuqin_panel_variant(const char *bootargs)
{
	if (!bootargs)
		return 0;
	if (strstr(bootargs, "mdss_dsi_m81_42_"))
		return 1; /* CSOT (all revisions); the TM image mirrors one cascade half. */
	if (strstr(bootargs, "mdss_dsi_m81_36_"))
		return 2; /* Tianma (all revisions) */
	return 0;
}

/* FWINFO may express the extent in pixels or in tenth-pixel wire units. */
static inline int nvt_liuqin_fw_extent(const u8 *buf, size_t len,
				     u16 *width, u16 *height)
{
	u32 x, y;

	if (!buf || len < 39)
		return -EINVAL;
	if ((unsigned int)buf[1] + buf[2] != 0xff)
		return -EBADMSG;
	x = ((u32)buf[5] << 8) | buf[6];
	y = ((u32)buf[7] << 8) | buf[8];
	if (x == NVT_LIUQIN_WIDTH * NVT_LIUQIN_COORD_SCALE &&
	    y == NVT_LIUQIN_HEIGHT * NVT_LIUQIN_COORD_SCALE) {
		x /= NVT_LIUQIN_COORD_SCALE;
		y /= NVT_LIUQIN_COORD_SCALE;
	}
	if (x != NVT_LIUQIN_WIDTH || y != NVT_LIUQIN_HEIGHT)
		return -ERANGE;
	*width = x;
	*height = y;
	return 0;
}

/* Reset/ESD signatures are not contact packets and have no point checksum. */
static inline bool nvt_liuqin_signature(const u8 *buf, u8 byte)
{
	unsigned int i;

	for (i = 1; i < 7; i++) {
		if (buf[i] != byte)
			return false;
	}
	return true;
}

/* The original vendor loop accepts FD/FE independently in all six bytes. */
static inline bool nvt_liuqin_reset_signature(const u8 *buf)
{
	unsigned int i;

	for (i = 1; i < 7; i++) {
		if (buf[i] != 0xfd && buf[i] != 0xfe)
			return false;
	}
	return true;
}

/* Stock confirms eleven consecutive FD/FE reports; an intervening frame
 * clears the streak. The caller must never submit a reset report as input.
 */
static inline bool nvt_liuqin_reset_confirmed(const u8 *buf, u8 *streak)
{
	if (!nvt_liuqin_reset_signature(buf)) {
		*streak = 0;
		return false;
	}
	if (*streak < NVT_LIUQIN_RESET_CONFIRM_FRAMES)
		++*streak;
	if (*streak >= NVT_LIUQIN_RESET_CONFIRM_FRAMES) {
		*streak = 0;
		return true;
	}
	return false;
}

static inline bool nvt_liuqin_recovery_allowed(bool stopping, bool panel_on,
					     unsigned int attempts)
{
	return !stopping && panel_on && attempts < NVT_LIUQIN_MAX_RECOVERIES;
}

static inline int nvt_liuqin_contact(const u8 *buf, unsigned int slot,
				    u16 width, u16 height, u32 *x, u32 *y)
{
	unsigned int pos = 1 + 6 * slot;
	u32 raw_x, raw_y;

	if (slot >= 10)
		return -EINVAL;
	raw_x = ((u32)buf[pos + 1] << 8) | buf[pos + 2];
	raw_y = ((u32)buf[pos + 3] << 8) | buf[pos + 4];
	if (raw_x >= (u32)width * NVT_LIUQIN_COORD_SCALE ||
	    raw_y >= (u32)height * NVT_LIUQIN_COORD_SCALE)
		return -ERANGE;
	*x = raw_x;
	*y = raw_y;
	return 0;
}

#endif
