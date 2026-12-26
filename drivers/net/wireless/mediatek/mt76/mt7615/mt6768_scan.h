/* SPDX-License-Identifier: BSD-3-Clause-Clear */

#ifndef __MT6768_SCAN_H
#define __MT6768_SCAN_H

#include <linux/slab.h>
#include <net/mac80211.h>

/*
 * The firmware sends probe requests on every channel of a scan that has a
 * network name in it, also where the phone may only listen. So a scan becomes
 * two: this returns the part for the channels where it may send, or the one
 * for all others. NULL: there are no such channels. The caller frees it.
 */
static inline struct ieee80211_scan_request *
mt6768_scan_part(const struct ieee80211_scan_request *req, bool listen)
{
	const u32 no_send = IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR;
	struct ieee80211_scan_request *part;
	int i, n = 0;

	part = kzalloc(struct_size(part, req.channels, req->req.n_channels),
		       GFP_KERNEL);
	if (!part)
		return ERR_PTR(-ENOMEM);

	*part = *req;
	if (listen)
		part->req.n_ssids = 0;

	for (i = 0; i < req->req.n_channels; i++) {
		struct ieee80211_channel *chan = req->req.channels[i];

		if (listen == (!req->req.n_ssids || chan->flags & no_send))
			part->req.channels[n++] = chan;
	}
	part->req.n_channels = n;

	if (!n) {
		kfree(part);
		return NULL;
	}

	return part;
}

#endif
