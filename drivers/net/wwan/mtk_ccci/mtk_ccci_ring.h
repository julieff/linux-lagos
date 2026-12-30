/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_RING_H
#define __MTK_CCCI_RING_H

#include <linux/types.h>

/* Every message starts with this. */
struct mtk_ccci_hdr {
	__le32 data0;
	__le32 len;		/* of the message; its kind in control messages */
	__le16 channel;
	__le16 seq;		/* bit 15 is not part of the number */
	__le32 extra;
};

#define MTK_CCCI_HDR_LEN	sizeof(struct mtk_ccci_hdr)
/* The longest message that either side sends */
#define MTK_CCCI_MSG_MAX	3584

struct mtk_ccci_ring {
	u8 *base;
	/* From our own table. What the shared memory says is not trusted. */
	u32 rx_len;
	u32 tx_len;
};

ssize_t mtk_ccci_ring_read(struct mtk_ccci_ring *ring, void *buf, size_t size);
void mtk_ccci_ring_damage(struct mtk_ccci_ring *ring);
int mtk_ccci_ring_write(struct mtk_ccci_ring *ring, const void *msg, size_t len);

#endif
