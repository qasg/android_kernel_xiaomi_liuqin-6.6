// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2020, The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/errno.h>
#include <linux/module.h>
#include <sound/control.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "../slimbus/slimbus.h"
#include "btfm_slim.h"

static int btfm_soc_status_get(struct snd_kcontrol *kcontrol,
					struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_soc_kcontrol_component(kcontrol);
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(component);
	unsigned int id;
	bool active = false;
	int ret = 0;

	if (!btfmslim)
		return -ENODEV;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing)) {
		ret = -ENODEV;
		goto unlock;
	}
	/* Advertised codec presence is not a running, checked hardware stream. */
	if (btfm_slim_hw_ready(btfmslim))
		for (id = 0; id < BTFM_SLIM_NUM_CODEC_DAIS; id++)
			if (btfmslim->dais[id].active && !btfmslim->dais[id].lost &&
			    btfmslim->dais[id].generation == atomic_read(&btfmslim->generation))
				active = true;
	ucontrol->value.integer.value[0] = active;
unlock:
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_get_feedback_ch_setting(struct snd_kcontrol *kcontrol,
					struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_soc_kcontrol_component(kcontrol);
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(component);
	int ret = 0;

	if (!btfmslim)
		return -ENODEV;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing))
		ret = -ENODEV;
	else
		ucontrol->value.integer.value[0] = btfmslim->feedback_ch_setting;
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_put_feedback_ch_setting(struct snd_kcontrol *kcontrol,
					struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_soc_kcontrol_component(kcontrol);
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(component);
	long value = ucontrol->value.integer.value[0];
	unsigned int id;
	int ret = 0;

	if (!btfmslim)
		return -ENODEV;
	if (value < 0 || value > 1)
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing)) {
		ret = -ENODEV;
		goto unlock;
	}
	if (btfmslim->feedback_ch_setting == value)
		goto unlock;
	for (id = 0; id < BTFM_SLIM_NUM_CODEC_DAIS; id++)
		if (btfmslim->dais[id].sruntime && btfmslim->dais[id].sruntime->ports) {
			ret = -EBUSY;
			goto unlock;
		}
	btfmslim->feedback_ch_setting = value;
	ret = 1; /* ALSA put: one means changed, zero means unchanged. */
unlock:
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static const struct snd_kcontrol_new status_controls[] = {
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "BT SOC status",
		.access = SNDRV_CTL_ELEM_ACCESS_READ | SNDRV_CTL_ELEM_ACCESS_VOLATILE,
		.info = snd_soc_info_bool_ext,
		.get = btfm_soc_status_get,
	},
	SOC_SINGLE_BOOL_EXT("BT set feedback channel", 0,
		btfm_get_feedback_ch_setting, btfm_put_feedback_ch_setting),
};


static int btfm_slim_codec_probe(struct snd_soc_component *codec)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(codec);
	struct snd_soc_pcm_runtime *rtd;
	struct snd_soc_dai *dai;
	unsigned int i;

	if (!btfmslim || !codec->card || READ_ONCE(btfmslim->removing))
		return -ENODEV;
	/* SLIMbus transactions sleep. Set only links using this real codec,
	 * before the core constructs their PCMs; never sleep in an atomic FE.
	 */
	for_each_card_rtds(codec->card, rtd)
		for_each_rtd_codec_dais(rtd, i, dai)
			if (dai->component == codec)
				rtd->dai_link->nonatomic = true;
	return snd_soc_add_component_controls(codec, status_controls,
					      ARRAY_SIZE(status_controls));
}

static void btfm_slim_codec_remove(struct snd_soc_component *codec)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(codec);
	int ret;

	if (!btfmslim)
		return;
	mutex_lock(&btfmslim->io_lock);
	ret = btfm_slim_drain(btfmslim, false);
	mutex_unlock(&btfmslim->io_lock);
	if (ret)
		dev_err(codec->dev, "BTFM card unbind cleanup failed: %d\n", ret);
}

static int btfm_slim_dai_startup(struct snd_pcm_substream *substream,
		struct snd_soc_dai *dai)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	struct btfm_slim_codec_dai_data *data;
	struct slim_stream_runtime *rt;
	bool rxport;
	unsigned int count;
	int ret = 0;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	if (!substream->pcm || !substream->pcm->nonatomic)
		return -EOPNOTSUPP;
	mutex_lock(&btfmslim->io_lock);
	data = &btfmslim->dais[dai->id];
	if (READ_ONCE(btfmslim->removing)) {
		ret = -ENODEV;
		goto unlock;
	}
	if (data->owner || data->sruntime) {
		ret = -EBUSY;
		goto unlock;
	}
	if (!btfm_slim_find_channel(btfmslim, dai->id, &count, &rxport) ||
	    substream->stream != (rxport ? SNDRV_PCM_STREAM_PLAYBACK : SNDRV_PCM_STREAM_CAPTURE)) {
		ret = -EINVAL;
		goto unlock;
	}
	ret = btfm_slim_hw_init_locked(btfmslim);
	if (ret)
		goto unlock;
	rt = slim_stream_allocate(btfmslim->slim_pgd, dai->name);
	if (IS_ERR_OR_NULL(rt)) {
		ret = rt ? PTR_ERR(rt) : -ENOMEM;
		goto unlock;
	}
	memset(data, 0, sizeof(*data));
	data->owner = substream;
	data->sruntime = rt;
	data->stream_dev = btfmslim->slim_pgd;
	get_device(&data->stream_dev->dev);
	data->generation = btfmslim->enabled_generation;
	if (!btfm_slim_hw_ready(btfmslim)) {
		btfm_slim_free_stream(btfmslim, dai->id);
		memset(data, 0, sizeof(*data));
		ret = -ENETRESET;
	}
unlock:
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static void btfm_slim_dai_shutdown(struct snd_pcm_substream *substream,
		struct snd_soc_dai *dai)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	struct btfm_slim_codec_dai_data *data;
	int ret = 0;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return;
	mutex_lock(&btfmslim->io_lock);
	data = &btfmslim->dais[dai->id];
	if (data->owner != substream)
		goto unlock;
	ret = btfm_slim_disable_ch(btfmslim, dai->id);
	if (!ret)
		ret = btfm_slim_free_stream(btfmslim, dai->id);
	data->owner = NULL;
	data->params_set = false;
	if (!ret)
		memset(data, 0, sizeof(*data));
unlock:
	mutex_unlock(&btfmslim->io_lock);
	if (ret)
		dev_err(dai->dev, "BTFM shutdown failed: %d\n", ret);
}

static bool btfm_slim_rate_valid(unsigned int id, unsigned int rate)
{
	if (id == BTFM_FM_SLIM_TX || id == BTFM_BT_SPLIT_A2DP_SLIM_RX)
		return rate == 48000;
	return rate == 8000 || rate == 16000 || rate == 44100 ||
	       rate == 48000 || rate == 88200 || rate == 96000 || rate == 192000;
}

static int btfm_slim_dai_hw_params(struct snd_pcm_substream *substream,
			    struct snd_pcm_hw_params *params,
			    struct snd_soc_dai *dai)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	struct btfm_slim_codec_dai_data *data;
	unsigned int rate = params_rate(params), channels = params_channels(params);
	int ret = 0;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS ||
	    params_format(params) != SNDRV_PCM_FORMAT_S16_LE || params_width(params) != 16 ||
	    !btfm_slim_rate_valid(dai->id, rate) || !channels ||
	    channels > (dai->id == BTFM_FM_SLIM_TX ? 2 : 1))
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	data = &btfmslim->dais[dai->id];
	if (READ_ONCE(btfmslim->removing))
		ret = -ENODEV;
	else if (data->owner != substream || !data->sruntime)
		ret = -EINVAL;
	else if (data->lost || data->generation != atomic_read(&btfmslim->generation))
		ret = -EPIPE;
	else if (data->sruntime->ports)
		ret = -EBUSY;
	else {
		data->sconfig.rate = rate;
		data->sconfig.bps = params_width(params);
		data->sconfig.ch_count = channels;
		data->sconfig.direction = substream->stream;
		data->params_set = true;
	}
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_slim_dai_prepare(struct snd_pcm_substream *substream,
	struct snd_soc_dai *dai)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	int ret;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing))
		ret = -ENODEV;
	else if (btfmslim->dais[dai->id].owner != substream)
		ret = -EINVAL;
	else {
		ret = btfm_slim_prepare_ch(btfmslim, dai->id);
		if (!ret)
			ret = btfm_slim_enable_ch(btfmslim, dai->id);
	}
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_slim_dai_trigger(struct snd_pcm_substream *substream,
	int cmd, struct snd_soc_dai *dai)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	int ret;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	if (!substream->pcm || !substream->pcm->nonatomic)
		return -EOPNOTSUPP;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing)) {
		ret = -ENODEV;
		goto unlock;
	}
	if (btfmslim->dais[dai->id].owner != substream) {
		ret = -EINVAL;
		goto unlock;
	}
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		ret = btfm_slim_prepare_ch(btfmslim, dai->id);
		if (!ret)
			ret = btfm_slim_enable_ch(btfmslim, dai->id);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		ret = btfm_slim_disable_ch(btfmslim, dai->id);
		break;
	default:
		ret = -EINVAL;
	}
unlock:
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_slim_dai_hw_free(struct snd_pcm_substream *substream,
	struct snd_soc_dai *dai)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	int ret;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS)
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	if (btfmslim->dais[dai->id].owner != substream)
		ret = -EINVAL;
	else {
		ret = btfm_slim_disable_ch(btfmslim, dai->id);
		if (!ret)
			btfmslim->dais[dai->id].params_set = false;
	}
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

/* This function will be called once during boot up */
static int btfm_slim_dai_set_channel_map(struct snd_soc_dai *dai,
				unsigned int tx_num, unsigned int *tx_slot,
				unsigned int rx_num, unsigned int *rx_slot)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	unsigned int tx[3], rx[2], id, i, j;
	bool tx_set[3], rx_set[2];
	int ret = 0;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS ||
	    tx_num > ARRAY_SIZE(tx) || rx_num > ARRAY_SIZE(rx) ||
	    (tx_num && !tx_slot) || (rx_num && !rx_slot))
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing)) {
		ret = -ENODEV;
		goto unlock;
	}
	if (!btfmslim->rx_chs || !btfmslim->tx_chs ||
	    btfmslim->num_rx_port != ARRAY_SIZE(rx) || btfmslim->num_tx_port != ARRAY_SIZE(tx)) {
		ret = -EINVAL;
		goto unlock;
	}
	for (id = 0; id < BTFM_SLIM_NUM_CODEC_DAIS; id++)
		if (btfmslim->dais[id].owner || btfmslim->dais[id].sruntime) {
			ret = -EBUSY;
			goto unlock;
		}
	for (i = 0; i < ARRAY_SIZE(tx); i++) {
		tx[i] = i < tx_num ? tx_slot[i] : btfmslim->tx_chs[i].ch;
		tx_set[i] = i < tx_num || btfmslim->tx_chs[i].map_set;
		if (tx_set[i] && tx[i] >= SLIM_DEVICE_MAX_CHANNELS) {
			ret = -EINVAL;
			goto unlock;
		}
		for (j = 0; j < i; j++)
			if (tx_set[i] && tx_set[j] && tx[i] == tx[j]) {
				ret = -EINVAL;
				goto unlock;
			}
	}
	for (i = 0; i < ARRAY_SIZE(rx); i++) {
		rx[i] = i < rx_num ? rx_slot[i] : btfmslim->rx_chs[i].ch;
		rx_set[i] = i < rx_num || btfmslim->rx_chs[i].map_set;
		if (rx_set[i] && rx[i] >= SLIM_DEVICE_MAX_CHANNELS) {
			ret = -EINVAL;
			goto unlock;
		}
		for (j = 0; j < ARRAY_SIZE(tx); j++)
			if (rx_set[i] && tx_set[j] && rx[i] == tx[j]) {
				ret = -EINVAL;
				goto unlock;
			}
		for (j = 0; j < i; j++)
			if (rx_set[i] && rx_set[j] && rx[i] == rx[j]) {
				ret = -EINVAL;
				goto unlock;
			}
	}
	for (i = 0; i < ARRAY_SIZE(tx); i++) {
		btfmslim->tx_chs[i].ch = tx[i];
		btfmslim->tx_chs[i].map_set = tx_set[i];
	}
	for (i = 0; i < ARRAY_SIZE(rx); i++) {
		btfmslim->rx_chs[i].ch = rx[i];
		btfmslim->rx_chs[i].map_set = rx_set[i];
	}
unlock:
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static int btfm_slim_dai_get_channel_map(struct snd_soc_dai *dai,
				 unsigned int *tx_num, unsigned int *tx_slot,
				 unsigned int *rx_num, unsigned int *rx_slot)
{
	struct btfmslim *btfmslim = snd_soc_component_get_drvdata(dai->component);
	struct btfmslim_ch *channels;
	unsigned int count, i;
	bool rxport;
	int ret = 0;

	if (!btfmslim || dai->id < 0 || dai->id >= BTFM_SLIM_NUM_CODEC_DAIS ||
	    !tx_num || !rx_num)
		return -EINVAL;
	mutex_lock(&btfmslim->io_lock);
	if (READ_ONCE(btfmslim->removing)) {
		ret = -ENODEV;
		goto unlock;
	}
	channels = btfm_slim_find_channel(btfmslim, dai->id, &count, &rxport);
	if (!channels || !count || count > 2 || (rxport ? !rx_slot : !tx_slot)) {
		ret = -EINVAL;
		goto unlock;
	}
	for (i = 0; i < count; i++)
		if (!channels[i].map_set) {
			ret = -ENODATA;
			goto unlock;
		}
	for (i = 0; i < count; i++)
		(rxport ? rx_slot : tx_slot)[i] = channels[i].ch;
	*rx_num = rxport ? count : 0;
	*tx_num = rxport ? 0 : count;
unlock:
	mutex_unlock(&btfmslim->io_lock);
	return ret;
}

static const struct snd_soc_dai_ops btfmslim_dai_ops = {
	.startup = btfm_slim_dai_startup,
	.shutdown = btfm_slim_dai_shutdown,
	.hw_params = btfm_slim_dai_hw_params,
	.hw_free = btfm_slim_dai_hw_free,
	.prepare = btfm_slim_dai_prepare,
	.trigger = btfm_slim_dai_trigger,
	.set_channel_map = btfm_slim_dai_set_channel_map,
	.get_channel_map = btfm_slim_dai_get_channel_map,
};

static struct snd_soc_dai_driver btfmslim_dai[] = {
	{	/* FM Audio data multiple channel  : FM -> qdsp */
		.name = "btfm_fm_slim_tx",
		.id = BTFM_FM_SLIM_TX,
		.capture = {
			.stream_name = "FM TX Capture",
			.rates = SNDRV_PCM_RATE_48000, /* 48 KHz */
			.formats = SNDRV_PCM_FMTBIT_S16_LE, /* 16 bits */
			.rate_max = 48000,
			.rate_min = 48000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &btfmslim_dai_ops,
	},
	{	/* Bluetooth SCO voice uplink: bt -> lpass */
		.name = "btfm_bt_sco_slim_tx",
		.id = BTFM_BT_SCO_SLIM_TX,
		.capture = {
			.stream_name = "SCO TX Capture",
			/* 8 KHz or 16 KHz */
			.rates = SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000
				| SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000
				| SNDRV_PCM_RATE_88200 | SNDRV_PCM_RATE_96000
				| SNDRV_PCM_RATE_192000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE, /* 16 bits */
			.rate_max = 192000,
			.rate_min = 8000,
			.channels_min = 1,
			.channels_max = 1,
		},
		.ops = &btfmslim_dai_ops,
	},
	{	/* Bluetooth SCO voice downlink: lpass -> bt or A2DP Playback */
		.name = "btfm_bt_sco_a2dp_slim_rx",
		.id = BTFM_BT_SCO_A2DP_SLIM_RX,
		.playback = {
			.stream_name = "SCO A2DP RX Playback",
			/* 8/16/44.1/48/88.2/96 Khz */
			.rates = SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000
				| SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000
				| SNDRV_PCM_RATE_88200 | SNDRV_PCM_RATE_96000
				| SNDRV_PCM_RATE_192000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE, /* 16 bits */
			.rate_max = 192000,
			.rate_min = 8000,
			.channels_min = 1,
			.channels_max = 1,
		},
		.ops = &btfmslim_dai_ops,
	},
	{	/* Bluetooth Split A2DP data: qdsp -> bt */
		.name = "btfm_bt_split_a2dp_slim_rx",
		.id = BTFM_BT_SPLIT_A2DP_SLIM_RX,
		.playback = {
			.stream_name = "SPLIT A2DP Playback",
			.rates = SNDRV_PCM_RATE_48000, /* 48 KHz */
			.formats = SNDRV_PCM_FMTBIT_S16_LE, /* 16 bits */
			.rate_max = 48000,
			.rate_min = 48000,
			.channels_min = 1,
			.channels_max = 1,
		},
		.ops = &btfmslim_dai_ops,
	},
};

static const struct snd_soc_component_driver btfmslim_codec = {
	.name = "btfmslim",
	.probe	= btfm_slim_codec_probe,
	.remove	= btfm_slim_codec_remove,
};

int btfm_slim_register_codec(struct btfmslim *btfm_slim)
{
	int ret;

	if (!btfm_slim || READ_ONCE(btfm_slim->removing))
		return -ENODEV;
	if (btfm_slim->codec_registered)
		return -EALREADY;
	/* ASoC may invoke codec/card callbacks synchronously: do not hold io_lock. */
	ret = snd_soc_register_component(btfm_slim->dev, &btfmslim_codec,
		btfmslim_dai, ARRAY_SIZE(btfmslim_dai));
	if (!ret)
		btfm_slim->codec_registered = true;
	return ret;
}

void btfm_slim_unregister_codec(struct device *dev)
{
	struct btfmslim *btfmslim = dev_get_drvdata(dev);

	if (!btfmslim || !btfmslim->codec_registered)
		return;
	snd_soc_unregister_component(dev);
	btfmslim->codec_registered = false;
}

MODULE_DESCRIPTION("BTFM Slimbus Codec driver");
MODULE_LICENSE("GPL");
