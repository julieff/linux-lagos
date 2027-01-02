// SPDX-License-Identifier: BSD-3-Clause-Clear
/* Tests of the station command: its layout and what is told about a peer */

#include <kunit/test.h>
#include <linux/module.h>
#include "mt6768_sta.h"

#define AT(_field, _offset) \
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_sta_req, _field), _offset)

/* The firmware reads the fields at these places. */
static void sta_layout(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, sizeof(struct mt6768_sta_req), 168);
	AT(addr, 2);
	AT(aid, 8);
	AT(bss_idx, 12);
	AT(phy_types, 13);
	AT(rates, 14);
	AT(basic_rates, 16);
	AT(qos, 18);
	AT(state, 20);
	AT(ht_mcs, 21);
	AT(ht_rx_mask, 24);
	AT(ht_cap, 40);
	AT(ampdu_param, 48);
	AT(rcpi, 50);
	AT(wlan_idx, 54);
	AT(bmc_wlan_idx, 55);
	AT(vht_cap, 56);
	AT(vht_mcs, 60);
	AT(rts_policy, 68);
	AT(tx_gf, 71);
	AT(tx_ampdu, 76);
	AT(tx_ba_size, 92);
	AT(tx_amsdu, 128);
}

/* The keys of a network, and their removal */
static void key_command(struct kunit *test)
{
	static const u8 secret[WLAN_KEY_LEN_CCMP] = { 0xa0, 0xa1, [15] = 0xaf };
	struct ieee80211_key_conf *key;
	struct mt6768_key_req req = {};

	KUNIT_EXPECT_EQ(test, sizeof(req), 64);
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_key_req, addr), 4);
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_key_req, bss_idx), 10);
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_key_req, wlan_idx), 14);
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_key_req, mfp), 15);
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_key_req, key), 16);

	key = kunit_kzalloc(test, struct_size(key, key, sizeof(secret)),
			    GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, key);
	key->cipher = WLAN_CIPHER_SUITE_CCMP;
	key->keyidx = 1;
	key->flags = IEEE80211_KEY_FLAG_PAIRWISE;
	key->keylen = sizeof(secret);
	memcpy(key->key, secret, sizeof(secret));

	mt6768_key_fill(&req, key, true);
	KUNIT_EXPECT_EQ(test, req.add, 1);
	KUNIT_EXPECT_EQ(test, req.tx, 1);
	KUNIT_EXPECT_EQ(test, req.pairwise, 1);
	KUNIT_EXPECT_EQ(test, req.authenticator, 0);
	KUNIT_EXPECT_EQ(test, req.cipher, 4);
	KUNIT_EXPECT_EQ(test, req.key_idx, 1);
	KUNIT_EXPECT_EQ(test, req.key_len, 16);
	KUNIT_EXPECT_MEMEQ(test, req.key, secret, sizeof(secret));
	KUNIT_EXPECT_EQ(test, req.key[16], 0);

	/* the key of the group's management frames */
	memset(&req, 0, sizeof(req));
	key->cipher = WLAN_CIPHER_SUITE_AES_CMAC;
	key->keyidx = 4;
	key->flags = 0;
	mt6768_key_fill(&req, key, true);
	KUNIT_EXPECT_EQ(test, req.add, 1);
	KUNIT_EXPECT_EQ(test, req.tx, 0);
	KUNIT_EXPECT_EQ(test, req.pairwise, 0);
	KUNIT_EXPECT_EQ(test, req.cipher, 6);
	KUNIT_EXPECT_EQ(test, req.key_idx, 4);

	/* and its removal, which does not need the key itself */
	memset(&req, 0, sizeof(req));
	mt6768_key_fill(&req, key, false);
	KUNIT_EXPECT_EQ(test, req.add, 0);
	KUNIT_EXPECT_EQ(test, req.key_idx, 4);
	KUNIT_EXPECT_EQ(test, req.key_len, 0);
	KUNIT_EXPECT_EQ(test, req.key[0], 0);

	/* the key of the group's data */
	memset(&req, 0, sizeof(req));
	key->cipher = WLAN_CIPHER_SUITE_CCMP;
	key->keyidx = 2;
	mt6768_key_fill(&req, key, true);
	KUNIT_EXPECT_EQ(test, req.tx, 0);
	KUNIT_EXPECT_EQ(test, req.pairwise, 0);
	KUNIT_EXPECT_EQ(test, req.cipher, 4);
}

/* An access point that only knows the rates of 802.11b and g */
static void sta_2ghz_legacy(struct kunit *test)
{
	struct ieee80211_link_sta peer = {
		.supp_rates[NL80211_BAND_2GHZ] = 0xfff,
	};
	struct mt6768_sta_req req = {};

	mt6768_sta_fill(&req, &peer, NL80211_BAND_2GHZ);

	KUNIT_EXPECT_EQ(test, req.phy_types, BIT(0) | BIT(1));
	/* bits 4 and 5 stand for rates that no one uses */
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.rates), 0x3fcf);
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.basic_rates), 0x000f);
	KUNIT_EXPECT_EQ(test, req.ht_mcs, 0);
}

/* 802.11b alone: no OFDM rates */
static void sta_2ghz_cck(struct kunit *test)
{
	struct ieee80211_link_sta peer = {
		.supp_rates[NL80211_BAND_2GHZ] = 0xf,
	};
	struct mt6768_sta_req req = {};

	mt6768_sta_fill(&req, &peer, NL80211_BAND_2GHZ);

	KUNIT_EXPECT_EQ(test, req.phy_types, BIT(0));
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.rates), 0x000f);
}

static void sta_5ghz_vht(struct kunit *test)
{
	struct ieee80211_link_sta peer = {
		.supp_rates[NL80211_BAND_5GHZ] = 0xff,
		.ht_cap = {
			.ht_supported = true,
			.cap = 0x09ef,
			.ampdu_factor = 3,
			.ampdu_density = 5,
			.mcs.rx_mask = { 0xff, 0xff },
		},
		.vht_cap = {
			.vht_supported = true,
			.cap = 0x338959b2,
			.vht_mcs.rx_mcs_map = cpu_to_le16(0xfffa),
			.vht_mcs.tx_mcs_map = cpu_to_le16(0xfffa),
		},
	};
	struct mt6768_sta_req req = {};

	mt6768_sta_fill(&req, &peer, NL80211_BAND_5GHZ);

	KUNIT_EXPECT_EQ(test, req.phy_types, BIT(3) | BIT(4) | BIT(5));
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.rates), 0x3fc0);
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.basic_rates), 0x0540);
	KUNIT_EXPECT_EQ(test, req.ht_mcs, 0xff);
	KUNIT_EXPECT_EQ(test, req.ht_rx_mask[1], 0xff);
	KUNIT_EXPECT_EQ(test, req.ampdu_param, 0x17);
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.vht_mcs.rx_mcs_map), 0xfffa);
}

/* Peers never acknowledged a frame that this chip sent with LDPC. */
static void sta_no_ldpc(struct kunit *test)
{
	struct ieee80211_link_sta peer = {
		.supp_rates[NL80211_BAND_5GHZ] = 0xff,
		.ht_cap = { .ht_supported = true, .cap = 0x09ef },
		.vht_cap = { .vht_supported = true, .cap = 0x338959b2 },
	};
	struct mt6768_sta_req req = {};

	mt6768_sta_fill(&req, &peer, NL80211_BAND_5GHZ);

	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.ht_cap), 0x09ee);
	KUNIT_EXPECT_EQ(test, le32_to_cpu(req.vht_cap), 0x338959a2);
}

#define BSS_AT(_field, _offset) \
	KUNIT_EXPECT_EQ(test, offsetof(struct mt6768_bss_req, _field), _offset)

static void bss_layout(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, sizeof(struct mt6768_bss_req), 120);
	BSS_AT(bssid, 36);
	BSS_AT(rates, 44);
	BSS_AT(sta_idx, 48);
	BSS_AT(non_ht_phy, 52);
	BSS_AT(phy_types, 55);
	BSS_AT(bmc_wlan_idx, 58);
	BSS_AT(private, 64);
	BSS_AT(chan, 68);
	BSS_AT(chan.ht_op3, 76);
	BSS_AT(chan.vht_width, 83);
	BSS_AT(chan.vht_basic_mcs, 86);
	BSS_AT(chan.rx_nss, 89);
	BSS_AT(dbdc_band, 90);
	BSS_AT(nss, 93);
}

static struct ieee80211_channel chan36 = {
	.band = NL80211_BAND_5GHZ, .center_freq = 5180, .hw_value = 36,
};

static struct ieee80211_channel chan40 = {
	.band = NL80211_BAND_5GHZ, .center_freq = 5200, .hw_value = 40,
};

static struct ieee80211_channel chan6 = {
	.band = NL80211_BAND_2GHZ, .center_freq = 2437, .hw_value = 6,
};

static void bss_80mhz(struct kunit *test)
{
	struct cfg80211_chan_def def = {
		.chan = &chan36,
		.width = NL80211_CHAN_WIDTH_80,
		.center_freq1 = 5210,
	};
	struct mt6768_sta_req sta = {
		.idx = 1,
		.phy_types = BIT(3) | BIT(4) | BIT(5),
		.rates = cpu_to_le16(0x3fc0),
		.basic_rates = cpu_to_le16(0x0540),
		.qos = 1,
	};
	struct mt6768_bss_req req = {};

	mt6768_bss_fill(&req, &def, &sta, 1);

	KUNIT_EXPECT_EQ(test, req.sta_idx, 1);
	KUNIT_EXPECT_EQ(test, req.qos, 1);
	KUNIT_EXPECT_EQ(test, req.phy_types, 0x38);
	KUNIT_EXPECT_EQ(test, req.non_ht_phy, 3);
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.rates), 0x3fc0);
	KUNIT_EXPECT_EQ(test, le16_to_cpu(req.basic_rates), 0x0540);
	KUNIT_EXPECT_EQ(test, req.nss, 1);
	KUNIT_EXPECT_EQ(test, req.chan.tx_nss, 1);
	KUNIT_EXPECT_EQ(test, req.chan.rx_nss, 1);
	KUNIT_EXPECT_EQ(test, req.chan.band, 2);
	KUNIT_EXPECT_EQ(test, req.chan.primary, 36);
	KUNIT_EXPECT_EQ(test, req.chan.sco, 1);
	KUNIT_EXPECT_EQ(test, req.chan.ht_op1, 0x5);
	KUNIT_EXPECT_EQ(test, req.chan.vht_width, 1);
	KUNIT_EXPECT_EQ(test, req.chan.vht_center1, 42);

	/* the other half of the same 40 MHz */
	def.chan = &chan40;
	mt6768_bss_fill(&req, &def, &sta, 1);
	KUNIT_EXPECT_EQ(test, req.chan.sco, 3);
	KUNIT_EXPECT_EQ(test, req.chan.ht_op1, 0x7);
}

static void bss_20mhz(struct kunit *test)
{
	struct cfg80211_chan_def def = {
		.chan = &chan6,
		.width = NL80211_CHAN_WIDTH_20,
		.center_freq1 = 2437,
	};
	struct mt6768_sta_req sta = { .phy_types = BIT(0) | BIT(1) | BIT(4) };
	struct mt6768_bss_req req = {};

	mt6768_bss_fill(&req, &def, &sta, 1);

	KUNIT_EXPECT_EQ(test, req.non_ht_phy, 1);
	KUNIT_EXPECT_EQ(test, req.chan.band, 1);
	KUNIT_EXPECT_EQ(test, req.chan.sco, 0);
	KUNIT_EXPECT_EQ(test, req.chan.ht_op1, 0);
	KUNIT_EXPECT_EQ(test, req.chan.vht_width, 0);
	KUNIT_EXPECT_EQ(test, req.chan.vht_center1, 0);
}

/* What the firmware tells when a peer has begun to send aggregates */
static void rx_addba(struct kunit *test)
{
	static const u8 event[] = { 3, 0x15, 0x16, 0x10, 0, 0, 0x30, 0x12 };
	const struct mt6768_rx_addba *ba = (const void *)event;

	KUNIT_EXPECT_EQ(test, sizeof(*ba), sizeof(event));
	KUNIT_EXPECT_EQ(test, ba->sta_idx, 3);
	KUNIT_EXPECT_EQ(test, mt6768_rx_addba_tid(ba), 5);
	KUNIT_EXPECT_EQ(test, mt6768_rx_addba_ssn(ba), 0x123);
}

static struct kunit_case mt6768_sta_cases[] = {
	KUNIT_CASE(sta_layout),
	KUNIT_CASE(key_command),
	KUNIT_CASE(sta_2ghz_legacy),
	KUNIT_CASE(sta_2ghz_cck),
	KUNIT_CASE(sta_5ghz_vht),
	KUNIT_CASE(sta_no_ldpc),
	KUNIT_CASE(bss_layout),
	KUNIT_CASE(bss_80mhz),
	KUNIT_CASE(bss_20mhz),
	KUNIT_CASE(rx_addba),
	{}
};

static struct kunit_suite mt6768_sta_suite = {
	.name = "mt6768-wmac-sta",
	.test_cases = mt6768_sta_cases,
};

kunit_test_suite(mt6768_sta_suite);

MODULE_DESCRIPTION("KUnit tests for the MT6768 Wi-Fi station command");
MODULE_LICENSE("Dual BSD/GPL");
