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

static struct kunit_case mt6768_sta_cases[] = {
	KUNIT_CASE(sta_layout),
	KUNIT_CASE(sta_2ghz_legacy),
	KUNIT_CASE(sta_2ghz_cck),
	KUNIT_CASE(sta_5ghz_vht),
	KUNIT_CASE(sta_no_ldpc),
	{}
};

static struct kunit_suite mt6768_sta_suite = {
	.name = "mt6768-wmac-sta",
	.test_cases = mt6768_sta_cases,
};

kunit_test_suite(mt6768_sta_suite);

MODULE_DESCRIPTION("KUnit tests for the MT6768 Wi-Fi station command");
MODULE_LICENSE("Dual BSD/GPL");
