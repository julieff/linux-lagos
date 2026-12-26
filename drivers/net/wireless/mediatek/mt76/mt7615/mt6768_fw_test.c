// SPDX-License-Identifier: BSD-3-Clause-Clear
/* Tests of the firmware file parser, on files made up here */

#include <kunit/test.h>
#include <linux/module.h>
#include "mt6768_fw.h"

#define SHARED_SIZE	0x200000

struct fw_file {
	u8 data[1024];
	size_t size;
};

struct fw_entry {
	u32 addr, len;
	u8 flags;
};

/* @body bytes of regions, the table, the trailer; byte i of the body is i */
static void fw_build(struct fw_file *f, size_t body,
		     const struct fw_entry *e, int n)
{
	u8 *p = f->data;
	int i;

	memset(f, 0, sizeof(*f));
	for (i = 0; i < body; i++)
		*p++ = i;
	for (i = 0; i < n; i++, p += MT6768_FW_REGION_SIZE) {
		put_unaligned_le32(e[i].addr, p + MT6768_FW_REGION_ADDR);
		put_unaligned_le32(e[i].len, p + MT6768_FW_REGION_LEN);
		p[MT6768_FW_REGION_FLAGS] = e[i].flags;
	}
	p[MT6768_FW_TRAILER_N_REGION] = n;
	f->size = p + MT6768_FW_TRAILER_SIZE - f->data;
}

static struct fw_file *fw_alloc(struct kunit *test)
{
	struct fw_file *f = kunit_kzalloc(test, sizeof(*f), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, f);
	return f;
}

static int fw_parse(const struct fw_file *f, struct mt6768_fw_region *r)
{
	return mt6768_fw_parse(f->data, f->size, SHARED_SIZE, r,
			       MT6768_FW_MAX_REGIONS);
}

static void fw_five_regions(struct kunit *test)
{
	static const struct fw_entry e[] = {
		{ 0x00118000, 10, 0x21 }, { 0x00209400, 20, 0x01 },
		{ 0xf0177000, 30, 0x81 }, { 0xf01fe000, 40, 0x80 },
		{ 0x0012c800, 50, 0x00 },
	};
	static const u32 addr[] = {
		0x00118000, 0x00209400, 0x177000, 0x1fe000, 0x0012c800,
	};
	struct mt6768_fw_region r[MT6768_FW_MAX_REGIONS];
	struct fw_file *f = fw_alloc(test);
	const u8 *data = f->data;
	int i;

	fw_build(f, 150, e, 5);
	KUNIT_ASSERT_EQ(test, fw_parse(f, r), 5);
	for (i = 0; i < 5; i++) {
		KUNIT_EXPECT_PTR_EQ(test, r[i].data, data);
		KUNIT_EXPECT_EQ(test, r[i].len, e[i].len);
		KUNIT_EXPECT_EQ(test, r[i].addr, addr[i]);
		KUNIT_EXPECT_EQ(test, r[i].flags, e[i].flags);
		KUNIT_EXPECT_EQ(test, r[i].shared, i == 2 || i == 3);
		data += e[i].len;
	}
}

static void fw_too_short(struct kunit *test)
{
	struct mt6768_fw_region r[MT6768_FW_MAX_REGIONS];
	struct fw_file *f = fw_alloc(test);

	f->size = 0;
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
	f->size = MT6768_FW_TRAILER_SIZE - 1;
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
	/* A trailer that announces nothing */
	f->size = MT6768_FW_TRAILER_SIZE;
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
}

static void fw_too_many_regions(struct kunit *test)
{
	static const struct fw_entry e[MT6768_FW_MAX_REGIONS + 1] = {};
	struct mt6768_fw_region r[MT6768_FW_MAX_REGIONS];
	struct fw_file *f = fw_alloc(test);

	fw_build(f, 0, e, MT6768_FW_MAX_REGIONS);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), MT6768_FW_MAX_REGIONS);
	fw_build(f, 0, e, MT6768_FW_MAX_REGIONS + 1);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
	/* More table than file */
	fw_build(f, 0, e, 1);
	f->data[f->size - MT6768_FW_TRAILER_SIZE +
		MT6768_FW_TRAILER_N_REGION] = 2;
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
}

static void fw_region_past_file(struct kunit *test)
{
	struct fw_entry e[] = { { 0x1000, 60, 0 }, { 0x2000, 40, 0 } };
	struct mt6768_fw_region r[MT6768_FW_MAX_REGIONS];
	struct fw_file *f = fw_alloc(test);

	fw_build(f, 100, e, 2);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), 2);
	e[1].len = 41;
	fw_build(f, 100, e, 2);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
	/* 60 + this is 40 in 32 bits */
	e[1].len = 0xffffffec;
	fw_build(f, 100, e, 2);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
}

static void fw_shared_outside(struct kunit *test)
{
	struct fw_entry e = { 0xf0000000 + SHARED_SIZE - 16, 16, 0x80 };
	struct mt6768_fw_region r[MT6768_FW_MAX_REGIONS];
	struct fw_file *f = fw_alloc(test);

	fw_build(f, 32, &e, 1);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), 1);
	e.addr++;
	fw_build(f, 32, &e, 1);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
	e.addr = 0xefffffff;
	fw_build(f, 32, &e, 1);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
	e.addr = 0xffffffff;
	fw_build(f, 32, &e, 1);
	KUNIT_EXPECT_EQ(test, fw_parse(f, r), -EINVAL);
}

static struct kunit_case mt6768_fw_cases[] = {
	KUNIT_CASE(fw_five_regions),
	KUNIT_CASE(fw_too_short),
	KUNIT_CASE(fw_too_many_regions),
	KUNIT_CASE(fw_region_past_file),
	KUNIT_CASE(fw_shared_outside),
	{}
};

static struct kunit_suite mt6768_fw_suite = {
	.name = "mt6768-wmac-fw",
	.test_cases = mt6768_fw_cases,
};

kunit_test_suite(mt6768_fw_suite);

MODULE_DESCRIPTION("KUnit tests for the MT6768 Wi-Fi driver");
MODULE_LICENSE("Dual BSD/GPL");
