// SPDX-License-Identifier: GPL-2.0-only
/* The descriptors of the engine that moves mobile data, and its packets. */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/if_ether.h>
#include <linux/kernel.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/string.h>

#include <asm/barrier.h>

#include "mtk_ccci_dma.h"

#define DESC_ENGINE		BIT(0)	/* the engine owns it */
#define DESC_IRQ		BIT(7)

/* Addresses have 36 bits. The upper four of both are in one byte. */
#define DESC_ADDR_BITS		36
#define DESC_HIGH_DATA		GENMASK(3, 0)
#define DESC_HIGH_NEXT		GENMASK(7, 4)

struct mtk_ccci_desc {
	u8 flags;
	u8 unused;
	union {
		struct {
			u8 high;
			u8 link;
		} tx;
		__le16 rx_size;
	};
	__le32 next;
	__le32 data;
	__le16 len;
	union {
		__le16 tx_seq;
		struct {
			u8 high;
			u8 unused;
		} rx;
	};
};

static_assert(sizeof(struct mtk_ccci_desc) == MTK_CCCI_DESC_LEN);

static u8 *desc_high(const struct mtk_ccci_dma_ring *ring, struct mtk_ccci_desc *desc)
{
	return ring->rx_size ? &desc->rx.high : &desc->tx.high;
}

void mtk_ccci_dma_ring_init(struct mtk_ccci_dma_ring *ring, void *desc, dma_addr_t dma,
			    u32 count, u32 rx_size)
{
	u32 i;

	ring->desc = desc;
	ring->dma = dma;
	ring->count = count;
	ring->rx_size = rx_size;
	ring->put = 0;
	ring->done = 0;

	memset(desc, 0, count * sizeof(*ring->desc));
	for (i = 0; i < count; i++) {
		u64 next = dma + (i + 1) % count * sizeof(*ring->desc);

		ring->desc[i].flags = DESC_IRQ;
		ring->desc[i].next = cpu_to_le32(lower_32_bits(next));
		*desc_high(ring, &ring->desc[i]) = FIELD_PREP(DESC_HIGH_NEXT, next >> 32);
		if (rx_size)
			ring->desc[i].rx_size = cpu_to_le16(rx_size);
	}
}

/* One always stays free: there the engine stops, and full is not empty. */
u32 mtk_ccci_dma_space(const struct mtk_ccci_dma_ring *ring)
{
	return (READ_ONCE(ring->done) + ring->count - READ_ONCE(ring->put) - 1) % ring->count;
}

static int desc_put(struct mtk_ccci_dma_ring *ring, u64 addr, u16 len)
{
	struct mtk_ccci_desc *desc = &ring->desc[ring->put];
	u8 *high = desc_high(ring, desc);
	int i = ring->put;

	desc->data = cpu_to_le32(lower_32_bits(addr));
	*high = (*high & DESC_HIGH_NEXT) | FIELD_PREP(DESC_HIGH_DATA, addr >> 32);
	desc->len = cpu_to_le16(len);
	/* The engine may take it as soon as it owns it. */
	dma_wmb();
	WRITE_ONCE(desc->flags, DESC_IRQ | DESC_ENGINE);
	WRITE_ONCE(ring->put, (ring->put + 1) % ring->count);
	return i;
}

/* The engine gives them back in order. */
static int desc_take(struct mtk_ccci_dma_ring *ring, u32 *len)
{
	struct mtk_ccci_desc *desc = &ring->desc[ring->done];
	int i = ring->done;

	if (ring->done == READ_ONCE(ring->put) || READ_ONCE(desc->flags) & DESC_ENGINE)
		return -EAGAIN;
	/* The rest is only valid now. */
	dma_rmb();
	*len = le16_to_cpu(READ_ONCE(desc->len));
	WRITE_ONCE(ring->done, (ring->done + 1) % ring->count);
	return i;
}

int mtk_ccci_dma_tx_put(struct mtk_ccci_dma_ring *ring, dma_addr_t addr, size_t len,
			unsigned int link)
{
	if (!len || len > U16_MAX || link > MTK_CCCI_LINK_MAX || (u64)addr >> DESC_ADDR_BITS)
		return -EINVAL;
	if (!mtk_ccci_dma_space(ring))
		return -ENOSPC;
	ring->desc[ring->put].tx.link = link;
	return desc_put(ring, addr, len);
}

int mtk_ccci_dma_tx_done(struct mtk_ccci_dma_ring *ring)
{
	u32 len;

	return desc_take(ring, &len);
}

int mtk_ccci_dma_rx_put(struct mtk_ccci_dma_ring *ring, dma_addr_t addr)
{
	if ((u64)addr >> DESC_ADDR_BITS)
		return -EINVAL;
	if (!mtk_ccci_dma_space(ring))
		return -ENOSPC;
	return desc_put(ring, addr, 0);
}

/* A length that does not fit into the buffer counts as nothing received. */
int mtk_ccci_dma_rx_take(struct mtk_ccci_dma_ring *ring, u32 *len)
{
	int i = desc_take(ring, len);

	if (i >= 0 && *len > ring->rx_size)
		*len = 0;
	return i;
}

/* Returns the protocol of a received packet, for its place behind the header. */
int mtk_ccci_packet_check(const void *data, size_t len, unsigned int *link)
{
	const struct mtk_ccci_packet_hdr *hdr = data;
	const u8 *ip = data + sizeof(*hdr);

	if (len < sizeof(*hdr) + sizeof(struct iphdr))
		return -EBADMSG;
	*link = hdr->link & MTK_CCCI_LINK_MAX;
	if (ip[0] >> 4 == 4)
		return ETH_P_IP;
	if (ip[0] >> 4 == 6 && len >= sizeof(*hdr) + sizeof(struct ipv6hdr))
		return ETH_P_IPV6;
	return -EBADMSG;
}
