// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <sound/pcm.h>
#include "../slimbus/slimbus.h"
#include "btpower.h"
#include "btfm_slim.h"
#include "btfm_slim_wcn3990.h"

#define SLIM_MANF_ID_QCOM 0x217
#define SLIM_PROD_CODE 0x221
#define DELAY_FOR_PORT_OPEN_MS 200

/* The machine uses one named codec. Also serializes status with devres release. */
static DEFINE_SPINLOCK(btfm_slim_device_lock);
static struct btfmslim *btfm_slim_owner;

static bool btfm_slim_addresses_valid(struct btfmslim *btfmslim)
{
	return !READ_ONCE(btfmslim->detached) && btfmslim->slim_pgd &&
	       btfmslim->slim_ifd &&
	       READ_ONCE(btfmslim->slim_pgd->is_laddr_valid) &&
	       READ_ONCE(btfmslim->slim_ifd->is_laddr_valid);
}

bool btfm_slim_hw_ready(struct btfmslim *btfmslim)
{
	lockdep_assert_held(&btfmslim->io_lock);
	return !READ_ONCE(btfmslim->removing) && btfmslim->enabled &&
	       !btfmslim->transport_error &&
	       btfmslim->enabled_generation == atomic_read(&btfmslim->generation) &&
	       btfm_slim_addresses_valid(btfmslim);
}

int btfm_slim_write(struct btfmslim *btfmslim, uint16_t reg,
		   uint8_t value, uint8_t pgd)
{
	struct slim_device *sdev;
	int ret;

	if (!btfmslim || pgd > 1)
		return -EINVAL;
	lockdep_assert_held(&btfmslim->io_lock);
	sdev = pgd ? btfmslim->slim_pgd : btfmslim->slim_ifd;
	if (READ_ONCE(btfmslim->detached) || !sdev ||
	    !READ_ONCE(sdev->is_laddr_valid))
		return -ENODEV;
	if (reg >= 0xc00 - SLAVE_SLIM_REG_OFFSET)
		return -EINVAL;
	mutex_lock(&btfmslim->xfer_lock);
	ret = slim_writeb(sdev, SLAVE_SLIM_REG_OFFSET + reg, value);
	mutex_unlock(&btfmslim->xfer_lock);
	/* A timed-out transaction is not replayed as if it never reached hardware. */
	return ret;
}

int btfm_slim_read(struct btfmslim *btfmslim, uint32_t reg, uint8_t pgd)
{
	struct slim_device *sdev;
	int ret;

	if (!btfmslim || pgd > 1)
		return -EINVAL;
	lockdep_assert_held(&btfmslim->io_lock);
	sdev = pgd ? btfmslim->slim_pgd : btfmslim->slim_ifd;
	if (READ_ONCE(btfmslim->detached) || !sdev ||
	    !READ_ONCE(sdev->is_laddr_valid))
		return -ENODEV;
	if (reg >= 0xc00 - SLAVE_SLIM_REG_OFFSET)
		return -EINVAL;
	mutex_lock(&btfmslim->xfer_lock);
	ret = slim_readb(sdev, SLAVE_SLIM_REG_OFFSET + reg);
	mutex_unlock(&btfmslim->xfer_lock);
	return ret; /* Zero is a valid register value. */
}

struct btfmslim_ch *btfm_slim_find_channel(struct btfmslim *btfmslim,
	unsigned int id, unsigned int *count, bool *rxport)
{
	struct btfmslim_ch *channels;
	unsigned int i, n;

	if (!btfmslim || !count || !rxport || id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return NULL;
	*rxport = id == BTFM_BT_SCO_A2DP_SLIM_RX ||
		  id == BTFM_BT_SPLIT_A2DP_SLIM_RX;
	channels = *rxport ? btfmslim->rx_chs : btfmslim->tx_chs;
	n = *rxport ? btfmslim->num_rx_port : btfmslim->num_tx_port;
	*count = 0;
	if (!channels)
		return NULL;
	for (i = 0; i < n; i++) {
		unsigned int first = i;

		if (channels[i].id != id)
			continue;
		while (i < n && channels[i].id == id) {
			(*count)++;
			i++;
		}
		return &channels[first];
	}
	return NULL;
}

static uint16_t btfm_slim_product_code(int version, uint16_t fallback)
{
	switch (version) {
	case QCA_HSP_SOC_ID_0100:
	case QCA_HSP_SOC_ID_0110:
	case QCA_HSP_SOC_ID_0200:
	case QCA_HSP_SOC_ID_0210:
	case QCA_HSP_SOC_ID_1201:
	case QCA_HSP_SOC_ID_1211:
		return SLIM_PROD_CODE;
	case QCA_MOSELLE_SOC_ID_0100:
	case QCA_MOSELLE_SOC_ID_0110:
		return 0x222;
	case QCA_HAMILTON_SOC_ID_0100:
	case QCA_HAMILTON_SOC_ID_0101:
	case QCA_HAMILTON_SOC_ID_0200:
	case QCA_CHEROKEE_SOC_ID_0200:
	case QCA_CHEROKEE_SOC_ID_0201:
	case QCA_CHEROKEE_SOC_ID_0210:
	case QCA_CHEROKEE_SOC_ID_0211:
	case QCA_CHEROKEE_SOC_ID_0310:
	case QCA_CHEROKEE_SOC_ID_0320:
	case QCA_CHEROKEE_SOC_ID_0320_UMC:
	case QCA_APACHE_SOC_ID_0100:
	case QCA_APACHE_SOC_ID_0110:
	case QCA_APACHE_SOC_ID_0120:
	case QCA_APACHE_SOC_ID_0121:
	case QCA_COMANCHE_SOC_ID_0101:
	case QCA_COMANCHE_SOC_ID_0110:
	case QCA_COMANCHE_SOC_ID_0120:
	case QCA_COMANCHE_SOC_ID_0130:
	case QCA_COMANCHE_SOC_ID_4130:
	case QCA_COMANCHE_SOC_ID_5120:
	case QCA_COMANCHE_SOC_ID_5130:
		return 0x220;
	default:
		return fallback;
	}
}

static bool btfm_slim_has_ports(struct btfmslim *btfmslim)
{
	unsigned int id;

	for (id = 0; id < BTFM_SLIM_NUM_CODEC_DAIS; id++)
		if (btfmslim->dais[id].sruntime && btfmslim->dais[id].sruntime->ports)
			return true;
	return false;
}

static void btfm_slim_unpin_if_idle(struct btfmslim *btfmslim)
{
	if (btfmslim->owner_pinned && !btfm_slim_has_ports(btfmslim)) {
		btfmslim->owner_pinned = false;
		module_put(THIS_MODULE);
	}
}

static void btfm_slim_put_addresses(struct btfmslim *btfmslim)
{
	if (btfmslim->slim_ifd)
		put_device(&btfmslim->slim_ifd->dev);
	if (btfmslim->slim_pgd)
		put_device(&btfmslim->slim_pgd->dev);
	btfmslim->slim_ifd = NULL;
	btfmslim->slim_pgd = NULL;
}

int btfm_slim_free_stream(struct btfmslim *btfmslim, unsigned int id)
{
	struct btfm_slim_codec_dai_data *data;
	int ret;

	lockdep_assert_held(&btfmslim->io_lock);
	if (id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	data = &btfmslim->dais[id];
	if (!data->sruntime)
		return 0;
	if (data->sruntime->ports)
		return data->last_error ?: -EBUSY;
	ret = slim_stream_free(data->sruntime);
	if (ret)
		return ret;
	data->sruntime = NULL;
	put_device(&data->stream_dev->dev);
	data->stream_dev = NULL;
	/* A later open must recheck the real revision after an idle interval.
	 * Other DAIs keep their independently owned, initialized streams.
	 */
	for (id = 0; id < BTFM_SLIM_NUM_CODEC_DAIS; id++)
		if (btfmslim->dais[id].sruntime)
			return 0;
	btfmslim->enabled = false;
	return 0;
}

int btfm_slim_hw_init_locked(struct btfmslim *btfmslim)
{
	struct slim_device *pgd, *ifd;
	struct slim_eaddr ea;
	unsigned int generation, i;
	int version, ret;

	lockdep_assert_held(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing))
		return -ENODEV;
	if (btfmslim->transport_error)
		return btfmslim->transport_error;
	if (btfm_slim_hw_ready(btfmslim))
		return 0;
	if (btfm_slim_has_ports(btfmslim))
		return -EBUSY;
	if (!btfmslim->rx_chs || !btfmslim->tx_chs ||
	    btfmslim->num_rx_port != BTFM_SLIM_RX_PORTS ||
	    btfmslim->num_tx_port != BTFM_SLIM_TX_PORTS)
		return -EINVAL;
	btfmslim->enabled = false;
	version = btpower_get_chipset_version();
	if (version <= 0)
		return -EAGAIN;
	generation = atomic_read(&btfmslim->generation);
	ea = btfmslim->endpoint->e_addr;
	ea.prod_code = btfm_slim_product_code(version, ea.prod_code);
	pgd = slim_get_device(btfmslim->endpoint->ctrl, &ea);
	if (IS_ERR_OR_NULL(pgd))
		return pgd ? PTR_ERR(pgd) : -ENODEV;
	ea.dev_index = 0;
	ifd = slim_get_device(btfmslim->endpoint->ctrl, &ea);
	if (IS_ERR_OR_NULL(ifd)) {
		put_device(&pgd->dev);
		return ifd ? PTR_ERR(ifd) : -ENODEV;
	}
	btfm_slim_put_addresses(btfmslim);
	btfmslim->slim_pgd = pgd;
	btfmslim->slim_ifd = ifd;
	ret = slim_get_logical_addr(pgd);
	if (ret)
		return ret;
	ret = slim_get_logical_addr(ifd);
	if (ret)
		return ret;

	/* Reset only physical ports, preserving the machine's channel assignments. */
	for (i = 0; i < btfmslim->num_tx_port; i++) {
		unsigned int port = btfm_wcn3990_txport[i].port;

		if (version >= QCA_CHEROKEE_SOC_ID_0310 &&
		    version <= QCA_CHEROKEE_SOC_ID_0320_UMC) {
			if (port == SLAVE_SB_PGD_PORT_TX1_FM)
				port = CHRKVER3_SB_PGD_PORT_TX1_FM;
			else if (port == SLAVE_SB_PGD_PORT_TX2_FM)
				port = CHRKVER3_SB_PGD_PORT_TX2_FM;
		}
		btfmslim->tx_chs[i].port = port;
	}
	if (!btfmslim->vendor_init || !btfmslim->vendor_port_en)
		return -EOPNOTSUPP;
	ret = btfmslim->vendor_init(btfmslim);
	if (ret)
		return ret < 0 ? ret : -EIO;
	if (generation != atomic_read(&btfmslim->generation) ||
	    !btfm_slim_addresses_valid(btfmslim))
		return -ENETRESET;
	btfmslim->enabled_generation = generation;
	btfmslim->enabled = true;
	return 0;
}

int btfm_slim_hw_init(struct btfmslim *btfmslim)
{
	int ret;

	if (!btfmslim)
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	ret = btfm_slim_hw_init_locked(btfmslim);
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

int btfm_slim_hw_deinit(struct btfmslim *btfmslim)
{
	int ret;

	if (!btfmslim)
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	ret = btfm_slim_has_ports(btfmslim) ? -EBUSY : 0;
	if (!ret)
		btfmslim->enabled = false;
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_slim_prate(unsigned int rate)
{
	unsigned int multiplier, family, exponent = 0, code;

	if (!rate)
		return -EINVAL;
	family = rate == 44100 || rate == 88200 ? 2 : 1;
	multiplier = rate / (family == 2 ? 11025 : 4000);
	if (!multiplier)
		return -EINVAL;
	while (multiplier > 3 || !(multiplier & 1)) {
		if (!(multiplier & 1)) {
			multiplier >>= 1;
			exponent++;
		} else {
			multiplier++;
		}
	}
	if (family == 1) {
		code = multiplier == 1 ? 0x10 : 0;
		if (multiplier != 1)
			exponent++;
	} else {
		code = 8;
		exponent++;
	}
	return exponent <= 7 ? code | exponent | 0x80 : -EINVAL;
}

static int btfm_slim_port_xfer(struct btfmslim *btfmslim,
	struct slim_port *port, bool connect)
{
	u8 bytes[2] = { port->id, port->ch.id };
	struct slim_val_inf msg = { .num_bytes = connect ? 2 : 1, .wbuf = bytes };
	u8 mc = connect ? (port->direction == SLIM_PORT_SINK ?
		SLIM_MSG_MC_CONNECT_SINK : SLIM_MSG_MC_CONNECT_SOURCE) :
		SLIM_MSG_MC_DISCONNECT_PORT;
	DEFINE_SLIM_LDEST_TXN(txn, mc, connect ? 6 : 5,
		btfmslim->slim_pgd->laddr, &msg);

	if (!btfm_slim_addresses_valid(btfmslim) ||
	    btfmslim->enabled_generation != atomic_read(&btfmslim->generation))
		return -ENETRESET;
	return slim_do_transfer(btfmslim->slim_pgd->ctrl, &txn);
}

static int btfm_slim_disconnect_ports(struct btfmslim *btfmslim,
	struct btfm_slim_codec_dai_data *data)
{
	unsigned int i;
	int ret = 0, err;

	for (i = 0; i < data->sconfig.ch_count; i++) {
		unsigned long bit = BIT(data->ports[i]);

		if (!(data->connected_ports & bit))
			continue;
		err = btfm_slim_port_xfer(btfmslim, &data->sruntime->ports[i], false);
		if (!err)
			data->connected_ports &= ~bit;
		else if (!ret)
			ret = err;
	}
	return ret;
}

static int btfm_slim_release_ports(struct btfmslim *btfmslim,
	unsigned int id, bool bus_lost)
{
	struct btfm_slim_codec_dai_data *data = &btfmslim->dais[id];
	struct slim_stream_runtime *rt = data->sruntime;
	struct slim_controller *ctrl;
	bool rxport = id == BTFM_BT_SCO_A2DP_SLIM_RX ||
		      id == BTFM_BT_SPLIT_A2DP_SLIM_RX;
	bool disconnect_first;
	unsigned int i;
	int ret = 0, err;

	lockdep_assert_held(&btfmslim->io_lock);
	if (!rt || !rt->ports)
		return 0;
	data->active = false;
	if (!bus_lost && data->cleanup_attempted)
		return data->last_error;
	if (!bus_lost) {
		data->cleanup_attempted = true;
		if (!btfm_slim_addresses_valid(btfmslim)) {
			ret = -ENODEV;
			goto failed;
		}
		ctrl = btfmslim->slim_pgd->ctrl;
		/* Keep the vendor's 44.1/88.2 kHz sink disconnect-before-remove
		 * ordering, using this stream's rate rather than another DAI's state.
		 */
		disconnect_first = rxport &&
			(data->sconfig.rate == 44100 || data->sconfig.rate == 88200);
		if (disconnect_first)
			ret = btfm_slim_disconnect_ports(btfmslim, data);
		if (data->enable_attempted) {
			/* Avoid the core helper's additional unchecked broadcast cleanup. */
			mutex_lock(&ctrl->stream_lock);
			err = ctrl->disable_stream(rt);
			mutex_unlock(&ctrl->stream_lock);
			if (err && !ret)
				ret = err;
			if (!err)
				data->enable_attempted = false;
		}
		if (!disconnect_first) {
			err = btfm_slim_disconnect_ports(btfmslim, data);
			if (err && !ret)
				ret = err;
		}
		btfmslim->sample_rate = data->sconfig.rate;
		for (i = 0; i < data->sconfig.ch_count; i++) {
			unsigned long bit = BIT(data->ports[i]);

			if (data->vendor_ports & bit) {
				err = btfmslim->vendor_port_en(btfmslim,
					data->ports[i], rxport, 0);
				if (!err)
					data->vendor_ports &= ~bit;
				else if (!ret)
					ret = err;
			}
		}
		if (ret)
			goto failed;
	}
	/* DOWN is a hardware invalidation witness, not a successful stop command. */
	err = slim_stream_unprepare_disconnect_port(rt, false, true);
	if (err) {
		ret = err;
		goto failed;
	}
	data->connected_ports = 0;
	data->vendor_ports = 0;
	data->enable_attempted = false;
	data->cleanup_attempted = false;
	data->sconfig.port_mask = 0;
	data->last_error = 0;
	btfm_slim_unpin_if_idle(btfmslim);
	return 0;

failed:
	data->last_error = ret < 0 ? ret : -EIO;
	btfmslim->transport_error = data->last_error;
	return data->last_error;
}

int btfm_slim_prepare_ch(struct btfmslim *btfmslim, unsigned int id)
{
	struct btfm_slim_codec_dai_data *data;
	struct slim_stream_runtime *rt;
	struct slim_controller *ctrl;
	struct btfmslim_ch *channels;
	unsigned int count, i, other;
	unsigned long mask = 0;
	bool rxport;
	int prate, ret;

	lockdep_assert_held(&btfmslim->io_lock);
	if (id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	data = &btfmslim->dais[id];
	rt = data->sruntime;
	if (!data->owner || !rt || !data->params_set)
		return -EINVAL;
	if (data->lost || data->generation != atomic_read(&btfmslim->generation))
		return -EPIPE;
	if (!btfm_slim_hw_ready(btfmslim))
		return btfmslim->transport_error ?: -ENODEV;
	if (rt->ports)
		return data->last_error ?: (data->cleanup_attempted ? -EBUSY : 0);
	channels = btfm_slim_find_channel(btfmslim, id, &count, &rxport);
	if (!channels || !data->sconfig.ch_count || data->sconfig.ch_count > count ||
	    data->sconfig.ch_count > ARRAY_SIZE(data->channels))
		return -EINVAL;
	ctrl = btfmslim->slim_pgd->ctrl;
	if (!ctrl->a_framer || !ctrl->a_framer->superfreq ||
	    !ctrl->enable_stream || !ctrl->disable_stream)
		return -EOPNOTSUPP;
	if (data->stream_dev != btfmslim->slim_pgd)
		return -EPIPE;
	prate = btfm_slim_prate(data->sconfig.rate);
	if (prate < 0)
		return prate;
	for (i = 0; i < data->sconfig.ch_count; i++) {
		if (!channels[i].map_set || channels[i].port >= SLIM_DEVICE_MAX_PORTS ||
		    mask & BIT(channels[i].port))
			return -EINVAL;
		data->channels[i] = channels[i].ch;
		data->ports[i] = channels[i].port;
		mask |= BIT(channels[i].port);
	}
	for (other = 0; other < BTFM_SLIM_NUM_CODEC_DAIS; other++) {
		struct btfm_slim_codec_dai_data *peer = &btfmslim->dais[other];
		unsigned int j;

		if (other == id || !peer->sruntime || !peer->sruntime->ports)
			continue;
		if (peer->sconfig.port_mask & mask)
			return -EBUSY;
		for (i = 0; i < data->sconfig.ch_count; i++)
			for (j = 0; j < peer->sconfig.ch_count; j++)
				if (data->channels[i] == peer->channels[j])
					return -EBUSY;
	}
	rt->ports = kcalloc(data->sconfig.ch_count, sizeof(*rt->ports), GFP_KERNEL);
	if (!rt->ports)
		return -ENOMEM;
	if (!btfmslim->owner_pinned) {
		if (!try_module_get(THIS_MODULE)) {
			kfree(rt->ports);
			rt->ports = NULL;
			return -ENODEV;
		}
		btfmslim->owner_pinned = true;
	}
	rt->num_ports = data->sconfig.ch_count;
	rt->rate = data->sconfig.rate;
	rt->bps = data->sconfig.bps;
	rt->direction = data->sconfig.direction;
	rt->prot = rt->rate % ctrl->a_framer->superfreq ?
		(rxport ? SLIM_PROTO_PUSH : SLIM_PROTO_PULL) : SLIM_PROTO_ISO;
	rt->ratem = rt->rate / ctrl->a_framer->superfreq;
	data->sconfig.port_mask = mask;
	data->sconfig.chs = data->channels;
	btfmslim->sample_rate = rt->rate;

	/* The core prepare helper ignores CONNECT errors; check every one here. */
	for (i = 0; i < data->sconfig.ch_count; i++) {
		struct slim_port *port = &rt->ports[i];
		unsigned long bit = BIT(data->ports[i]);

		port->id = data->ports[i];
		port->direction = rxport ? SLIM_PORT_SINK : SLIM_PORT_SOURCE;
		port->state = SLIM_PORT_DISCONNECTED;
		port->ch.id = data->channels[i];
		port->ch.prrate = prate;
		port->ch.data_fmt = SLIM_CH_DATA_FMT_NOT_DEFINED;
		port->ch.aux_fmt = SLIM_CH_AUX_FMT_NOT_APPLICABLE;
		port->ch.state = SLIM_CH_STATE_ALLOCATED;
		if (!btfm_slim_hw_ready(btfmslim)) {
			ret = -ENETRESET;
			goto failed;
		}
		/* Enable vendor port BEFORE SLIMbus CONNECT_SINK/SRC (matches QCOM flow). */
		data->vendor_ports |= bit;
		ret = btfmslim->vendor_port_en(btfmslim, port->id, rxport, 1);
		if (ret)
			goto failed;
		data->connected_ports |= bit;
		ret = btfm_slim_port_xfer(btfmslim, port, true);
		if (ret)
			goto failed;
		port->ch.state = SLIM_CH_STATE_ASSOCIATED;
		if (data->generation != atomic_read(&btfmslim->generation) ||
		    !btfm_slim_addresses_valid(btfmslim)) {
			ret = -ENETRESET;
			goto failed;
		}
	}
	return 0;

failed:
	btfm_slim_release_ports(btfmslim, id,
		data->generation != atomic_read(&btfmslim->generation));
	return ret < 0 ? ret : -EIO;
}

static bool btfm_slim_open_delay_needed(int version)
{
	return version == QCA_APACHE_SOC_ID_0100 ||
	       version == QCA_APACHE_SOC_ID_0110 ||
	       version == QCA_APACHE_SOC_ID_0120 ||
	       version == QCA_APACHE_SOC_ID_0121;
}

int btfm_slim_enable_ch(struct btfmslim *btfmslim, unsigned int id)
{
	struct btfm_slim_codec_dai_data *data;
	bool rxport;
	int ret;

	lockdep_assert_held(&btfmslim->io_lock);
	if (id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	data = &btfmslim->dais[id];
	if (data->lost || data->generation != atomic_read(&btfmslim->generation))
		return -EPIPE;
	if (!btfm_slim_hw_ready(btfmslim))
		return btfmslim->transport_error ?: -ENODEV;
	if (data->active)
		return 0;
	if (!data->sruntime || !data->sruntime->ports || data->cleanup_attempted)
		return data->last_error ?: -EINVAL;
	rxport = data->sconfig.direction == SNDRV_PCM_STREAM_PLAYBACK;
	if (!btfmslim->port_opening_delayed &&
	    ((data->sconfig.rate == 8000 && btfmslim->feedback_ch_setting && !rxport) ||
	     (rxport && (data->sconfig.rate == 44100 || data->sconfig.rate == 88200))) &&
	    btfm_slim_open_delay_needed(btpower_get_chipset_version())) {
		btfmslim->port_opening_delayed = true;
		msleep(DELAY_FOR_PORT_OPEN_MS);
	}
	data->enable_attempted = true;
	ret = slim_stream_enable(data->sruntime);
	if (!ret && (data->generation != atomic_read(&btfmslim->generation) ||
		     !btfm_slim_addresses_valid(btfmslim)))
		ret = -ENETRESET;
	if (ret) {
		btfm_slim_release_ports(btfmslim, id,
			data->generation != atomic_read(&btfmslim->generation));
		return ret < 0 ? ret : -EIO;
	}
	data->active = true;
	btfmslim->feedback_ch_setting = 0;
	dev_info(btfmslim->dev,
		"s173 enable_ch: id=%u rx=%d port=%u ch=%u rate=%u bps=%u prot=%u prrate=0x%x pgd_la=0x%x ifd_la=0x%x ver=0x%x regs=[rev=%02x:%02x txcfg=%02x rxcfg=%02x prx0=%02x ptx0=%02x rxst0=%02x txst0=%02x]\n",
		id, rxport, data->ports[0], data->channels[0],
		data->sconfig.rate, data->sconfig.bps, data->sruntime->prot,
		data->sruntime->ports[0].ch.prrate,
		btfmslim->slim_pgd->laddr, btfmslim->slim_ifd->laddr,
		btpower_get_chipset_version(),
		btfm_slim_read(btfmslim, 0x01, IFD),
		btfm_slim_read(btfmslim, 0x02, IFD),
		btfm_slim_read(btfmslim, 0x20, IFD),
		btfm_slim_read(btfmslim, 0x21, IFD),
		btfm_slim_read(btfmslim, 0x40, IFD),
		btfm_slim_read(btfmslim, 0x50, IFD),
		btfm_slim_read(btfmslim, 0x80, IFD),
		btfm_slim_read(btfmslim, 0x90, IFD));
	return 0;
}

static bool btfm_slim_close_delay_needed(int version)
{
	return version == QCA_HSP_SOC_ID_0200 ||
	       version == QCA_HSP_SOC_ID_0210 ||
	       version == QCA_HSP_SOC_ID_1201 ||
	       version == QCA_HSP_SOC_ID_1211 ||
	       version == QCA_HAMILTON_SOC_ID_0100 ||
	       version == QCA_HAMILTON_SOC_ID_0101 ||
	       version == QCA_HAMILTON_SOC_ID_0200;
}

int btfm_slim_disable_ch(struct btfmslim *btfmslim, unsigned int id)
{
	struct btfm_slim_codec_dai_data *data;
	bool bus_lost, had_ports;
	int ret;

	lockdep_assert_held(&btfmslim->io_lock);
	if (id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	data = &btfmslim->dais[id];
	had_ports = data->sruntime && data->sruntime->ports;
	bus_lost = data->generation != atomic_read(&btfmslim->generation);
	ret = btfm_slim_release_ports(btfmslim, id, bus_lost);
	if (!ret)
		btfmslim->port_opening_delayed = false;
	if (!ret && had_ports && !bus_lost && !btfm_slim_has_ports(btfmslim) &&
	    btfm_slim_close_delay_needed(btpower_get_chipset_version()))
		msleep(DELAY_FOR_PORT_OPEN_MS);
	return ret;
}

int btfm_slim_drain(struct btfmslim *btfmslim, bool bus_lost)
{
	unsigned int id, generation = atomic_read(&btfmslim->generation);
	int ret = 0, err;

	lockdep_assert_held(&btfmslim->io_lock);
	for (id = 0; id < BTFM_SLIM_NUM_CODEC_DAIS; id++) {
		struct btfm_slim_codec_dai_data *data = &btfmslim->dais[id];

		if (bus_lost && data->generation == generation)
			continue;
		err = btfm_slim_release_ports(btfmslim, id,
			bus_lost || data->generation != generation);
		if (err && !ret)
			ret = err;
		if (bus_lost)
			data->lost = true;
		if (!err && (!bus_lost || !data->owner) && data->sruntime) {
			err = btfm_slim_free_stream(btfmslim, id);
			if (err && !ret)
				ret = err;
		}
		if (!bus_lost) {
			data->owner = NULL;
			data->params_set = false;
		}
	}
	if (!bus_lost || btfmslim->enabled_generation != generation)
		btfmslim->enabled = false;
	if (!btfm_slim_has_ports(btfmslim))
		btfmslim->transport_error = 0;
	btfm_slim_unpin_if_idle(btfmslim);
	return ret;
}

static void btfm_slim_down_work(struct work_struct *work)
{
	struct btfmslim *btfmslim = container_of(work, struct btfmslim, down_work);

	mutex_lock(&btfmslim->io_lock);
	btfm_slim_drain(btfmslim, true);
	mutex_unlock(&btfmslim->io_lock);
}

static int btfm_slim_status(struct slim_device *sdev, enum slim_device_status status)
{
	struct btfmslim *btfmslim;
	unsigned long flags;

	/* A logical-address query can call us with io_lock held: do not take it. */
	spin_lock_irqsave(&btfm_slim_device_lock, flags);
	btfmslim = btfm_slim_owner;
	if (btfmslim && btfmslim->endpoint == sdev && !btfmslim->removing &&
	    status == SLIM_DEVICE_STATUS_DOWN) {
		atomic_inc(&btfmslim->generation);
		schedule_work(&btfmslim->down_work);
	}
	spin_unlock_irqrestore(&btfm_slim_device_lock, flags);
	return 0; /* UP reports presence only; it does not register or enable a codec. */
}

static void btfm_slim_release(struct kref *ref)
{
	struct btfmslim *btfmslim = container_of(ref, struct btfmslim, ref);

	btfm_slim_put_addresses(btfmslim);
	put_device(btfmslim->dev);
	mutex_destroy(&btfmslim->io_lock);
	mutex_destroy(&btfmslim->xfer_lock);
	kfree(btfmslim->rx_chs);
	kfree(btfmslim->tx_chs);
	kfree(btfmslim);
}

static int btfm_slim_open(struct inode *inode, struct file *file)
{
	struct miscdevice *misc = file->private_data;
	struct btfmslim *btfmslim = container_of(misc, struct btfmslim, miscdev);
	int ret = 0;

	/* misc_deregister serializes this open callback before dropping the owner. */
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing))
		ret = -ENODEV;
	else {
		kref_get(&btfmslim->ref);
		file->private_data = btfmslim;
	}
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_slim_close(struct inode *inode, struct file *file)
{
	struct btfmslim *btfmslim = file->private_data;

	file->private_data = NULL;
	kref_put(&btfmslim->ref, btfm_slim_release);
	return 0;
}

static long btfm_slim_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct btfmslim *btfmslim = file->private_data;

	if (cmd != BT_CMD_SLIM_TEST)
		return -ENOTTY;
	if (arg)
		return -EINVAL;
	return btfm_slim_hw_init(btfmslim);
}

static const struct file_operations bt_dev_fops = {
	.owner = THIS_MODULE,
	.open = btfm_slim_open,
	.release = btfm_slim_close,
	.unlocked_ioctl = btfm_slim_ioctl,
	.compat_ioctl = btfm_slim_ioctl,
	.llseek = no_llseek,
};

static void btfm_slim_cleanup(void *arg)
{
	struct btfmslim *btfmslim = arg;
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&btfm_slim_device_lock, flags);
	WRITE_ONCE(btfmslim->removing, true);
	spin_unlock_irqrestore(&btfm_slim_device_lock, flags);
	/* btpower owns a device reference, not this context. Its legacy test
	 * ioctl is unwired; no platform_data alias or BTFM callback is exposed.
	 * Never take bt_power_lock while io_lock is held.
	 */
	if (btfmslim->power_registered) {
		ret = btpower_unregister_slimdev(btfmslim->dev);
		if (ret)
			dev_err(btfmslim->dev, "BTFM power registration cleanup failed: %d\n", ret);
		btfmslim->power_registered = false;
	}
	if (btfmslim->misc_registered) {
		misc_deregister(&btfmslim->miscdev);
		btfmslim->misc_registered = false;
	}
	cancel_work_sync(&btfmslim->down_work);
	if (btfmslim->codec_registered)
		btfm_slim_unregister_codec(btfmslim->dev);
	mutex_lock(&btfmslim->io_lock);
	ret = btfm_slim_drain(btfmslim, false);
	WRITE_ONCE(btfmslim->detached, true);
	mutex_unlock(&btfmslim->io_lock);
	dev_set_drvdata(btfmslim->dev, NULL);
	if (ret) {
		/* Never free a stream still possibly scheduled remotely or retry an
		 * ambiguous STOP after parent teardown. Keep its explicit module and
		 * device ownership until reboot; all entry points are now closed.
		 */
		dev_err(btfmslim->dev, "SLIMbus cleanup failed %d; detached state retained\n", ret);
		return;
	}
	spin_lock_irqsave(&btfm_slim_device_lock, flags);
	if (btfm_slim_owner == btfmslim)
		btfm_slim_owner = NULL;
	spin_unlock_irqrestore(&btfm_slim_device_lock, flags);
	kref_put(&btfmslim->ref, btfm_slim_release);
}

static int btfm_slim_probe(struct slim_device *slim)
{
	struct btfmslim *btfmslim;
	unsigned long flags;
	int ret;

	/* Only the DT-nominated endpoint owns the named codec. Query devices
	 * created by slim_get_device() for other real EAs must not bind it again.
	 */
	if (!slim->dev.of_node || !of_device_is_available(slim->dev.of_node))
		return -ENODEV;
	if (!slim->ctrl)
		return -EPROBE_DEFER;
	ret = devm_slim_set_address_on_demand(slim);
	if (ret)
		return ret;
	btfmslim = kzalloc(sizeof(*btfmslim), GFP_KERNEL);
	if (!btfmslim)
		return -ENOMEM;
	kref_init(&btfmslim->ref);
	mutex_init(&btfmslim->io_lock);
	mutex_init(&btfmslim->xfer_lock);
	INIT_WORK(&btfmslim->down_work, btfm_slim_down_work);
	atomic_set(&btfmslim->generation, 1);
	btfmslim->dev = get_device(&slim->dev);
	btfmslim->endpoint = slim;
	btfmslim->port_opening_delayed = true;
	btfmslim->rx_chs = kmemdup(btfm_wcn3990_rxport,
		sizeof(btfm_wcn3990_rxport), GFP_KERNEL);
	btfmslim->tx_chs = kmemdup(btfm_wcn3990_txport,
		sizeof(btfm_wcn3990_txport), GFP_KERNEL);
	if (!btfmslim->rx_chs || !btfmslim->tx_chs) {
		ret = -ENOMEM;
		goto put;
	}
	btfmslim->num_rx_port = ARRAY_SIZE(btfm_wcn3990_rxport);
	btfmslim->num_tx_port = ARRAY_SIZE(btfm_wcn3990_txport);
	btfmslim->vendor_init = btfm_slim_wcn3990_hw_init;
	btfmslim->vendor_port_en = btfm_slim_wcn3990_enable_port;
	spin_lock_irqsave(&btfm_slim_device_lock, flags);
	if (btfm_slim_owner) {
		spin_unlock_irqrestore(&btfm_slim_device_lock, flags);
		ret = -EBUSY;
		goto put;
	}
	btfm_slim_owner = btfmslim;
	spin_unlock_irqrestore(&btfm_slim_device_lock, flags);
	dev_set_drvdata(&slim->dev, btfmslim);
	/* Covers errors *after* our successful probe, including core address defer. */
	ret = devm_add_action_or_reset(&slim->dev, btfm_slim_cleanup, btfmslim);
	if (ret)
		return ret;
	ret = dev_set_name(&slim->dev, "%s", SLIM_SLAVE_COMPATIBLE_STR);
	if (ret)
		goto release;
	ret = btpower_register_slimdev(&slim->dev);
	if (ret)
		goto release;
	btfmslim->power_registered = true;
	ret = btfm_slim_register_codec(btfmslim);
	if (ret)
		goto release;
	/* snd_soc_register_component allocates its component and DAIs with
	 * devm. On a later bus-probe defer they must still exist when we
	 * unregister. Move our guard after those allocations, without running it.
	 */
	devm_remove_action(&slim->dev, btfm_slim_cleanup, btfmslim);
	ret = devm_add_action_or_reset(&slim->dev, btfm_slim_cleanup, btfmslim);
	if (ret)
		return ret;
	btfmslim->miscdev.minor = MISC_DYNAMIC_MINOR;
	btfmslim->miscdev.name = "btfmslim";
	btfmslim->miscdev.fops = &bt_dev_fops;
	btfmslim->miscdev.parent = &slim->dev;
	btfmslim->miscdev.mode = 0600;
	ret = misc_register(&btfmslim->miscdev);
	if (ret)
		goto release;
	btfmslim->misc_registered = true;
	/* The bus honors the managed on-demand policy without inventing an
	 * address. No power, revision, HCI or firmware operation occurs at probe.
	 */
	return 0;

release:
	devm_release_action(&slim->dev, btfm_slim_cleanup, btfmslim);
	return ret;
put:
	kref_put(&btfmslim->ref, btfm_slim_release);
	return ret;
}

static void btfm_slim_remove(struct slim_device *slim)
{
	struct btfmslim *btfmslim = dev_get_drvdata(&slim->dev);

	if (btfmslim)
		devm_release_action(&slim->dev, btfm_slim_cleanup, btfmslim);
}

static const struct slim_device_id btfm_slim_id[] = {
	{ .manf_id = SLIM_MANF_ID_QCOM, .prod_code = SLIM_PROD_CODE,
	  .dev_index = 1, .instance = 0 },
	{ .manf_id = SLIM_MANF_ID_QCOM, .prod_code = 0x220,
	  .dev_index = 1, .instance = 0 },
	{ },
};
MODULE_DEVICE_TABLE(slim, btfm_slim_id);

static struct slim_driver btfm_slim_driver = {
	.driver = {
		.name = "btfmslim-driver",
		.owner = THIS_MODULE,
	},
	.probe = btfm_slim_probe,
	.device_status = btfm_slim_status,
	.remove = btfm_slim_remove,
	.shutdown = btfm_slim_remove,
	.id_table = btfm_slim_id,
};
module_slim_driver(btfm_slim_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("BTFM Slimbus Slave driver");
