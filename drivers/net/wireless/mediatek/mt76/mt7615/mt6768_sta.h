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
#define MT6768_STA_TX_COUNT	30
#define MT6768_AUTH_WPA2_PSK	7
#define MT6768_CIPHER_CCMP	6
#define MT6768_STA_NONE		0xfe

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

/* Our side of a network: must come before the other two */
struct mt6768_dev_req {
	u8 bss_idx;
	u8 active;
	u8 type;		/* 0: station */
	u8 omac_idx;
	u8 addr[ETH_ALEN];
	u8 bmc_wlan_idx;
	u8 rsv;
} __packed;

/* What the firmware's rate control needs to know about the network */
struct mt6768_bss_req {
	u8 idx;
	u8 disconnected;
	u8 op_mode;		/* 0: station */
	u8 ssid_len;
	u8 ssid[32];
	u8 bssid[ETH_ALEN];
	u8 qos;
	u8 ver;
	__le16 rates;
	__le16 basic_rates;
	u8 sta_idx;
	u8 rsv1;
	__le16 fixed_rate_code;
	u8 non_ht_phy;
	u8 auth_mode;
	u8 cipher;
	u8 phy_types;
	u8 wapi;
	u8 ap_mode;
	u8 bmc_wlan_idx;
	u8 hidden_ssid;
	u8 rsv2[4];
	__le32 private;
	struct {
		u8 bss_idx;
		u8 band;
		u8 primary;
		u8 sco;
		u8 erp_protect;
		u8 ht_protect;
		u8 gf_mode;
		u8 rifs_mode;
		__le16 ht_op3;
		__le16 ht_op2;
		u8 ht_op1;
		u8 short_preamble;
		u8 short_slot;
		u8 vht_width;
		u8 vht_center1;
		u8 vht_center2;
		__le16 vht_basic_mcs;
		u8 tx_nss;
		u8 rx_nss;
	} __packed chan;
	u8 dbdc_band;
	u8 wmm_set;
	u8 dbdc_action;
	u8 nss;
	u8 rsv3[26];
} __packed;

static inline void mt6768_bss_fill(struct mt6768_bss_req *req,
				   const struct cfg80211_chan_def *chandef,
				   const struct mt6768_sta_req *sta, u8 nss)
{
	int freq40;

	req->qos = sta->qos;
	req->rates = sta->rates;
	req->basic_rates = sta->basic_rates;
	req->sta_idx = sta->idx;
	req->phy_types = sta->phy_types;
	req->nss = nss;

	if (sta->phy_types & MT6768_PHY_OFDM)
		req->non_ht_phy = ilog2(MT6768_PHY_OFDM);
	else if (sta->phy_types & MT6768_PHY_ERP)
		req->non_ht_phy = ilog2(MT6768_PHY_ERP);

	req->chan.band = chandef->chan->band == NL80211_BAND_2GHZ ? 1 : 2;
	req->chan.primary = chandef->chan->hw_value;
	req->chan.tx_nss = nss;
	req->chan.rx_nss = nss;

	/* like in the HT operation element: 1 is above, 3 below */
	if (cfg80211_chandef_get_width(chandef) >= 40) {
		freq40 = cfg80211_chandef_primary(chandef,
						  NL80211_CHAN_WIDTH_40, NULL);
		req->chan.sco = freq40 > chandef->chan->center_freq ? 1 : 3;
		req->chan.ht_op1 = req->chan.sco | BIT(2);
	}

	if (chandef->width == NL80211_CHAN_WIDTH_80) {
		req->chan.vht_width = 1;
		req->chan.vht_center1 =
			ieee80211_frequency_to_channel(chandef->center_freq1);
	}
}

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
		/* like in an operating mode notification */
		req->vht_opmode = min_t(int, peer->bandwidth,
					IEEE80211_STA_RX_BW_80) |
				  (peer->rx_nss - 1) << 4;
	}
}

#define MT6768_KEY_CCMP		4
#define MT6768_KEY_BIP		6

/* A key that the firmware puts into the station table */
struct mt6768_key_req {
	u8 add;
	u8 tx;
	u8 pairwise;
	u8 authenticator;
	u8 addr[ETH_ALEN];
	u8 bss_idx;
	u8 cipher;
	u8 key_idx;
	u8 key_len;
	u8 wlan_idx;
	u8 mfp;			/* are management frames encrypted, too? */
	u8 key[32];
	u8 rsc[16];
} __packed;

static inline void mt6768_key_fill(struct mt6768_key_req *req,
				   const struct ieee80211_key_conf *key,
				   bool add)
{
	bool pairwise = key->flags & IEEE80211_KEY_FLAG_PAIRWISE;

	req->pairwise = pairwise;
	req->key_idx = key->keyidx;
	if (!add)
		return;

	req->add = 1;
	req->tx = pairwise;
	req->cipher = key->cipher == WLAN_CIPHER_SUITE_AES_CMAC ?
		      MT6768_KEY_BIP : MT6768_KEY_CCMP;
	req->key_len = key->keylen;
	memcpy(req->key, key->key, min_t(size_t, key->keylen, sizeof(req->key)));
}

/* The firmware has agreed to receive aggregates from a peer. */
struct mt6768_rx_addba {
	u8 sta_idx;
	u8 dialog_token;
	__le16 params;
	__le16 timeout;
	__le16 start_seq;
} __packed;

struct mt6768_rx_delba {
	u8 sta_idx;
	u8 tid;
	u8 rsv[2];
} __packed;

static inline u8 mt6768_rx_addba_tid(const struct mt6768_rx_addba *ba)
{
	return le16_get_bits(ba->params, IEEE80211_ADDBA_PARAM_TID_MASK);
}

static inline u16 mt6768_rx_addba_ssn(const struct mt6768_rx_addba *ba)
{
	return le16_get_bits(ba->start_seq, IEEE80211_SCTL_SEQ);
}

#endif
