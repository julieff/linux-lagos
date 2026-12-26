// SPDX-License-Identifier: GPL-2.0-only
/* KUnit tests for the corrections to the MT6768 controller's events */

#include <kunit/skbuff.h>
#include <kunit/test.h>

#include "btmtkconsys.h"

/* Command Complete for Read Local Extended Features, page 2 */
static const u8 page2[] = {
	0x0e, 0x0e, 0x01, 0x04, 0x10, 0x00, 0x02, 0x02,
	0x0f, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05,
};

static void check(struct kunit *test, const u8 *in, const u8 *out, size_t len)
{
	struct sk_buff *skb = kunit_zalloc_skb(test, len, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, skb);
	skb_put_data(skb, in, len);
	btmtkconsys_fix_event(skb);
	KUNIT_ASSERT_EQ(test, skb->len, len);
	KUNIT_EXPECT_MEMEQ(test, skb->data, out, len);
}

static void fix_sync_train(struct kunit *test)
{
	u8 want[sizeof(page2)];

	memcpy(want, page2, sizeof(want));
	want[8] = 0x0a;
	check(test, page2, want, sizeof(want));
}

static void leave_others(struct kunit *test)
{
	static const struct {
		u8 pos, val;
	} changes[] = {
		{ 0, 0x0f },	/* another event */
		{ 3, 0x03 },	/* another command */
		{ 5, 0x01 },	/* an error */
		{ 6, 0x01 },	/* another page */
	};
	u8 ev[sizeof(page2)];
	int i;

	for (i = 0; i < ARRAY_SIZE(changes); i++) {
		memcpy(ev, page2, sizeof(ev));
		ev[changes[i].pos] = changes[i].val;
		check(test, ev, ev, sizeof(ev));
	}
}

static void leave_short(struct kunit *test)
{
	size_t len;

	for (len = 1; len < sizeof(page2); len++)
		check(test, page2, page2, len);
}

static struct kunit_case btmtkconsys_cases[] = {
	KUNIT_CASE(fix_sync_train),
	KUNIT_CASE(leave_others),
	KUNIT_CASE(leave_short),
	{}
};

static struct kunit_suite btmtkconsys_suite = {
	.name = "btmtkconsys",
	.test_cases = btmtkconsys_cases,
};
kunit_test_suite(btmtkconsys_suite);

MODULE_DESCRIPTION("KUnit tests for the MT6768 Bluetooth driver");
MODULE_LICENSE("GPL");
