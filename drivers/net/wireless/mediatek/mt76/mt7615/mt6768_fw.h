/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * The Wi-Fi firmware file of MT6768: the regions one after another, then a
 * table with one entry each, then a trailer. Regions with FW_REGION_SHARED
 * run from the memory that the host shares with the chip and are copied there;
 * the others are sent by DMA.
 */
#ifndef __MT6768_FW_H
#define __MT6768_FW_H

#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/types.h>
#include <linux/unaligned.h>

#define MT6768_FW_MAX_REGIONS		8
#define MT6768_FW_TRAILER_SIZE		36
#define MT6768_FW_TRAILER_N_REGION	2
#define MT6768_FW_REGION_SIZE		40
#define MT6768_FW_REGION_ADDR		16
#define MT6768_FW_REGION_LEN		20
#define MT6768_FW_REGION_FLAGS		24
#define MT6768_FW_REGION_SHARED		BIT(7)
/* Where the chip's processor sees the shared memory */
#define MT6768_FW_SHARED_BASE		0xf0000000

struct mt6768_fw_region {
	const u8 *data;
	u32 len;
	u32 addr;	/* offset in the shared memory if @shared */
	u8 flags;
	bool shared;
};

/* Returns the number of regions, -EINVAL if the file does not add up. */
static inline int mt6768_fw_parse(const u8 *file, size_t size,
				  size_t shared_size,
				  struct mt6768_fw_region *regions,
				  unsigned int max)
{
	const u8 *entry, *data = file;
	size_t table, left;
	unsigned int i, n;

	if (size < MT6768_FW_TRAILER_SIZE)
		return -EINVAL;
	left = size - MT6768_FW_TRAILER_SIZE;
	n = file[left + MT6768_FW_TRAILER_N_REGION];
	table = n * MT6768_FW_REGION_SIZE;
	if (!n || n > max || table > left)
		return -EINVAL;
	left -= table;
	entry = file + left;

	for (i = 0; i < n; i++, entry += MT6768_FW_REGION_SIZE) {
		struct mt6768_fw_region *r = &regions[i];

		r->data = data;
		r->len = get_unaligned_le32(entry + MT6768_FW_REGION_LEN);
		r->addr = get_unaligned_le32(entry + MT6768_FW_REGION_ADDR);
		r->flags = entry[MT6768_FW_REGION_FLAGS];
		r->shared = r->flags & MT6768_FW_REGION_SHARED;
		if (r->len > left)
			return -EINVAL;
		left -= r->len;
		data += r->len;
		if (!r->shared)
			continue;

		if (r->addr < MT6768_FW_SHARED_BASE)
			return -EINVAL;
		r->addr -= MT6768_FW_SHARED_BASE;
		if (r->addr > shared_size || r->len > shared_size - r->addr)
			return -EINVAL;
	}
	return n;
}

#endif
