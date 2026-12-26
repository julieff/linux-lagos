// SPDX-License-Identifier: BSD-3-Clause-Clear
/* Tests of how a scan is split into sending and listening */

#include <kunit/test.h>
#include <linux/module.h>
#include "mt6768_scan.h"

#define CHAN(_nr, _flags) { .hw_value = _nr, .flags = _flags }

static struct ieee80211_channel chan[] = {
	CHAN(1, 0),
	CHAN(13, IEEE80211_CHAN_NO_IR),
	CHAN(36, 0),
	CHAN(52, IEEE80211_CHAN_RADAR),
	CHAN(100, IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR),
};

static struct ieee80211_scan_request *scan_req(struct kunit *test, int first,
					       int n)
{
	struct ieee80211_scan_request *req;
	int i;

	req = kunit_kzalloc(test, struct_size(req, req.channels, n), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, req);
	req->req.n_ssids = 2;
	req->req.ie_len = 7;
	req->req.n_channels = n;
	for (i = 0; i < n; i++)
		req->req.channels[i] = &chan[first + i];

	return req;
}

static void scan_sending(struct kunit *test)
{
	struct ieee80211_scan_request *part;

	part = mt6768_scan_part(scan_req(test, 0, 5), false);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, part);
	KUNIT_EXPECT_EQ(test, part->req.n_ssids, 2);
	KUNIT_EXPECT_EQ(test, part->req.ie_len, 7);
	KUNIT_ASSERT_EQ(test, part->req.n_channels, 2);
	KUNIT_EXPECT_EQ(test, part->req.channels[0]->hw_value, 1);
	KUNIT_EXPECT_EQ(test, part->req.channels[1]->hw_value, 36);
	kfree(part);
}

/* No network name to ask for is what keeps the firmware from sending. */
static void scan_listening(struct kunit *test)
{
	struct ieee80211_scan_request *part;

	part = mt6768_scan_part(scan_req(test, 0, 5), true);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, part);
	KUNIT_EXPECT_EQ(test, part->req.n_ssids, 0);
	KUNIT_ASSERT_EQ(test, part->req.n_channels, 3);
	KUNIT_EXPECT_EQ(test, part->req.channels[0]->hw_value, 13);
	KUNIT_EXPECT_EQ(test, part->req.channels[1]->hw_value, 52);
	KUNIT_EXPECT_EQ(test, part->req.channels[2]->hw_value, 100);
	kfree(part);
}

/* An empty channel list would make the firmware scan all channels. */
static void scan_empty_part(struct kunit *test)
{
	KUNIT_EXPECT_NULL(test, mt6768_scan_part(scan_req(test, 0, 1), true));
	KUNIT_EXPECT_NULL(test, mt6768_scan_part(scan_req(test, 3, 2), false));
}

/* A scan that was asked to listen only does so everywhere. */
static void scan_all_listening(struct kunit *test)
{
	struct ieee80211_scan_request *req = scan_req(test, 0, 5), *part;

	req->req.n_ssids = 0;

	KUNIT_EXPECT_NULL(test, mt6768_scan_part(req, false));
	part = mt6768_scan_part(req, true);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, part);
	KUNIT_EXPECT_EQ(test, part->req.n_channels, 5);
	kfree(part);
}

static struct kunit_case mt6768_scan_cases[] = {
	KUNIT_CASE(scan_sending),
	KUNIT_CASE(scan_listening),
	KUNIT_CASE(scan_empty_part),
	KUNIT_CASE(scan_all_listening),
	{}
};

static struct kunit_suite mt6768_scan_suite = {
	.name = "mt6768-wmac-scan",
	.test_cases = mt6768_scan_cases,
};

kunit_test_suite(mt6768_scan_suite);

MODULE_DESCRIPTION("KUnit tests for the MT6768 Wi-Fi scan");
MODULE_LICENSE("Dual BSD/GPL");
