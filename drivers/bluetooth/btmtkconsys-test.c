// SPDX-License-Identifier: GPL-2.0-only
/*
 * KUnit tests for the MT6768 Bluetooth driver
 *
 * The driver is compiled in here a second time, with a made-up chip in place
 * of the chip driver.
 */

#include <kunit/device.h>
#include <kunit/skbuff.h>
#include <kunit/test.h>

#define mtk_consys_from_aux fake_from_aux
#define mtk_consys_func_on fake_func_on
#define mtk_consys_func_off fake_func_off
#define mtk_consys_bt_send fake_bt_send

#include <linux/auxiliary_bus.h>
#undef module_auxiliary_driver
#define module_auxiliary_driver(drv) \
	static struct auxiliary_driver *unused_driver __maybe_unused = &(drv)

#include "btmtkconsys.c"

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

struct mtk_consys {
	const struct mtk_consys_ops *ops;
	void *priv;
	int switched_on, on_result;
	int busy;		/* refuse this many packets first */
	int commands, resets, bad;
};

static struct mtk_consys fake;

struct mtk_consys *mtk_consys_from_aux(struct auxiliary_device *adev)
{
	return &fake;
}

int mtk_consys_func_on(struct mtk_consys *cs, enum mtk_consys_func func,
		       const struct mtk_consys_ops *ops, void *priv)
{
	cs->switched_on++;
	if (cs->on_result)
		return cs->on_result;
	cs->ops = ops;
	cs->priv = priv;
	return 0;
}

void mtk_consys_func_off(struct mtk_consys *cs, enum mtk_consys_func func)
{
	cs->ops = NULL;
}

/* Every command succeeds. The answers come in pieces, all in one buffer. */
int mtk_consys_bt_send(struct mtk_consys *cs, const u8 *data, size_t len)
{
	u8 ev[3 + 4 + 64] = { HCI_EVENT_PKT, HCI_EV_CMD_COMPLETE, 4 + 64, 1 };

	if (!cs->ops)
		return -ENODEV;
	if (cs->busy) {
		cs->busy--;
		cs->ops->bt_tx_ready(cs->priv);
		return -EAGAIN;
	}
	if (len < 4 || data[0] != HCI_COMMAND_PKT || len != 4 + data[3]) {
		cs->bad++;
		return 0;
	}
	cs->commands++;
	if (get_unaligned_le16(data + 1) == HCI_OP_RESET)
		cs->resets++;
	ev[4] = data[1];
	ev[5] = data[2];
	cs->ops->bt_recv(cs->priv, ev, 2);
	cs->ops->bt_recv(cs->priv, ev + 2, 10);
	cs->ops->bt_recv(cs->priv, ev + 12, sizeof(ev) - 12);
	return 0;
}

/* Let the core set up a controller, then take it away. */
static void set_up(struct kunit *test, unsigned int err_rx)
{
	struct device *parent = kunit_device_register(test, "btmtkconsys-chip");
	struct auxiliary_device *adev;
	struct btmtkconsys *bt;
	int i;

	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, parent);
	adev = auxiliary_device_create(parent, "btmtkconsys-test", "bt", NULL, 0);
	KUNIT_ASSERT_NOT_NULL(test, adev);
	KUNIT_ASSERT_EQ(test, btmtkconsys_probe(adev, NULL), 0);

	bt = auxiliary_get_drvdata(adev);
	/* The core stays in its setup phase if the chip does not start. */
	for (i = 0; i < 100 && hci_dev_test_flag(bt->hdev, HCI_SETUP) &&
	     !(fake.on_result && fake.switched_on); i++)
		msleep(100);
	KUNIT_EXPECT_EQ(test, bt->hdev->stat.err_rx, err_rx);
	btmtkconsys_remove(adev);
	auxiliary_device_destroy(adev);

	KUNIT_EXPECT_EQ(test, fake.switched_on, 1);
	KUNIT_EXPECT_NULL(test, fake.ops);
	KUNIT_EXPECT_EQ(test, fake.bad, 0);
}

static void sets_up(struct kunit *test)
{
	fake = (struct mtk_consys){};
	set_up(test, 0);
	KUNIT_EXPECT_GT(test, fake.commands, 1);
	KUNIT_EXPECT_EQ(test, fake.resets, 1);
}

/* A packet that the chip has no room for is sent later, once. */
static void waits_for_room(struct kunit *test)
{
	fake = (struct mtk_consys){ .busy = 3 };
	set_up(test, 0);
	KUNIT_EXPECT_EQ(test, fake.busy, 0);
	KUNIT_EXPECT_GT(test, fake.commands, 1);
	KUNIT_EXPECT_EQ(test, fake.resets, 1);
}

static void chip_does_not_start(struct kunit *test)
{
	fake = (struct mtk_consys){ .on_result = -ETIMEDOUT };
	set_up(test, 0);
	KUNIT_EXPECT_EQ(test, fake.commands, 0);
}

static struct kunit_case btmtkconsys_cases[] = {
	KUNIT_CASE(fix_sync_train),
	KUNIT_CASE(leave_others),
	KUNIT_CASE(leave_short),
	KUNIT_CASE(sets_up),
	KUNIT_CASE(waits_for_room),
	KUNIT_CASE(chip_does_not_start),
	{}
};

static struct kunit_suite btmtkconsys_suite = {
	.name = "btmtkconsys",
	.test_cases = btmtkconsys_cases,
};
kunit_test_suite(btmtkconsys_suite);

