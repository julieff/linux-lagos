// SPDX-License-Identifier: GPL-2.0-only
/* KUnit tests for the MediaTek CCCI modem driver. */

#include <kunit/test.h>
#include <linux/if_ether.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "mtk_ccci_dma.h"
#include "mtk_ccci_hs.h"
#include "mtk_ccci_layout.h"
#include "mtk_ccci_ring.h"
#include "mtk_ccci_rpc.h"
#include "mtk_ccci_tags.h"

#define TAGS_SIZE	SZ_64K
#define DATA_START	0x1000

static u8 *tags_block(struct kunit *test)
{
	u8 *block = kunit_kzalloc(test, TAGS_SIZE, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, block);
	return block;
}

static void put_tag(u8 *block, size_t name_len, u32 off, const char *name,
		    u32 data_off, u32 data_len, u32 next)
{
	memset(block + off, 0, name_len);
	memcpy(block + off, name, strlen(name));
	put_unaligned_le32(data_off, block + off + name_len);
	put_unaligned_le32(data_len, block + off + name_len + 4);
	put_unaligned_le32(next, block + off + name_len + 8);
}

/* hdr_count, hdr_tbl_inf and md1_chk, each filled with its own pattern */
static void put_required(u8 *block, size_t name_len)
{
	u32 entry = name_len + 12;

	put_tag(block, name_len, 0, "hdr_count", DATA_START, 4, entry);
	put_unaligned_le32(1, block + DATA_START);
	put_tag(block, name_len, entry, "hdr_tbl_inf", DATA_START + 0x100, 24, 2 * entry);
	memset(block + DATA_START + 0x100, 0x22, 24);
	put_tag(block, name_len, 2 * entry, "md1_chk", DATA_START + 0x200, 188, 0);
	memset(block + DATA_START + 0x200, 0x33, 188);
}

static void check_required(struct kunit *test, size_t name_len, int version)
{
	u8 *block = tags_block(test);
	struct mtk_ccci_tags tags;
	const void *data;
	size_t len;

	put_required(block, name_len);
	KUNIT_ASSERT_EQ(test, mtk_ccci_tags_init(&tags, block, TAGS_SIZE), 0);
	KUNIT_EXPECT_EQ(test, tags.version, version);
	KUNIT_EXPECT_EQ(test, tags.count, 3);

	KUNIT_ASSERT_EQ(test, mtk_ccci_tag_get(&tags, "hdr_count", 4, &data, &len), 0);
	KUNIT_EXPECT_EQ(test, len, 4);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(data), 1);
	KUNIT_ASSERT_EQ(test, mtk_ccci_tag_get(&tags, "hdr_tbl_inf", 24, &data, &len), 0);
	KUNIT_EXPECT_EQ(test, len, 24);
	KUNIT_EXPECT_NULL(test, memchr_inv(data, 0x22, 24));
	KUNIT_ASSERT_EQ(test, mtk_ccci_tag_get(&tags, "md1_chk", 188, &data, &len), 0);
	KUNIT_EXPECT_EQ(test, len, 188);
	KUNIT_EXPECT_NULL(test, memchr_inv(data, 0x33, 188));

	KUNIT_EXPECT_STREQ(test, mtk_ccci_tag_name(&tags, 0, &len), "hdr_count");
	KUNIT_EXPECT_EQ(test, len, 4);
	KUNIT_EXPECT_STREQ(test, mtk_ccci_tag_name(&tags, 2, &len), "md1_chk");
	KUNIT_EXPECT_EQ(test, len, 188);
	KUNIT_EXPECT_NULL(test, mtk_ccci_tag_name(&tags, 3, &len));
	KUNIT_EXPECT_NULL(test, mtk_ccci_tag_name(&tags, -1, &len));
}

static void tags_v2(struct kunit *test)
{
	check_required(test, 64, 2);
}

static void tags_v1(struct kunit *test)
{
	check_required(test, 16, 1);
}

static void expect_unsound(struct kunit *test, const u8 *block, size_t size)
{
	struct mtk_ccci_tags tags;

	KUNIT_EXPECT_EQ(test, mtk_ccci_tags_init(&tags, block, size), -EINVAL);
}

static void tags_missing_required(struct kunit *test)
{
	u8 *block = tags_block(test);

	put_required(block, 64);
	block[2 * 76] = 'x';
	expect_unsound(test, block, TAGS_SIZE);
}

static void tags_out_of_bounds(struct kunit *test)
{
	u8 *block = tags_block(test);

	put_required(block, 64);
	put_unaligned_le32(0xfff0, block + 76 + 64);
	put_unaligned_le32(0x20, block + 76 + 68);
	expect_unsound(test, block, TAGS_SIZE);

	put_unaligned_le32(0xffffffff, block + 76 + 64);
	put_unaligned_le32(2, block + 76 + 68);
	expect_unsound(test, block, TAGS_SIZE);
}

static void tags_loop(struct kunit *test)
{
	u8 *block = tags_block(test);

	put_required(block, 64);
	/* An offset of 0 ends the list, so loop to the second entry. */
	put_unaligned_le32(76, block + 2 * 76 + 72);
	expect_unsound(test, block, TAGS_SIZE);
	/* An entry that names itself is a loop, too. */
	put_unaligned_le32(2 * 76, block + 2 * 76 + 72);
	expect_unsound(test, block, TAGS_SIZE);
}

static void tags_unterminated_name(struct kunit *test)
{
	u8 *block = tags_block(test);

	put_required(block, 64);
	memset(block + 76, 'A', 64);
	expect_unsound(test, block, TAGS_SIZE);
}

static void tags_all_zero(struct kunit *test)
{
	expect_unsound(test, tags_block(test), TAGS_SIZE);
}

static void tags_all_ones(struct kunit *test)
{
	u8 *block = tags_block(test);

	memset(block, 0xff, TAGS_SIZE);
	expect_unsound(test, block, TAGS_SIZE);
}

static void tags_tiny(struct kunit *test)
{
	u8 *block = tags_block(test);

	put_required(block, 64);
	expect_unsound(test, block, 8);
}

static void tag_get_errors(struct kunit *test)
{
	u8 *block = tags_block(test);
	struct mtk_ccci_tags tags;
	const void *data;
	size_t len;

	put_required(block, 64);
	KUNIT_ASSERT_EQ(test, mtk_ccci_tags_init(&tags, block, TAGS_SIZE), 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_tag_get(&tags, "hdr", 0, &data, &len), -ENOENT);
	KUNIT_EXPECT_EQ(test, mtk_ccci_tag_get(&tags, "hdr_count", 8, &data, &len), -EMSGSIZE);
}

static void area_match(struct kunit *test)
{
	/* The number depends on what else the bootloader has reserved. */
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("mblock-18-ccci_tag_mem"), MTK_CCCI_TAGS);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("mblock-7-ccci_tag_mem"), MTK_CCCI_TAGS);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("mblock-3-md_mem_usage"), MTK_CCCI_IMAGE);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("mblock-20-ap_md_nc_smem"), MTK_CCCI_NC);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("mblock-21-ap_md_c_smem"), MTK_CCCI_C);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("ccci_tag_mem_old"), -ENOENT);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match("ramoops@4d010000"), -ENOENT);
	KUNIT_EXPECT_EQ(test, mtk_ccci_area_match(""), -ENOENT);
}

static void nc_modem_addr(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, mtk_ccci_nc_modem_addr(0x72000000, 0), 0x40000000);
	KUNIT_EXPECT_EQ(test, mtk_ccci_nc_modem_addr(0x72000000, 0x100000), 0x40100000);
	/* The modem sees the 32 MiB that the area is in. */
	KUNIT_EXPECT_EQ(test, mtk_ccci_nc_modem_addr(0x73000000, 0x10), 0x41000010);
}

static u8 *ring_region(struct kunit *test, size_t size)
{
	u8 *region = kunit_kmalloc(test, size, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, region);
	memset(region, 0xa5, size);
	return region;
}

static void rings_normal(struct kunit *test)
{
	u8 *r = ring_region(test, MTK_CCCI_NC_RINGS_SIZE);
	u32 offs[MTK_CCCI_QUEUES];

	KUNIT_ASSERT_EQ(test, mtk_ccci_rings_init(r, MTK_CCCI_NC_RINGS_SIZE,
						  mtk_ccci_rings, offs), 0);
	KUNIT_EXPECT_EQ(test, offs[0], 0);
	KUNIT_EXPECT_EQ(test, offs[1], 213032);
	KUNIT_EXPECT_EQ(test, offs[7], 721176);
	KUNIT_EXPECT_EQ(test, offs[8], 721216);

	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r), 0xEE0000EE);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 4), 0xEE0000EE);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 8), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 12), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 16), 81920);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 20), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 24), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 28), 131072);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 213024), 0xFF0000FF);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 213028), 0xFF0000FF);
	/* A queue without room still has its frame. */
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 721176), 0xEE0000EE);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 721208), 0xFF0000FF);
}

static void rings_exception(struct kunit *test)
{
	u8 *r = ring_region(test, MTK_CCCI_NC_EXP_RINGS_SIZE);
	u32 offs[MTK_CCCI_QUEUES];

	KUNIT_ASSERT_EQ(test, mtk_ccci_rings_init(r, 123904, mtk_ccci_exp_rings, offs), 0);
	KUNIT_EXPECT_EQ(test, offs[1], 24616);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 16), 12288);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 28), 12288);
}

static void rings_no_space(struct kunit *test)
{
	u8 *r = ring_region(test, MTK_CCCI_NC_RINGS_SIZE);
	u32 offs[MTK_CCCI_QUEUES];

	KUNIT_EXPECT_EQ(test, mtk_ccci_rings_init(r, 721535, mtk_ccci_rings, offs), -ENOSPC);
	KUNIT_EXPECT_EQ(test, mtk_ccci_rings_init(r, 721536, mtk_ccci_rings, offs), 0);
	KUNIT_EXPECT_EQ(test, r[721536], 0xa5);
}

static void rings_clears_old_data(struct kunit *test)
{
	u8 *r = ring_region(test, MTK_CCCI_NC_RINGS_SIZE);
	u32 offs[MTK_CCCI_QUEUES];

	KUNIT_ASSERT_EQ(test, mtk_ccci_rings_init(r, MTK_CCCI_NC_RINGS_SIZE,
						  mtk_ccci_rings, offs), 0);
	KUNIT_EXPECT_NULL(test, memchr_inv(r + 32, 0, 81920 + 131072));
	/* also past the last ring */
	KUNIT_EXPECT_NULL(test, memchr_inv(r + 721536, 0, MTK_CCCI_NC_RINGS_SIZE - 721536));
}

/* A correct handshake 1: header, then the modem's list of features */
static u8 *hs1_message(struct kunit *test)
{
	u8 *msg = kunit_kzalloc(test, MTK_CCCI_HS1_LEN, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, msg);
	put_unaligned_le32(0x5555FFFF, msg + 12);
	put_unaligned_le32(0x49434343, msg + 16);
	memset(msg + 20, 0x11, 64);
	put_unaligned_le32(0x49434343, msg + 84);
	return msg;
}

static void hs1_ok(struct kunit *test)
{
	u8 *msg = hs1_message(test);

	KUNIT_EXPECT_EQ(test, mtk_ccci_check_hs1(msg, MTK_CCCI_HS1_LEN), 0);
	/* The sequence number and the assert bit share a word with the channel. */
	put_unaligned_le16(0x8001, msg + 10);
	KUNIT_EXPECT_EQ(test, mtk_ccci_check_hs1(msg, MTK_CCCI_HS1_LEN), 0);
}

static void hs1_bad(struct kunit *test)
{
	static const struct { u32 off, value; } wrong[] = {
		{ 4, 1 }, { 8, 1 }, { 12, 0 }, { 16, 0 }, { 84, 0 },
	};
	u8 *msg = hs1_message(test);
	int i;

	KUNIT_EXPECT_EQ(test, mtk_ccci_check_hs1(msg, MTK_CCCI_HS1_LEN - 1), -EBADMSG);
	for (i = 0; i < ARRAY_SIZE(wrong); i++) {
		msg = hs1_message(test);
		put_unaligned_le32(wrong[i].value, msg + wrong[i].off);
		KUNIT_EXPECT_EQ_MSG(test, mtk_ccci_check_hs1(msg, MTK_CCCI_HS1_LEN), -EBADMSG,
				    "offset %u", wrong[i].off);
	}
	memset(msg, 0, MTK_CCCI_HS1_LEN);
	KUNIT_EXPECT_EQ(test, mtk_ccci_check_hs1(msg, MTK_CCCI_HS1_LEN), -EBADMSG);
}

#define RING_RX		256
#define RING_TX		128

/* One small ring. The words from byte 8 on: read and write position and length
 * of each direction. The data that the modem sends starts at byte 32.
 */
static struct mtk_ccci_ring *small_ring(struct kunit *test)
{
	struct mtk_ccci_ring *ring = kunit_kzalloc(test, sizeof(*ring), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, ring);
	ring->rx_len = RING_RX;
	ring->tx_len = RING_TX;
	/* A guard behind the ring */
	ring->base = kunit_kzalloc(test, 40 + RING_RX + RING_TX + 64, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, ring->base);
	memset(ring->base + 32 + RING_RX + RING_TX, 0xa5, 72);
	return ring;
}

static void ring_pos(struct mtk_ccci_ring *ring, u32 rx_read, u32 rx_write,
		     u32 tx_read, u32 tx_write)
{
	put_unaligned_le32(rx_read, ring->base + 8);
	put_unaligned_le32(rx_write, ring->base + 12);
	put_unaligned_le32(tx_read, ring->base + 20);
	put_unaligned_le32(tx_write, ring->base + 24);
}

/* Put a packet where the modem would, and return the position behind it. */
static u32 modem_sends(struct mtk_ccci_ring *ring, u32 pos, const u8 *msg, u32 len)
{
	u8 packet[RING_RX] = {};
	u32 i, padded = round_up(len, 8);

	put_unaligned_le32(0xAABBAABB, packet);
	put_unaligned_le32(len, packet + 4);
	memcpy(packet + 8, msg, len);
	put_unaligned_le32(0xCCDDEEFF, packet + 8 + padded);
	put_unaligned_le32(0xCCDDEEFF, packet + 12 + padded);
	for (i = 0; i < padded + 16; i++)
		ring->base[32 + (pos + i) % RING_RX] = packet[i];
	return (pos + padded + 16) % RING_RX;
}

static void fill(u8 *msg, size_t len, u8 seed)
{
	while (len--)
		msg[len] = seed + len;
}

static void ring_read_two(struct kunit *test)
{
	struct mtk_ccci_ring *ring = small_ring(test);
	u8 a[17], b[16], buf[64];
	u32 pos;

	fill(a, sizeof(a), 1);
	fill(b, sizeof(b), 100);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), -ENODATA);

	pos = modem_sends(ring, 0, a, sizeof(a));
	pos = modem_sends(ring, pos, b, sizeof(b));
	ring_pos(ring, 0, pos, 0, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), 17);
	KUNIT_EXPECT_MEMEQ(test, buf, a, 17);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(ring->base + 8), 40);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), 16);
	KUNIT_EXPECT_MEMEQ(test, buf, b, 16);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), -ENODATA);
}

/* The end of the ring in the first marker, in the message, in the last marker */
static void ring_read_wraps(struct kunit *test)
{
	struct mtk_ccci_ring *ring = small_ring(test);
	u8 msg[60], buf[64];
	u32 start, end;

	fill(msg, sizeof(msg), 7);
	for (start = 0; start < RING_RX; start += 8) {
		end = modem_sends(ring, start, msg, sizeof(msg));
		ring_pos(ring, start, end, 0, 0);
		memset(buf, 0, sizeof(buf));
		KUNIT_EXPECT_EQ_MSG(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), 60,
				    "start %u", start);
		KUNIT_EXPECT_MEMEQ(test, buf, msg, 60);
		KUNIT_EXPECT_EQ(test, get_unaligned_le32(ring->base + 8), end);
	}
}

static void ring_read_damaged(struct kunit *test)
{
	struct mtk_ccci_ring *ring = small_ring(test);
	static const struct { u32 off, value; } wrong[] = {
		{ 8, RING_RX }, { 8, 0xfffffff8 }, { 8, 4 },		/* read position */
		{ 12, RING_RX }, { 12, 0xffffffff }, { 12, 44 }, { 12, 24 }, /* write */
		{ 32, 0 },						/* first marker */
		{ 36, 0 }, { 36, 15 }, { 36, 33 }, { 36, 0xfffffff0 }, { 36, 0xffffffff },
		{ 72, 0 }, { 76, 0 },					/* last marker */
	};
	u8 msg[32], buf[64];
	int i;

	fill(msg, sizeof(msg), 3);
	for (i = 0; i < ARRAY_SIZE(wrong); i++) {
		ring_pos(ring, 0, modem_sends(ring, 0, msg, sizeof(msg)), 0, 0);
		put_unaligned_le32(wrong[i].value, ring->base + wrong[i].off);
		KUNIT_EXPECT_EQ_MSG(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), -EBADMSG,
				    "offset %u value 0x%x", wrong[i].off, wrong[i].value);
	}
	/* What the ring says about its length does not matter. */
	ring_pos(ring, 0, modem_sends(ring, 0, msg, sizeof(msg)), 0, 0);
	put_unaligned_le32(0xffffffff, ring->base + 16);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_read(ring, buf, 31), -EMSGSIZE);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_read(ring, buf, sizeof(buf)), 32);
}

static void ring_write_format(struct kunit *test)
{
	struct mtk_ccci_ring *ring = small_ring(test);
	u8 *tx = ring->base + 32 + RING_RX;
	u8 msg[17];

	fill(msg, sizeof(msg), 9);
	KUNIT_ASSERT_EQ(test, mtk_ccci_ring_write(ring, msg, sizeof(msg)), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(tx), 0xAABBAABB);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(tx + 4), 17);
	KUNIT_EXPECT_MEMEQ(test, tx + 8, msg, 17);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(tx + 32), 0xCCDDEEFF);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(tx + 36), 0xCCDDEEFF);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(ring->base + 24), 40);
	KUNIT_EXPECT_NULL(test, memchr_inv(ring->base + 32, 0, RING_RX));
}

static void ring_write_wraps(struct kunit *test)
{
	struct mtk_ccci_ring *ring = small_ring(test);
	u8 *tx = ring->base + 32 + RING_RX;
	u8 msg[16];

	fill(msg, sizeof(msg), 50);
	ring_pos(ring, 0, 0, 112, 112);
	KUNIT_ASSERT_EQ(test, mtk_ccci_ring_write(ring, msg, sizeof(msg)), 0);
	KUNIT_EXPECT_MEMEQ(test, tx + 120, msg, 8);
	KUNIT_EXPECT_MEMEQ(test, tx, msg + 8, 8);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(tx + 8), 0xCCDDEEFF);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(ring->base + 24), 16);
	KUNIT_EXPECT_NULL(test, memchr_inv(tx + RING_TX, 0xa5, 72));
}

static void ring_write_full(struct kunit *test)
{
	struct mtk_ccci_ring *ring = small_ring(test);
	u8 msg[RING_TX] = {};
	int i;

	for (i = 0; i < 3; i++)
		KUNIT_ASSERT_EQ(test, mtk_ccci_ring_write(ring, msg, 16), 0);
	/* 32 bytes are left, but a full ring would look empty. */
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, 16), -EAGAIN);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(ring->base + 24), 96);
	/* The modem has read one. */
	ring_pos(ring, 0, 0, 32, 96);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, 16), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(ring->base + 24), 0);

	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, RING_TX), -EMSGSIZE);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, 15), -EINVAL);
	/* The modem moves its position in steps: not there yet is not damaged. */
	ring_pos(ring, 0, 0, RING_TX, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, 16), -EAGAIN);
	ring_pos(ring, 0, 0, 4, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, 16), -EAGAIN);
	ring_pos(ring, 0, 0, 0, 0xfffffff8);
	KUNIT_EXPECT_EQ(test, mtk_ccci_ring_write(ring, msg, 16), -EBADMSG);
	KUNIT_EXPECT_NULL(test, memchr_inv(ring->base + 32 + RING_RX + RING_TX, 0xa5, 72));
}

/* As the driver uses them: the first ring of the real layout */
static void ring_write_long(struct kunit *test)
{
	u8 *r = ring_region(test, MTK_CCCI_NC_RINGS_SIZE);
	struct mtk_ccci_ring ring = { .base = r, .rx_len = 80 * SZ_1K, .tx_len = 128 * SZ_1K };
	u8 *msg = kunit_kzalloc(test, 3456, GFP_KERNEL);
	u32 offs[MTK_CCCI_QUEUES];

	KUNIT_ASSERT_NOT_NULL(test, msg);
	fill(msg, 3456, 0);
	KUNIT_ASSERT_EQ(test, mtk_ccci_rings_init(r, MTK_CCCI_NC_RINGS_SIZE,
						  mtk_ccci_rings, offs), 0);
	KUNIT_ASSERT_EQ(test, mtk_ccci_ring_write(&ring, msg, 3456), 0);
	KUNIT_EXPECT_MEMEQ(test, r + 32 + 81920 + 8, msg, 3456);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 24), 3472);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(r + 213024), 0xFF0000FF);
}

static const struct mtk_ccci_hs_info hs_info = {
	.nc_addr = 0x40000000,
	.nc_size = 0x1070000,
	.c_addr = 0x46000000,
	.c_size = 0x1620000,
	.udc_data = 0x900000,
	.udc_data_size = 0x770000,
	.udc_table_size = 0x20000,
	.random = 0x12345678,
	.seconds = 0x100000002,
};

/* The feature list that the phone's modem sends */
static u8 *hs1_real(struct kunit *test)
{
	u8 *msg = hs1_message(test);

	memset(msg + 20, 0, 64);
	msg[20] = 2;
	memset(msg + 21, 3, 34);
	return msg;
}

/* Entry of a feature in our list: id, support, two zero bytes, length, data */
static const u8 *hs_entry(struct kunit *test, const u8 *list, size_t size, u8 id)
{
	size_t off = 0;
	int i;

	for (i = 0; i < id; i++) {
		KUNIT_ASSERT_LE(test, off + 8, size);
		KUNIT_ASSERT_EQ(test, list[off], i);
		off += 8 + get_unaligned_le32(list + off + 4);
	}
	KUNIT_ASSERT_LE(test, off + 8, size);
	KUNIT_ASSERT_EQ(test, list[off], id);
	KUNIT_ASSERT_EQ(test, get_unaligned_le16(list + off + 2), 0);
	KUNIT_ASSERT_LE(test, off + 8 + get_unaligned_le32(list + off + 4), size);
	return list + off;
}

static void hs_answer_real(struct kunit *test)
{
	static const struct { u8 id, support; u32 len, words[4]; } want[] = {
		{ 0, 2, 16, { 0, 0, 2, 0 } },
		{ 1, 2, 8, { 0x40000000, 0x10000 } },
		{ 2, 2, 8, { 0x40028000, 738304 } },
		{ 3, 1 },
		{ 4, 1 },
		{ 5, 2, 16 },
		{ 6, 2, 16 },
		{ 7, 2, 16, { 0x12345678 } },
		{ 8, 2, 16 },
		{ 9, 2, 16, { 0, 0x39 } },
		{ 10, 2, 16, { 3 } },
		{ 11, 2, 16, { 2, 1 } },
		{ 12, 2, 16 },
		{ 13, 1 },
		{ 14, 1 },
		{ 15, 1 },
		{ 16, 2, 8 },
		{ 17, 2, 8, { 0x40019000, 0x1000 } },
		{ 18, 2, 8, { 0x4001a000, 0x1000 } },
		{ 19, 2, 16 },
		{ 20, 2, 4, { 3568 } },
		{ 21, 1 },
		{ 25, 2, 8 },
		{ 26, 2, 8, { 0x4001b000, 0xd000 } },
		{ 27, 2 },
		{ 28, 2, 8, { 0x400dc400, 123904 } },
		{ 29, 1 },
		{ 30, 2, 8 },
		{ 31, 1 },
		{ 34, 2, 16, { 0x40900000, 0x770000, 0x47600000, 0x20000 } },
		{ 35, 0 },
		{ 63, 0 },
	};
	u8 *list = kunit_kzalloc(test, MTK_CCCI_RUNTIME_SIZE, GFP_KERNEL);
	const u8 *entry;
	int i, j, len;

	KUNIT_ASSERT_NOT_NULL(test, list);
	len = mtk_ccci_hs_answer(hs1_real(test), &hs_info, list, MTK_CCCI_RUNTIME_SIZE);
	/* 64 entries; 11 have 16 bytes of data, 9 have 8, and one has 4 */
	KUNIT_ASSERT_EQ(test, len, 64 * 8 + 11 * 16 + 9 * 8 + 4);
	for (i = 0; i < ARRAY_SIZE(want); i++) {
		entry = hs_entry(test, list, len, want[i].id);
		KUNIT_EXPECT_EQ_MSG(test, entry[1], want[i].support, "feature %u", want[i].id);
		KUNIT_EXPECT_EQ_MSG(test, get_unaligned_le32(entry + 4), want[i].len,
				    "feature %u", want[i].id);
		for (j = 0; j < want[i].len / 4; j++)
			KUNIT_EXPECT_EQ_MSG(test, get_unaligned_le32(entry + 8 + 4 * j),
					    want[i].words[j], "feature %u", want[i].id);
	}
}

static void hs_answer_refuses(struct kunit *test)
{
	u8 *list = kunit_kzalloc(test, MTK_CCCI_RUNTIME_SIZE, GFP_KERNEL);
	u8 *hs1 = hs1_real(test);

	KUNIT_ASSERT_NOT_NULL(test, list);
	KUNIT_EXPECT_EQ(test, mtk_ccci_hs_answer(hs1, &hs_info, list, 763), -ENOSPC);
	KUNIT_EXPECT_EQ(test, mtk_ccci_hs_answer(hs1, &hs_info, list, 764), 764);
	/* The modem insists on something that we do not have. */
	hs1[20 + 14] = 2;
	KUNIT_EXPECT_EQ(test, mtk_ccci_hs_answer(hs1, &hs_info, list, MTK_CCCI_RUNTIME_SIZE),
			-EOPNOTSUPP);
	/* A newer version of something optional: no; of something required: refuse. */
	hs1 = hs1_real(test);
	hs1[20 + 7] = 0x13;
	KUNIT_ASSERT_GT(test, mtk_ccci_hs_answer(hs1, &hs_info, list, MTK_CCCI_RUNTIME_SIZE), 0);
	KUNIT_EXPECT_EQ(test, hs_entry(test, list, MTK_CCCI_RUNTIME_SIZE, 7)[1], 1);
	hs1[20 + 7] = 0x12;
	KUNIT_EXPECT_EQ(test, mtk_ccci_hs_answer(hs1, &hs_info, list, MTK_CCCI_RUNTIME_SIZE),
			-EOPNOTSUPP);
}

static void hs_query(struct kunit *test)
{
	static const struct { u32 off, value; } want[] = {
		{ 0, 0 }, { 4, 172 }, { 8, 1 }, { 12, 0x5555FFFF },
		{ 16, 0x43434349 }, { 20, 0x1000 }, { 80, 0 },
		{ 84, 2 }, { 88, 0x4000e800 }, { 92, 0x800 }, { 96, 0x4000f000 }, { 100, 0x800 },
		{ 104, 0x40000000 }, { 108, 0x1070000 }, { 112, 0x46000000 }, { 116, 0x1620000 },
		{ 120, 0 }, { 164, 0 }, { 168, 0x43434349 },
	};
	u8 msg[MTK_CCCI_QUERY_LEN + 4];
	int i;

	memset(msg, 0xa5, sizeof(msg));
	mtk_ccci_hs_query(&hs_info, msg);
	for (i = 0; i < ARRAY_SIZE(want); i++)
		KUNIT_EXPECT_EQ_MSG(test, get_unaligned_le32(msg + want[i].off), want[i].value,
				    "offset %u", want[i].off);
	KUNIT_EXPECT_EQ(test, msg[MTK_CCCI_QUERY_LEN], 0xa5);
}

static void hs2_known(struct kunit *test)
{
	u8 msg[16] = {};

	KUNIT_EXPECT_TRUE(test, mtk_ccci_is_hs2(msg, 16));
	KUNIT_EXPECT_FALSE(test, mtk_ccci_is_hs2(msg, 15));
	KUNIT_EXPECT_FALSE(test, mtk_ccci_is_hs2(hs1_message(test), MTK_CCCI_HS1_LEN));
	msg[4] = 4;		/* another control message */
	KUNIT_EXPECT_FALSE(test, mtk_ccci_is_hs2(msg, 16));
	msg[4] = 0;
	msg[8] = 14;		/* another channel */
	KUNIT_EXPECT_FALSE(test, mtk_ccci_is_hs2(msg, 16));
}

/* A request with the given pieces; words are passed as strings of 4 bytes. */
static size_t rpc_request(u8 *req, u32 op, int count, const void **data, const u32 *lens)
{
	size_t off = 24;
	int i;

	memset(req, 0, 256);
	put_unaligned_le16(32, req + 8);
	put_unaligned_le32(1, req + 12);	/* the modem's buffer number */
	put_unaligned_le32(op, req + 16);
	put_unaligned_le32(count, req + 20);
	for (i = 0; i < count; i++) {
		put_unaligned_le32(lens[i], req + off);
		memcpy(req + off + 4, data[i], lens[i]);
		off += 4 + round_up(lens[i], 4);
	}
	put_unaligned_le32(off, req + 4);
	return off;
}

/* Two words come back; returns the second one. */
static int rpc_two_words(struct kunit *test, const u8 *reply, int len, u32 op, int result)
{
	KUNIT_EXPECT_EQ(test, len, 40);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 4), 40);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 12), 1);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 16), 0xffff0000 | op);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 20), 2);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 24), 4);
	KUNIT_EXPECT_EQ(test, (int)get_unaligned_le32(reply + 28), result);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 32), 4);
	return get_unaligned_le32(reply + 36);
}

static const struct mtk_ccci_board board = {
	.pins = { 37, 38, 40, 12, 47, 172, 173, 174, 46, 157, 156, 155 },
	.adc = 2,
};

static void rpc_sim_detect(struct kunit *test)
{
	static const int want[2][7] = { { 0, 10, 0, 0, 0, 0, 1 }, { 1, 10, 0, 0, 0, 0, 2 } };
	const char *names[2] = { "MD1_SIM1_HOT_PLUG_EINT", "MD1_SIM2_HOT_PLUG_EINT" };
	u8 req[256], reply[256];
	const void *data[3];
	u32 lens[3] = { 23, 4, 4 };
	__le32 type, zero = 0;
	int sim, i, len;

	for (sim = 0; sim < 2; sim++) {
		for (i = 0; i < 8; i++) {
			type = cpu_to_le32(i);
			data[0] = names[sim];
			data[1] = &zero;
			data[2] = &type;
			len = mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x4005, 3, data, lens),
						  reply, sizeof(reply));
			if (i < 7)
				KUNIT_EXPECT_EQ(test, rpc_two_words(test, reply, len, 0x4005, 0),
						want[sim][i]);
			else
				rpc_two_words(test, reply, len, 0x4005, -12);
		}
	}
	data[0] = "MD1_SIM3_HOT_PLUG_EINT";
	type = 0;
	len = mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x4005, 3, data, lens),
				  reply, sizeof(reply));
	rpc_two_words(test, reply, len, 0x4005, -11);
}

static void rpc_numbers(struct kunit *test)
{
	static const struct { u32 op; const char *name; int value; } want[] = {
		{ 0x4001, "TDD", -5 },
		{ 0x4002, "GPIO_FDD_Band_Support_Detection_1", 37 },
		{ 0x4002, "GPIO_FDD_Band_Support_Detection_4", 12 },
		{ 0x4002, "GPIO_FDD_Band_Support_Detection_5", -5 },
		{ 0x4002, "GPIO_SIM1_SCLK", 172 },
		{ 0x4002, "GPIO_SIM1_SRST", 173 },
		{ 0x4002, "GPIO_SIM1_SIO", 174 },
		{ 0x4002, "GPIO_SIM2_HOT_PLUG", 46 },
		{ 0x4002, "GPIO_SIM2_SCLK", 157 },
		{ 0x4002, "GPIO_SIM2_SRST", 156 },
		{ 0x4002, "GPIO_SIM2_SIO", 155 },
		{ 0x4002, "GPIO_SIM", -5 },
		{ 0x4003, "ADC_RFTMP", 2 },
	};
	u8 req[256], reply[256];
	const void *data[2];
	u32 lens[2];
	__le32 zero = 0;
	int i, len;

	for (i = 0; i < ARRAY_SIZE(want); i++) {
		data[0] = want[i].name;
		lens[0] = strlen(want[i].name);		/* no end marker */
		data[1] = &zero;
		lens[1] = 4;
		len = mtk_ccci_rpc_answer(&board, req, rpc_request(req, want[i].op, 2, data, lens),
					  reply, sizeof(reply));
		KUNIT_EXPECT_EQ_MSG(test, rpc_two_words(test, reply, len, want[i].op,
							want[i].value), want[i].value,
				    "%s", want[i].name);
	}
}

/* A device tree without the wiring: the modem gets a clear no. */
static void rpc_no_wiring(struct kunit *test)
{
	static const char * const names[] = {
		"GPIO_FDD_Band_Support_Detection_1", "GPIO_SIM1_HOT_PLUG", "GPIO_SIM2_SCLK",
	};
	struct mtk_ccci_board none;
	u8 req[256], reply[256];
	const void *data[2];
	u32 lens[2] = { 0, 4 };
	__le32 zero = 0;
	int i, len;

	memset(&none, 0xff, sizeof(none));
	data[1] = &zero;
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		data[0] = names[i];
		lens[0] = strlen(names[i]);
		len = mtk_ccci_rpc_answer(&none, req, rpc_request(req, 0x4002, 2, data, lens),
					  reply, sizeof(reply));
		KUNIT_EXPECT_EQ(test, rpc_two_words(test, reply, len, 0x4002, -5), -5);
	}
	len = mtk_ccci_rpc_answer(&none, req, rpc_request(req, 0x4003, 2, data, lens),
				  reply, sizeof(reply));
	KUNIT_EXPECT_EQ(test, rpc_two_words(test, reply, len, 0x4003, -5), -5);
}

static void rpc_unknown(struct kunit *test)
{
	u8 req[256], reply[256];

	KUNIT_EXPECT_EQ(test, mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x4777, 0, NULL, NULL),
						  reply, sizeof(reply)), 32);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 16), 0xffff4777);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 20), 1);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 28), 0xffffffff);
	/* too few pieces for a known one */
	rpc_two_words(test, reply,
		      mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x4005, 0, NULL, NULL),
					  reply, sizeof(reply)), 0x4005, -2);
}

/* A property of a node that the board does not have */
static void rpc_board_property(struct kunit *test)
{
	u8 req[256], reply[256], in[66] = { 1, 0, 'x' };
	const void *data[1] = { in };
	u32 len = sizeof(in);

	KUNIT_ASSERT_EQ(test, mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x400e, 1, data, &len),
						  reply, sizeof(reply)), 104);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 20), 2);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 24), 4);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 28), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 32), 68);
	KUNIT_EXPECT_NULL(test, memchr_inv(reply + 36, 0x0f, 68));
	KUNIT_EXPECT_EQ(test, mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x400e, 1, data, &len),
						  reply, 103), -ENOSPC);
}

/* A property of Android: how long its value is, and the value. All are empty. */
static void rpc_system_property(struct kunit *test)
{
	const void *data[1] = { "ro.vendor.x" };
	u8 req[256], reply[256];
	u32 len = 12;

	memset(reply, 0xa5, sizeof(reply));
	KUNIT_ASSERT_EQ(test, mtk_ccci_rpc_answer(&board, req, rpc_request(req, 0x400f, 1, data, &len),
						  reply, sizeof(reply)), 40);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 4), 40);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 20), 2);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 24), 4);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 28), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 32), 1);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(reply + 36), 0);
}

static void rpc_malformed(struct kunit *test)
{
	static const struct { u32 off, value; } wrong[] = {
		{ 20, 7 }, { 20, 3 }, { 20, 0xffffffff },	/* count of pieces */
		{ 24, 100 }, { 24, 0xffffffff }, { 24, 0xfffffffd },	/* length of one */
		{ 12, 3 },					/* buffer number */
	};
	const void *data[2] = { "GPIO_SIM1_SCLK", "abcd" };
	const u32 lens[2] = { 14, 4 };
	u8 req[256], reply[256];
	size_t len;
	int i;

	for (i = 0; i < ARRAY_SIZE(wrong); i++) {
		len = rpc_request(req, 0x4002, 2, data, lens);
		put_unaligned_le32(wrong[i].value, req + wrong[i].off);
		KUNIT_EXPECT_EQ_MSG(test, mtk_ccci_rpc_answer(&board, req, len, reply, sizeof(reply)),
				    -EBADMSG, "offset %u value 0x%x", wrong[i].off,
				    wrong[i].value);
	}
	for (i = 0; i < 24; i++)
		KUNIT_EXPECT_EQ(test, mtk_ccci_rpc_answer(&board, req, i, reply, sizeof(reply)),
				-EBADMSG);
	len = rpc_request(req, 0x4002, 2, data, lens);
	KUNIT_EXPECT_EQ(test, mtk_ccci_rpc_answer(&board, req, len, reply, 39), -ENOSPC);
}

#define DMA_BASE	0x923456780ULL	/* above 4 GiB */

static void dma_ring(struct kunit *test, struct mtk_ccci_dma_ring *ring, u32 count, u32 rx_size)
{
	void *desc = kunit_kcalloc(test, count, MTK_CCCI_DESC_LEN, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, desc);
	memset(desc, 0xff, count * MTK_CCCI_DESC_LEN);
	mtk_ccci_dma_ring_init(ring, desc, DMA_BASE, count, rx_size);
}

static u8 *dma_desc(struct mtk_ccci_dma_ring *ring, u32 i)
{
	return (u8 *)ring->desc + i * MTK_CCCI_DESC_LEN;
}

/* What the engine does with a descriptor when it has finished */
static void dma_finish(struct mtk_ccci_dma_ring *ring, u32 i, u16 len)
{
	put_unaligned_le16(len, dma_desc(ring, i) + 12);
	dma_desc(ring, i)[0] &= ~1;
}

static void dma_circle(struct kunit *test)
{
	static const u8 tx[2][16] = {
		{ 0x80, 0, 0x90, 0, 0x90, 0x67, 0x45, 0x23 },
		{ 0x80, 0, 0x90, 0, 0x80, 0x67, 0x45, 0x23 },
	};
	static const u8 rx[2][16] = {
		{ 0x80, 0, 0x00, 0x0e, 0x90, 0x67, 0x45, 0x23, [14] = 0x90 },
		{ 0x80, 0, 0x00, 0x0e, 0x80, 0x67, 0x45, 0x23, [14] = 0x90 },
	};
	struct mtk_ccci_dma_ring ring;

	dma_ring(test, &ring, 2, 0);
	KUNIT_EXPECT_MEMEQ(test, ring.desc, tx, sizeof(tx));
	dma_ring(test, &ring, 2, 3584);
	KUNIT_EXPECT_MEMEQ(test, ring.desc, rx, sizeof(rx));
}

static void dma_tx_format(struct kunit *test)
{
	static const u8 want[16] = {
		0x81, 0, 0x9a, 0x03, 0x90, 0x67, 0x45, 0x23,
		0xef, 0xcd, 0xab, 0x89, 0xdc, 0x05, 0, 0,
	};
	struct mtk_ccci_dma_ring ring;

	dma_ring(test, &ring, 4, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0xa89abcdefULL, 1500, 3), 0);
	KUNIT_EXPECT_MEMEQ(test, dma_desc(&ring, 0), want, sizeof(want));
	/* The upper bits of the last address must not stay behind. */
	dma_finish(&ring, 0, 1500);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_done(&ring), 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0x1000, 40, 0), 1);
	KUNIT_EXPECT_EQ(test, dma_desc(&ring, 1)[2], 0x90);
	KUNIT_EXPECT_EQ(test, dma_desc(&ring, 1)[3], 0);
}

static void dma_rx_format(struct kunit *test)
{
	static const u8 want[16] = {
		0x81, 0, 0x00, 0x0e, 0x90, 0x67, 0x45, 0x23,
		0xef, 0xcd, 0xab, 0x89, 0, 0, 0x9a, 0,
	};
	struct mtk_ccci_dma_ring ring;

	dma_ring(test, &ring, 4, 3584);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_put(&ring, 0xa89abcdefULL), 0);
	KUNIT_EXPECT_MEMEQ(test, dma_desc(&ring, 0), want, sizeof(want));
}

static void dma_tx_refuses(struct kunit *test)
{
	struct mtk_ccci_dma_ring ring;
	u8 before[4 * MTK_CCCI_DESC_LEN];

	dma_ring(test, &ring, 4, 0);
	memcpy(before, ring.desc, sizeof(before));
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0x1000, 0, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0x1000, 0x10000, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0x1000, 40, 32), -EINVAL);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, BIT_ULL(36), 40, 0), -EINVAL);
	KUNIT_EXPECT_MEMEQ(test, ring.desc, before, sizeof(before));
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_space(&ring), 3);
}

static void dma_full_and_empty(struct kunit *test)
{
	struct mtk_ccci_dma_ring ring;
	int i;

	dma_ring(test, &ring, 4, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_done(&ring), -EAGAIN);
	for (i = 0; i < 3; i++) {
		KUNIT_EXPECT_EQ(test, mtk_ccci_dma_space(&ring), 3 - i);
		KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0x1000, 40, 0), i);
	}
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_space(&ring), 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_tx_put(&ring, 0x1000, 40, 0), -ENOSPC);
	/* The free one stops the engine. */
	KUNIT_EXPECT_EQ(test, dma_desc(&ring, 3)[0] & 1, 0);
}

/* The engine finishes in order. One that is not done holds up those behind it. */
static void dma_not_ours_yet(struct kunit *test)
{
	struct mtk_ccci_dma_ring ring;
	u32 len = 99;

	dma_ring(test, &ring, 4, 3584);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), -EAGAIN);
	mtk_ccci_dma_rx_put(&ring, 0x1000);
	mtk_ccci_dma_rx_put(&ring, 0x2000);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), -EAGAIN);
	dma_finish(&ring, 1, 60);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), -EAGAIN);
	dma_finish(&ring, 0, 50);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), 0);
	KUNIT_EXPECT_EQ(test, len, 50);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), 1);
	KUNIT_EXPECT_EQ(test, len, 60);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), -EAGAIN);
}

static void dma_around_the_end(struct kunit *test)
{
	struct mtk_ccci_dma_ring ring;
	u32 len;
	int i;

	dma_ring(test, &ring, 4, 3584);
	mtk_ccci_dma_rx_put(&ring, 0x1000);
	for (i = 0; i < 11; i++) {
		KUNIT_ASSERT_EQ(test, mtk_ccci_dma_rx_put(&ring, 0x1000), (i + 1) % 4);
		KUNIT_EXPECT_EQ(test, get_unaligned_le16(dma_desc(&ring, (i + 1) % 4) + 12), 0);
		dma_finish(&ring, i % 4, 100 + i);
		KUNIT_ASSERT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), i % 4);
		KUNIT_EXPECT_EQ(test, len, 100 + i);
	}
}

/* The buffer comes back in any case, a wrong length as nothing. */
static void dma_rx_too_long(struct kunit *test)
{
	struct mtk_ccci_dma_ring ring;
	u32 len;

	dma_ring(test, &ring, 4, 3584);
	mtk_ccci_dma_rx_put(&ring, 0x1000);
	mtk_ccci_dma_rx_put(&ring, 0x2000);
	dma_finish(&ring, 0, 3585);
	put_unaligned_le16(0xffff, dma_desc(&ring, 0) + 2);
	dma_finish(&ring, 1, 3584);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), 0);
	KUNIT_EXPECT_EQ(test, len, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_dma_rx_take(&ring, &len), 1);
	KUNIT_EXPECT_EQ(test, len, 3584);
}

static void packet_check(struct kunit *test)
{
	u8 v4[24] = { 1, 0, 0, 0xe0, 0x45 }, v6[44] = { 1, 0, 0, 0x20, 0x60 };
	unsigned int link = 99;

	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v4, sizeof(v4), &link), ETH_P_IP);
	KUNIT_EXPECT_EQ(test, link, 0);
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v6, sizeof(v6), &link), ETH_P_IPV6);
	KUNIT_EXPECT_EQ(test, link, 0);

	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v4, 0, &link), -EBADMSG);
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v4, 3, &link), -EBADMSG);
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v4, 4, &link), -EBADMSG);
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v4, 23, &link), -EBADMSG);
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v6, 43, &link), -EBADMSG);
	v4[4] = 0x55;
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v4, sizeof(v4), &link), -EBADMSG);
	/* A link of its own, for example for picture messages */
	v6[3] = 0x21;
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v6, sizeof(v6), &link), ETH_P_IPV6);
	KUNIT_EXPECT_EQ(test, link, 1);
	v6[3] = 0xff;
	KUNIT_EXPECT_EQ(test, mtk_ccci_packet_check(v6, sizeof(v6), &link), ETH_P_IPV6);
	KUNIT_EXPECT_EQ(test, link, 31);
}

static struct kunit_case mtk_ccci_cases[] = {
	KUNIT_CASE(tags_v2),
	KUNIT_CASE(tags_v1),
	KUNIT_CASE(tags_missing_required),
	KUNIT_CASE(tags_out_of_bounds),
	KUNIT_CASE(tags_loop),
	KUNIT_CASE(tags_unterminated_name),
	KUNIT_CASE(tags_all_zero),
	KUNIT_CASE(tags_all_ones),
	KUNIT_CASE(tags_tiny),
	KUNIT_CASE(tag_get_errors),
	KUNIT_CASE(area_match),
	KUNIT_CASE(nc_modem_addr),
	KUNIT_CASE(rings_normal),
	KUNIT_CASE(rings_exception),
	KUNIT_CASE(rings_no_space),
	KUNIT_CASE(rings_clears_old_data),
	KUNIT_CASE(hs1_ok),
	KUNIT_CASE(hs1_bad),
	KUNIT_CASE(ring_read_two),
	KUNIT_CASE(ring_read_wraps),
	KUNIT_CASE(ring_read_damaged),
	KUNIT_CASE(ring_write_format),
	KUNIT_CASE(ring_write_wraps),
	KUNIT_CASE(ring_write_full),
	KUNIT_CASE(ring_write_long),
	KUNIT_CASE(hs_answer_real),
	KUNIT_CASE(hs_answer_refuses),
	KUNIT_CASE(hs_query),
	KUNIT_CASE(hs2_known),
	KUNIT_CASE(rpc_sim_detect),
	KUNIT_CASE(rpc_numbers),
	KUNIT_CASE(rpc_no_wiring),
	KUNIT_CASE(rpc_unknown),
	KUNIT_CASE(rpc_board_property),
	KUNIT_CASE(rpc_system_property),
	KUNIT_CASE(rpc_malformed),
	KUNIT_CASE(dma_circle),
	KUNIT_CASE(dma_tx_format),
	KUNIT_CASE(dma_rx_format),
	KUNIT_CASE(dma_tx_refuses),
	KUNIT_CASE(dma_full_and_empty),
	KUNIT_CASE(dma_not_ours_yet),
	KUNIT_CASE(dma_around_the_end),
	KUNIT_CASE(dma_rx_too_long),
	KUNIT_CASE(packet_check),
	{}
};

static struct kunit_suite mtk_ccci_suite = {
	.name = "mtk_ccci",
	.test_cases = mtk_ccci_cases,
};
kunit_test_suite(mtk_ccci_suite);

MODULE_DESCRIPTION("KUnit tests for the MediaTek CCCI modem driver");
MODULE_LICENSE("GPL");
