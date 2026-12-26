/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* The power limits that MT6768's Wi-Fi firmware wants per centre channel. */

#ifndef __MT6768_POWER_H
#define __MT6768_POWER_H

#include <net/cfg80211.h>

#define MT6768_POWER_MAX	63	/* half dB */

/* How far the 20 MHz channels of a 5 GHz channel lie from its centre */
static inline int mt6768_center_span(int center)
{
	switch (center) {
	case 50:
	case 114:
	case 163: /* 160 MHz */
		return 14;
	case 42:
	case 58:
	case 106:
	case 122:
	case 138:
	case 155:
	case 171: /* 80 MHz */
		return 6;
	default: /* 40 MHz */
		return 2;
	}
}

/*
 * The limit in half dB for all transmissions centred on a channel: the lowest
 * of the 20 MHz channels they cover, or 0 (1 mW) where one is not allowed. At
 * 2.4 GHz, a number stands for a 20 MHz channel and a 40 MHz one.
 */
static inline int
mt6768_center_limit(const struct ieee80211_supported_band *sband, int center)
{
	int i, span, need, found = 0, limit = MT6768_POWER_MAX;
	bool own = false;

	for (i = 0; i < sband->n_channels; i++)
		if (sband->channels[i].hw_value == center)
			own = true;

	if (own) {
		span = sband->band == NL80211_BAND_2GHZ ? 2 : 0;
		need = 1;
	} else {
		if (sband->band == NL80211_BAND_2GHZ)
			return 0;
		span = mt6768_center_span(center);
		need = (span + 2) / 2;
	}

	for (i = 0; i < sband->n_channels; i++) {
		const struct ieee80211_channel *chan = &sband->channels[i];

		if (abs(chan->hw_value - center) > span)
			continue;

		if (chan->flags & IEEE80211_CHAN_DISABLED) {
			if (chan->hw_value == center)
				return 0;
			continue;
		}

		found++;
		limit = min(limit, 2 * chan->max_reg_power);
	}

	return found >= need ? max(limit, 0) : 0;
}

#endif
