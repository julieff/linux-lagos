// SPDX-License-Identifier: GPL-2.0-only
/* KUnit tests for the MediaTek CCCI modem driver. */

#include <kunit/test.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "mtk_ccci_layout.h"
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
	{}
};

static struct kunit_suite mtk_ccci_suite = {
	.name = "mtk_ccci",
	.test_cases = mtk_ccci_cases,
};
kunit_test_suite(mtk_ccci_suite);

MODULE_DESCRIPTION("KUnit tests for the MediaTek CCCI modem driver");
MODULE_LICENSE("GPL");
