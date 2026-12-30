/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_DMA_H
#define __MTK_CCCI_DMA_H

#include <linux/types.h>

#define MTK_CCCI_DESC_LEN	16
#define MTK_CCCI_LINK_MAX	31

/* In front of every packet from the modem */
struct mtk_ccci_packet_hdr {
	__le16 count;
	u8 flow;
	u8 link;	/* low five bits; above them the kind of network */
};

#define MTK_CCCI_PACKET_HDR	sizeof(struct mtk_ccci_packet_hdr)

struct mtk_ccci_desc;

/* Descriptors that point to each other in a circle. The engine goes along them
 * and stops at the first one that it does not own.
 */
struct mtk_ccci_dma_ring {
	struct mtk_ccci_desc *desc;
	dma_addr_t dma;
	u32 count;
	u32 rx_size;	/* of each buffer; 0 for sending */
	u32 put;	/* the next one for the engine */
	u32 done;	/* the next one that comes back */
};

void mtk_ccci_dma_ring_init(struct mtk_ccci_dma_ring *ring, void *desc, dma_addr_t dma,
			    u32 count, u32 rx_size);
u32 mtk_ccci_dma_space(const struct mtk_ccci_dma_ring *ring);

/* These return the number of the descriptor or an error. */
int mtk_ccci_dma_tx_put(struct mtk_ccci_dma_ring *ring, dma_addr_t addr, size_t len,
			unsigned int link);
int mtk_ccci_dma_tx_done(struct mtk_ccci_dma_ring *ring);
int mtk_ccci_dma_rx_put(struct mtk_ccci_dma_ring *ring, dma_addr_t addr);
int mtk_ccci_dma_rx_take(struct mtk_ccci_dma_ring *ring, u32 *len);

int mtk_ccci_packet_check(const void *data, size_t len, unsigned int *link);

#endif
