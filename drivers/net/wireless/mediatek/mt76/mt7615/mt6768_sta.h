/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * What MT6768's Wi-Fi firmware wants to know about a peer. It fills the
 * station table (WTBL) from this; it does not know the table commands of its
 * relatives.
 */

#ifndef __MT6768_STA_H
#define __MT6768_STA_H

#include <net/mac80211.h>

#define MT6768_STA_TYPE_AP	(BIT(0) | BIT(6))
#define MT6768_STA_ASSOCIATED	2
#define MT6768_STA_NO_BMC	0xff
#define MT6768_STA_RTS_LEGACY	3

#define MT6768_PHY_CCK		BIT(0)
#define MT6768_PHY_ERP		BIT(1)
#define MT6768_PHY_OFDM		BIT(3)
#define MT6768_PHY_HT		BIT(4)
#define MT6768_PHY_VHT		BIT(5)

struct mt6768_sta_req {
	u8 idx;
	u8 type;
	u8 addr[ETH_ALEN];
	__le16 aid;
	__le16 listen_interval;
	u8 bss_idx;
	u8 phy_types;
	__le16 rates;
	__le16 basic_rates;
	u8 qos;
	u8 uapsd;
	u8 state;
	u8 ht_mcs;
	u8 ht_mcs32;
	u8 ver;
	u8 ht_rx_mask[10];
	__le16 ht_rx_highest;
	__le32 ht_tx_rates;
	__le16 ht_cap;
	__le16 ht_ext_cap;
	__le32 txbf_cap;
	u8 ampdu_param;
	u8 asel_cap;
	u8 rcpi;
	u8 need_resp;
	u8 uapsd_ac;
	u8 uapsd_sp;
	u8 wlan_idx;
	u8 bmc_wlan_idx;
	__le32 vht_cap;
	struct ieee80211_vht_mcs_info vht_mcs;
	u8 rts_policy;
	u8 vht_opmode;
	u8 traffic_type;
	u8 tx_gf;
	u8 tx_sgi;
	u8 tx_stbc;
	__le16 fixed_rate_code;
	u8 tx_ampdu;
	u8 rx_ampdu;
	u8 rsv1[2];
	__le32 fixed_rate;
	__le16 max_speed;
	__le16 min_speed;
	__le32 flags;
	u8 tx_ba_size;
	u8 rx_ba_size;
	u8 rsv2[34]; /* beamforming */
	u8 tx_amsdu;
	u8 rx_amsdu;
	u8 rsv3[2];
	__le32 amsdu_len;
	u8 rsv4[32];
} __packed;

struct mt6768_sta_remove_req {
	u8 action; /* 0: one station */
	u8 idx;
	u8 bss_idx;
	u8 rsv;
} __packed;

/* The rates and capabilities of a peer */
static inline void mt6768_sta_fill(struct mt6768_sta_req *req,
				   const struct ieee80211_link_sta *peer,
				   enum nl80211_band band)
{
	const struct ieee80211_sta_ht_cap *ht = &peer->ht_cap;
	const struct ieee80211_sta_vht_cap *vht = &peer->vht_cap;
	u32 rates = peer->supp_rates[band];

	/* 1, 2, 5.5 and 11, (22 and 33,) 6 to 54 Mbit/s */
	if (band == NL80211_BAND_2GHZ) {
		req->phy_types = MT6768_PHY_CCK;
		if (rates >> 4)
			req->phy_types |= MT6768_PHY_ERP;
		req->rates = cpu_to_le16((rates & GENMASK(3, 0)) |
					 (rates >> 4) << 6);
		req->basic_rates = cpu_to_le16(GENMASK(3, 0));
	} else {
		req->phy_types = MT6768_PHY_OFDM;
		req->rates = cpu_to_le16(rates << 6);
		/* 6, 12 and 24 Mbit/s */
		req->basic_rates = cpu_to_le16(BIT(6) | BIT(8) | BIT(10));
	}

	/*
	 * Peers do not acknowledge what this chip sends with LDPC, so the
	 * firmware must not learn that they could receive it.
	 */
	if (ht->ht_supported) {
		req->phy_types |= MT6768_PHY_HT;
		req->ht_mcs = ht->mcs.rx_mask[0];
		memcpy(req->ht_rx_mask, ht->mcs.rx_mask,
		       sizeof(req->ht_rx_mask));
		req->ht_rx_highest = ht->mcs.rx_highest;
		req->ht_cap = cpu_to_le16(ht->cap &
					  ~IEEE80211_HT_CAP_LDPC_CODING);
		req->ampdu_param = ht->ampdu_factor | ht->ampdu_density << 2;
	}

	if (vht->vht_supported) {
		req->phy_types |= MT6768_PHY_VHT;
		req->vht_cap = cpu_to_le32(vht->cap & ~IEEE80211_VHT_CAP_RXLDPC);
		req->vht_mcs = vht->vht_mcs;
	}
}

#endif
