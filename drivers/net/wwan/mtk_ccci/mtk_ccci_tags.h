/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_TAGS_H
#define __MTK_CCCI_TAGS_H

#include <linux/types.h>

/* The list of named values that the bootloader leaves in memory. */
struct mtk_ccci_tags {
	const u8 *base;
	size_t size;
	int version;
	int count;
};

int mtk_ccci_tags_init(struct mtk_ccci_tags *tags, const void *base, size_t size);
int mtk_ccci_tag_get(const struct mtk_ccci_tags *tags, const char *name,
		     size_t min_len, const void **data, size_t *len);
const char *mtk_ccci_tag_name(const struct mtk_ccci_tags *tags, int n, size_t *len);

#endif
