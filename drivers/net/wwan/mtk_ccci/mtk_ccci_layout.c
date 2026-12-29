// SPDX-License-Identifier: GPL-2.0-only
/* Where things are in the memory shared with the modem. Touches no hardware. */

#include <linux/errno.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "mtk_ccci_layout.h"

#define MTK_CCCI_MODEM_SHARED	0x40000000

/* A ring: marker twice, read, write and length of each direction, data, marker twice */
#define RING_HEAD		0xEE0000EE
#define RING_TAIL		0xFF0000FF
#define RING_RX_LENGTH		16
#define RING_TX_LENGTH		28
#define RING_FRAME		40

/* A message: two data words, channel and sequence number, one more word */
#define MSG_DATA1		4
#define MSG_CHANNEL		8
#define MSG_RESERVED		12
#define MSG_HEADER		16
#define HS1_RESERVED		0x5555FFFF
/* Handshake 1 adds a list of 64 features between two markers. */
#define HS1_HEAD		MSG_HEADER
#define HS1_TAIL		(MSG_HEADER + 4 + 64)
#define HS1_MARKER		0x49434343

/*
 * The bootloader names its reservations "mblock-<number>-<name>". The number
 * depends on what else it has reserved.
 */
int mtk_ccci_area_match(const char *node_name)
{
	static const char * const names[MTK_CCCI_AREAS] = {
		[MTK_CCCI_TAGS] = "-ccci_tag_mem",
		[MTK_CCCI_IMAGE] = "-md_mem_usage",
		[MTK_CCCI_NC] = "-ap_md_nc_smem",
		[MTK_CCCI_C] = "-ap_md_c_smem",
	};
	size_t len = strlen(node_name);
	int i;

	for (i = 0; i < MTK_CCCI_AREAS; i++)
		if (len >= strlen(names[i]) &&
		    !strcmp(node_name + len - strlen(names[i]), names[i]))
			return i;
	return -ENOENT;
}

/* The modem sees the 32 MiB around the area at a fixed address. */
u32 mtk_ccci_nc_modem_addr(phys_addr_t nc_base, u32 offset)
{
	return MTK_CCCI_MODEM_SHARED + (nc_base & (SZ_32M - 1)) + offset;
}

const struct mtk_ccci_ring_size mtk_ccci_rings[MTK_CCCI_QUEUES] = {
	{ 80 * SZ_1K, 128 * SZ_1K },
	{ 80 * SZ_1K, 40 * SZ_1K },
	{ 40 * SZ_1K, 8 * SZ_1K },
	{ 80 * SZ_1K, 40 * SZ_1K },
	{ 20 * SZ_1K, 20 * SZ_1K },
	{ 20 * SZ_1K, 20 * SZ_1K },
	{ 64 * SZ_1K, 64 * SZ_1K },
};

/* Used once the modem has crashed */
const struct mtk_ccci_ring_size mtk_ccci_exp_rings[MTK_CCCI_QUEUES] = {
	[0] = { 12 * SZ_1K, 12 * SZ_1K },
	[1] = { 32 * SZ_1K, 32 * SZ_1K },
	[2] = { 8 * SZ_1K, 8 * SZ_1K },
	[6] = { 8 * SZ_1K, 8 * SZ_1K },
};

/* The modem knows the sizes, too: both sides compute the same offsets. */
int mtk_ccci_rings_init(void *region, size_t size,
			const struct mtk_ccci_ring_size *sizes, u32 *offs)
{
	size_t len, off = 0;
	u8 *ring;
	int i;

	for (i = 0; i < MTK_CCCI_QUEUES; i++)
		off += RING_FRAME + sizes[i].rx + sizes[i].tx;
	if (off > size)
		return -ENOSPC;

	memset(region, 0, size);
	for (i = 0, off = 0; i < MTK_CCCI_QUEUES; i++, off += len) {
		len = RING_FRAME + sizes[i].rx + sizes[i].tx;
		ring = region + off;
		offs[i] = off;
		put_unaligned_le32(RING_HEAD, ring);
		put_unaligned_le32(RING_HEAD, ring + 4);
		put_unaligned_le32(sizes[i].rx, ring + RING_RX_LENGTH);
		put_unaligned_le32(sizes[i].tx, ring + RING_TX_LENGTH);
		put_unaligned_le32(RING_TAIL, ring + len - 8);
		put_unaligned_le32(RING_TAIL, ring + len - 4);
	}
	return 0;
}

/* Is this the first message of a modem that has started? */
int mtk_ccci_check_hs1(const void *msg, size_t len)
{
	if (len != MTK_CCCI_HS1_LEN ||
	    get_unaligned_le32(msg + MSG_DATA1) ||
	    get_unaligned_le16(msg + MSG_CHANNEL) ||
	    get_unaligned_le32(msg + MSG_RESERVED) != HS1_RESERVED ||
	    get_unaligned_le32(msg + HS1_HEAD) != HS1_MARKER ||
	    get_unaligned_le32(msg + HS1_TAIL) != HS1_MARKER)
		return -EBADMSG;
	return 0;
}
