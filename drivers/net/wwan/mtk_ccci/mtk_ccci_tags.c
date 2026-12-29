// SPDX-License-Identifier: GPL-2.0-only
/*
 * The bootloader (LK) loads the modem and leaves a list of named values about
 * it in reserved memory. Nothing says where the list ends or in which of two
 * formats it is, so every field is checked before it is used.
 *
 * An entry is a name, 64 bytes long in format 2 and 16 in format 1, and three
 * little-endian words: the offset and the size of the value, and the offset of
 * the next entry. Offsets count from the start of the memory.
 */

#include <linux/ctype.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "mtk_ccci_tags.h"

#define MTK_CCCI_MAX_TAGS	64

struct mtk_ccci_tag {
	const char *name;
	u32 data;
	u32 len;
	u32 next;
};

static size_t name_len(int version)
{
	return version == 2 ? 64 : 16;
}

/* 1: *tag is filled in; 0: the list ends here; -EINVAL: not a sound entry */
static int read_tag(const struct mtk_ccci_tags *tags, u32 off, struct mtk_ccci_tag *tag)
{
	size_t names = name_len(tags->version), i;
	size_t entry = names + 3 * sizeof(u32);
	const u8 *p;

	if (tags->size < entry || off > tags->size - entry)
		return -EINVAL;
	p = tags->base + off;
	if (!p[0])
		return 0;
	for (i = 0; i < names && p[i]; i++)
		if (!isascii(p[i]) || !isprint(p[i]))
			return -EINVAL;
	if (i == names)
		return -EINVAL;

	tag->name = p;
	tag->data = get_unaligned_le32(p + names);
	tag->len = get_unaligned_le32(p + names + 4);
	tag->next = get_unaligned_le32(p + names + 8);
	if (tag->data > tags->size || tag->len > tags->size - tag->data)
		return -EINVAL;
	if (tag->next && tag->next <= off)
		return -EINVAL;
	return 1;
}

static int count_tags(const struct mtk_ccci_tags *tags)
{
	struct mtk_ccci_tag tag;
	u32 off = 0;
	int n, ret;

	for (n = 0; n < MTK_CCCI_MAX_TAGS; n++) {
		ret = read_tag(tags, off, &tag);
		if (ret < 0)
			return ret;
		if (!ret)
			return n;
		if (!tag.next)
			return n + 1;
		off = tag.next;
	}
	return -EINVAL;
}

/* The list has been checked by mtk_ccci_tags_init(). */
static bool nth_tag(const struct mtk_ccci_tags *tags, int n, struct mtk_ccci_tag *tag)
{
	u32 off = 0;

	if (n < 0 || n >= tags->count)
		return false;
	for (;;) {
		if (read_tag(tags, off, tag) != 1)
			return false;
		if (!n--)
			return true;
		off = tag->next;
	}
}

int mtk_ccci_tag_get(const struct mtk_ccci_tags *tags, const char *name,
		     size_t min_len, const void **data, size_t *len)
{
	struct mtk_ccci_tag tag;
	int n;

	for (n = 0; nth_tag(tags, n, &tag); n++) {
		if (strcmp(tag.name, name))
			continue;
		if (tag.len < min_len)
			return -EMSGSIZE;
		*data = tags->base + tag.data;
		*len = tag.len;
		return 0;
	}
	return -ENOENT;
}

const char *mtk_ccci_tag_name(const struct mtk_ccci_tags *tags, int n, size_t *len)
{
	struct mtk_ccci_tag tag;

	if (!nth_tag(tags, n, &tag))
		return NULL;
	*len = tag.len;
	return tag.name;
}

int mtk_ccci_tags_init(struct mtk_ccci_tags *tags, const void *base, size_t size)
{
	static const char * const required[] = { "hdr_count", "hdr_tbl_inf", "md1_chk" };
	const void *data;
	size_t len;
	int i;

	tags->base = base;
	tags->size = size;
	for (tags->version = 2; tags->version > 0; tags->version--) {
		tags->count = count_tags(tags);
		if (tags->count < 0)
			continue;
		for (i = 0; i < ARRAY_SIZE(required); i++)
			if (mtk_ccci_tag_get(tags, required[i], 0, &data, &len))
				break;
		if (i == ARRAY_SIZE(required))
			return 0;
	}
	tags->count = 0;
	return -EINVAL;
}
