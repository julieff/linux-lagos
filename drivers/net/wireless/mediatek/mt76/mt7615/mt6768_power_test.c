// SPDX-License-Identifier: BSD-3-Clause-Clear
/* Tests of the power limit per centre channel, on made-up channel lists */

#include <kunit/test.h>
#include <linux/module.h>
#include "mt6768_power.h"

#define CH(_ch, _dbm, _flags) \
	{ .hw_value = (_ch), .max_reg_power = (_dbm), .flags = (_flags) }

static struct ieee80211_channel ch5[] = {
	CH(36, 23, 0), CH(40, 23, 0), CH(44, 22, 0), CH(48, 21, 0),
	CH(52, 20, 0), CH(56, 20, 0), CH(60, 20, 0), CH(64, 18, 0),
	CH(100, 26, 0), CH(104, 26, IEEE80211_CHAN_DISABLED),
	CH(144, 13, 0), CH(149, 40, 0),
	CH(177, 23, IEEE80211_CHAN_DISABLED),
};

static const struct ieee80211_supported_band band5 = {
	.band = NL80211_BAND_5GHZ,
	.channels = ch5,
	.n_channels = ARRAY_SIZE(ch5),
};

static struct ieee80211_channel ch2[] = {
	CH(1, 20, 0), CH(2, 20, 0), CH(3, 17, 0), CH(4, 20, 0), CH(5, 20, 0),
	CH(6, 20, 0), CH(7, 20, IEEE80211_CHAN_DISABLED),
};

static const struct ieee80211_supported_band band2 = {
	.band = NL80211_BAND_2GHZ,
	.channels = ch2,
	.n_channels = ARRAY_SIZE(ch2),
};

/* A 20 MHz channel has its own limit, in half dB. */
static void power_own_channel(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 36), 46);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 64), 36);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 144), 26);
}

/* A wide one has the lowest of the channels it covers. */
static void power_wide_channel(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 38), 46);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 46), 42);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 42), 42);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 58), 36);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 50), 36);
}

/*
 * At 2.4 GHz the same number is the centre of a 20 and of a 40 MHz channel.
 * A neighbour that is not allowed does not count.
 */
static void power_2ghz(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band2, 1), 34);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band2, 5), 34);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band2, 6), 40);
}

/* Nothing allowed there: no power, also when only a part is not allowed. */
static void power_not_allowed(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 177), 0);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 104), 0);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 102), 0);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 122), 0);
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band2, 14), 0);
}

/* The field holds at most 63. */
static void power_largest(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, mt6768_center_limit(&band5, 149), 63);
}

static struct kunit_case mt6768_power_cases[] = {
	KUNIT_CASE(power_own_channel),
	KUNIT_CASE(power_wide_channel),
	KUNIT_CASE(power_2ghz),
	KUNIT_CASE(power_not_allowed),
	KUNIT_CASE(power_largest),
	{}
};

static struct kunit_suite mt6768_power_suite = {
	.name = "mt6768-wmac-power",
	.test_cases = mt6768_power_cases,
};

kunit_test_suite(mt6768_power_suite);

MODULE_DESCRIPTION("KUnit tests for the MT6768 Wi-Fi power limits");
MODULE_LICENSE("Dual BSD/GPL");
