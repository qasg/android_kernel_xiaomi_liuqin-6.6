// SPDX-License-Identifier: GPL-2.0
/*
 * Private RNDIS parser instance for usb_f_gsi.
 *
 * The GSI function links its own copy of the RNDIS parser when
 * CONFIG_USB_F_RNDIS is disabled.  usb_f_rndis still exports the global
 * rndis_* helpers, so this copy must not export them again: two modules
 * exporting the same symbols makes the second one fail to load with
 * "exports duplicate symbol", which leaves the rndis function driver
 * unavailable and breaks USB tethering.
 */

#define RNDIS_NO_EXPORT
#include "rndis.c"
