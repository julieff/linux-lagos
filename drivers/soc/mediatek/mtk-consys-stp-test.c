// SPDX-License-Identifier: GPL-2.0-only
/* KUnit tests for the STP framing of MediaTek's connectivity chips. */

#include <kunit/test.h>
#include <linux/crc16.h>
#include <linux/string.h>

#include "mtk-consys-stp.h"

struct stp_ctx {
	struct mtk_stp stp;
	u8 tx[32768];
	size_t tx_len;
	unsigned int rx_count;
	u8 rx_type;
	u8 rx[MTK_STP_MAX_PAYLOAD];
	size_t rx_len;
};

static void test_xmit(void *priv, const u8 *data, size_t len)
{
	struct stp_ctx *ctx = priv;

	if (ctx->tx_len + len > sizeof(ctx->tx))
		return;
	memcpy(ctx->tx + ctx->tx_len, data, len);
	ctx->tx_len += len;
}

static void test_recv(void *priv, u8 type, const u8 *data, size_t len)
{
	struct stp_ctx *ctx = priv;

	ctx->rx_count++;
	ctx->rx_type = type;
	ctx->rx_len = len;
	memcpy(ctx->rx, data, len);
}

static const struct mtk_stp_ops test_ops = {
	.xmit = test_xmit,
	.recv = test_recv,
};

static const u8 query[] = { 0x01, 0x04, 0x01, 0x00, 0x04 };
static const u8 event[] = { 0x02, 0x07, 0x01, 0x00, 0x00 };

/* A frame as the chip would send it, built independently of the code. */
static size_t chip_frame(u8 *out, u8 seq, u8 ack, u8 type, const u8 *data,
			 size_t len)
{
	u16 crc = crc16(0, data, len);

	out[0] = 0x80 | seq << 3 | ack;
	out[1] = type << 4 | len >> 8;
	out[2] = len;
	out[3] = out[0] + out[1] + out[2];
	memcpy(out + 4, data, len);
	out[4 + len] = crc;
	out[5 + len] = crc >> 8;
	return len + 6;
}

static void chip_ack(struct stp_ctx *ctx, u8 ack)
{
	u8 f[4] = { 0x80 | ack, 0, 0, 0x80 | ack };

	mtk_stp_rx(&ctx->stp, f, sizeof(f));
}

static int stp_test_init(struct kunit *test)
{
	struct stp_ctx *ctx = kunit_kzalloc(test, sizeof(*ctx), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, ctx);
	mtk_stp_init(&ctx->stp, &test_ops, ctx);
	test->priv = ctx;
	return 0;
}

static void stp_first_frame(struct kunit *test)
{
	static const u8 hdr[] = { 0x87, 0x40, 0x05, 0xcc };
	struct stp_ctx *ctx = test->priv;
	u16 crc = crc16(0, query, sizeof(query));

	KUNIT_EXPECT_FALSE(test, mtk_stp_pending(&ctx->stp));
	KUNIT_ASSERT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_WMT, query,
					   sizeof(query)), 0);
	KUNIT_ASSERT_EQ(test, ctx->tx_len, 11);
	KUNIT_EXPECT_MEMEQ(test, ctx->tx, hdr, sizeof(hdr));
	KUNIT_EXPECT_MEMEQ(test, ctx->tx + 4, query, sizeof(query));
	KUNIT_EXPECT_EQ(test, ctx->tx[9], crc & 0xff);
	KUNIT_EXPECT_EQ(test, ctx->tx[10], crc >> 8);
	KUNIT_EXPECT_TRUE(test, mtk_stp_pending(&ctx->stp));
}

static void stp_ack_on_receive(struct kunit *test)
{
	static const u8 ack[] = { 0x80, 0x00, 0x00, 0x80 };
	struct stp_ctx *ctx = test->priv;
	u8 f[16];
	size_t n = chip_frame(f, 0, 7, MTK_STP_WMT, event, sizeof(event));

	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 1);
	KUNIT_EXPECT_EQ(test, ctx->rx_type, MTK_STP_WMT);
	KUNIT_ASSERT_EQ(test, ctx->rx_len, sizeof(event));
	KUNIT_EXPECT_MEMEQ(test, ctx->rx, event, sizeof(event));
	KUNIT_ASSERT_EQ(test, ctx->tx_len, sizeof(ack));
	KUNIT_EXPECT_MEMEQ(test, ctx->tx, ack, sizeof(ack));
}

static void stp_window(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	int i;

	for (i = 0; i < 7; i++)
		KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT,
						   query, sizeof(query)), 0);
	KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT, query,
					   sizeof(query)), -EAGAIN);
	chip_ack(ctx, 2);
	for (i = 0; i < 3; i++)
		KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT,
						   query, sizeof(query)), 0);
	KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT, query,
					   sizeof(query)), -EAGAIN);
	/* The newest frame is number 1 now: that acknowledges everything. */
	chip_ack(ctx, 1);
	KUNIT_EXPECT_FALSE(test, mtk_stp_pending(&ctx->stp));
}

static void stp_split_and_merged(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	u8 f[32];
	size_t n, i;

	n = chip_frame(f, 0, 7, MTK_STP_WMT, event, sizeof(event));
	n += chip_frame(f + n, 1, 7, MTK_STP_BT, query, sizeof(query));

	for (i = 0; i < n; i++)
		mtk_stp_rx(&ctx->stp, f + i, 1);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 2);

	mtk_stp_reset(&ctx->stp);
	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 4);
	KUNIT_EXPECT_EQ(test, ctx->rx_type, MTK_STP_BT);
}

static void stp_bad_header_resync(struct kunit *test)
{
	static const u8 junk[] = { 0x55, 0x55, 0x00, 0x87, 0x40, 0x05, 0x11 };
	struct stp_ctx *ctx = test->priv;
	u8 f[32];
	size_t n;

	memcpy(f, junk, sizeof(junk));
	n = sizeof(junk);
	n += chip_frame(f + n, 0, 7, MTK_STP_WMT, event, sizeof(event));
	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 1);
}

static void stp_bad_crc(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	u8 f[16];
	size_t n = chip_frame(f, 0, 7, MTK_STP_WMT, event, sizeof(event));

	f[5] ^= 0x40;
	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 0);
	/* An answer may only repeat the old acknowledgement. */
	if (ctx->tx_len)
		KUNIT_EXPECT_EQ(test, ctx->tx[0], 0x87);
	f[5] ^= 0x40;
	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 1);
}

static void stp_duplicate(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	u8 f[16];
	size_t n = chip_frame(f, 0, 7, MTK_STP_WMT, event, sizeof(event));

	mtk_stp_rx(&ctx->stp, f, n);
	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 1);
	KUNIT_ASSERT_EQ(test, ctx->tx_len, 8);
	KUNIT_EXPECT_MEMEQ(test, ctx->tx, ctx->tx + 4, 4);
}

static void stp_retransmit(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	int i;

	mtk_stp_send(&ctx->stp, MTK_STP_WMT, query, sizeof(query));
	mtk_stp_send(&ctx->stp, MTK_STP_WMT, event, sizeof(event));
	KUNIT_ASSERT_EQ(test, ctx->tx_len, 22);
	KUNIT_EXPECT_EQ(test, mtk_stp_timeout(&ctx->stp), 0);
	KUNIT_ASSERT_EQ(test, ctx->tx_len, 44);
	KUNIT_EXPECT_MEMEQ(test, ctx->tx, ctx->tx + 22, 22);

	chip_ack(ctx, 0);
	for (i = 0; i < 10; i++)
		KUNIT_EXPECT_EQ(test, mtk_stp_timeout(&ctx->stp), 0);
	KUNIT_EXPECT_EQ(test, ctx->tx_len, 44 + 10 * 11);
	KUNIT_EXPECT_EQ(test, mtk_stp_timeout(&ctx->stp), -EIO);
}

static void stp_oversize(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	u8 *big = kunit_kzalloc(test, 2049, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, big);
	KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT, big, 2049),
			-EMSGSIZE);
	KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT, big, 0),
			-EMSGSIZE);
	KUNIT_EXPECT_EQ(test, ctx->tx_len, 0);
	KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT, big, 2048),
			0);
}

static void stp_plain_send(struct kunit *test)
{
	static const u8 frame[] = { 0x80, 0x40, 0x05, 0x00,
				    0x01, 0x04, 0x01, 0x00, 0x04, 0x00, 0x00 };
	struct stp_ctx *ctx = test->priv;
	unsigned int i;

	mtk_stp_reset_plain(&ctx->stp);
	/* Nothing is acknowledged, so there is no window to fill. */
	for (i = 0; i < 2 * MTK_STP_WINDOW; i++) {
		ctx->tx_len = 0;
		KUNIT_ASSERT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_WMT, query,
						   sizeof(query)), 0);
		KUNIT_ASSERT_EQ(test, ctx->tx_len, sizeof(frame));
		KUNIT_EXPECT_MEMEQ(test, ctx->tx, frame, sizeof(frame));
	}
	KUNIT_EXPECT_FALSE(test, mtk_stp_pending(&ctx->stp));
}

static void stp_plain_receive(struct kunit *test)
{
	static const u8 frame[] = { 0x55, 0x80, 0x40, 0x05, 0x00,
				    0x02, 0x07, 0x01, 0x00, 0x00, 0x00, 0x00 };
	struct stp_ctx *ctx = test->priv;
	unsigned int i;

	mtk_stp_reset_plain(&ctx->stp);
	mtk_stp_rx(&ctx->stp, frame, 7);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 0);
	mtk_stp_rx(&ctx->stp, frame + 7, sizeof(frame) - 7);
	/* The numbers stay 0: the same frame again is not a repeat. */
	mtk_stp_rx(&ctx->stp, frame + 1, sizeof(frame) - 1);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 2);
	KUNIT_EXPECT_EQ(test, ctx->rx_type, MTK_STP_WMT);
	KUNIT_ASSERT_EQ(test, ctx->rx_len, sizeof(event));
	KUNIT_EXPECT_MEMEQ(test, ctx->rx, event, sizeof(event));
	KUNIT_EXPECT_EQ(test, ctx->tx_len, 0);

	/* Full framing starts from the beginning afterwards. */
	mtk_stp_reset(&ctx->stp);
	for (i = 0; i < MTK_STP_WINDOW; i++)
		KUNIT_ASSERT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_WMT, query,
						   sizeof(query)), 0);
	KUNIT_EXPECT_EQ(test, ctx->tx[0], 0x87);
	KUNIT_EXPECT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_WMT, query,
					   sizeof(query)), -EAGAIN);
}

static void stp_room(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	int i;

	for (i = 7; i > 0; i--) {
		KUNIT_EXPECT_EQ(test, mtk_stp_room(&ctx->stp), i);
		KUNIT_ASSERT_EQ(test, mtk_stp_send(&ctx->stp, MTK_STP_BT, query,
						   sizeof(query)), 0);
	}
	KUNIT_EXPECT_EQ(test, mtk_stp_room(&ctx->stp), 0);
	chip_ack(ctx, 6);
	KUNIT_EXPECT_EQ(test, mtk_stp_room(&ctx->stp), 7);
}

static void stp_lost_payload(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;
	u8 f[16];
	size_t n = chip_frame(f, 0, 7, MTK_STP_WMT, event, sizeof(event));

	mtk_stp_rx(&ctx->stp, f, 6);
	mtk_stp_rx(&ctx->stp, f + 9, n - 9);
	KUNIT_EXPECT_EQ(test, ctx->rx_count, 0);
	/* The start of the next frame fills the gap, so that one is lost too. */
	mtk_stp_rx(&ctx->stp, f, n);
	mtk_stp_rx(&ctx->stp, f, n);
	KUNIT_ASSERT_EQ(test, ctx->rx_count, 1);
	KUNIT_ASSERT_EQ(test, ctx->rx_len, sizeof(event));
	KUNIT_EXPECT_MEMEQ(test, ctx->rx, event, sizeof(event));
}

static void stp_ack_never_sent(struct kunit *test)
{
	struct stp_ctx *ctx = test->priv;

	mtk_stp_send(&ctx->stp, MTK_STP_BT, query, sizeof(query));
	mtk_stp_send(&ctx->stp, MTK_STP_BT, query, sizeof(query));
	chip_ack(ctx, 4);
	KUNIT_EXPECT_EQ(test, mtk_stp_room(&ctx->stp), 5);
	chip_ack(ctx, 1);
	KUNIT_EXPECT_EQ(test, mtk_stp_room(&ctx->stp), 7);
}

static void stp_header_too_long(struct kunit *test)
{
	static const u16 lengths[] = { 2049, 4095 };
	struct stp_ctx *ctx = test->priv;
	u8 f[16];
	size_t n;
	int i;

	for (i = 0; i < ARRAY_SIZE(lengths); i++) {
		u8 hdr[4] = { 0x87, lengths[i] >> 8, lengths[i] & 0xff };

		hdr[3] = hdr[0] + hdr[1] + hdr[2];
		mtk_stp_rx(&ctx->stp, hdr, sizeof(hdr));
		n = chip_frame(f, i, 7, MTK_STP_WMT, event, sizeof(event));
		mtk_stp_rx(&ctx->stp, f, n);
		KUNIT_EXPECT_EQ(test, ctx->rx_count, i + 1);
	}
}

static struct kunit_case stp_cases[] = {
	KUNIT_CASE(stp_first_frame),
	KUNIT_CASE(stp_ack_on_receive),
	KUNIT_CASE(stp_window),
	KUNIT_CASE(stp_split_and_merged),
	KUNIT_CASE(stp_bad_header_resync),
	KUNIT_CASE(stp_bad_crc),
	KUNIT_CASE(stp_duplicate),
	KUNIT_CASE(stp_retransmit),
	KUNIT_CASE(stp_oversize),
	KUNIT_CASE(stp_plain_send),
	KUNIT_CASE(stp_plain_receive),
	KUNIT_CASE(stp_room),
	KUNIT_CASE(stp_lost_payload),
	KUNIT_CASE(stp_ack_never_sent),
	KUNIT_CASE(stp_header_too_long),
	{}
};

static struct kunit_suite stp_suite = {
	.name = "mtk-consys-stp",
	.init = stp_test_init,
	.test_cases = stp_cases,
};
kunit_test_suite(stp_suite);

MODULE_DESCRIPTION("KUnit tests for MediaTek STP framing");
MODULE_LICENSE("GPL");
