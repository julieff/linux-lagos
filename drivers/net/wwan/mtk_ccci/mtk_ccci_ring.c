// SPDX-License-Identifier: GPL-2.0-only
/*
 * Message rings in the shared memory. Each queue has one per direction, with
 * one writer and one reader. The modem can write everything here at any time:
 * check each value once it has been read, and never read it twice.
 */

#include <linux/align.h>
#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <asm/barrier.h>
#include <asm/byteorder.h>

#include "mtk_ccci_ring.h"

#define RING_RX_READ		8
#define RING_RX_WRITE		12
#define RING_TX_READ		20
#define RING_TX_WRITE		24
#define RING_DATA		32

/* A packet: marker, length, message padded to 8 bytes, end marker twice */
#define PACKET_HEAD		0xAABBAABB
#define PACKET_TAIL		0xCCDDEEFF
#define PACKET_FRAME		16
#define PACKET_ALIGN		8

static u32 get_pos(struct mtk_ccci_ring *ring, u32 off)
{
	return le32_to_cpu(READ_ONCE(*(__le32 *)(ring->base + off)));
}

static void set_pos(struct mtk_ccci_ring *ring, u32 off, u32 pos)
{
	WRITE_ONCE(*(__le32 *)(ring->base + off), cpu_to_le32(pos));
}

static bool pos_ok(u32 pos, u32 len)
{
	return pos < len && IS_ALIGNED(pos, PACKET_ALIGN);
}

static u32 advance(u32 pos, u32 count, u32 len)
{
	pos += count;
	return pos >= len ? pos - len : pos;
}

static void copy_out(void *dst, const u8 *data, u32 len, u32 pos, u32 count)
{
	u32 first = min(count, len - pos);

	memcpy(dst, data + pos, first);
	memcpy(dst + first, data, count - first);
}

static void copy_in(u8 *data, u32 len, u32 pos, const void *src, u32 count)
{
	u32 first = min(count, len - pos);

	memcpy(data + pos, src, first);
	memcpy(data, src + first, count - first);
}

/* For a test: the modem says that it has written to a place that cannot be. */
void mtk_ccci_ring_damage(struct mtk_ccci_ring *ring)
{
	set_pos(ring, RING_RX_WRITE, 4);
}

/*
 * Take the next message. Returns its length, -ENODATA if there is none,
 * -EMSGSIZE if it does not fit into @buf, or -EBADMSG if the ring is damaged.
 * After an error the ring is as before, so another try fails the same way.
 */
ssize_t mtk_ccci_ring_read(struct mtk_ccci_ring *ring, void *buf, size_t size)
{
	const u8 *data = ring->base + RING_DATA;
	u32 read = get_pos(ring, RING_RX_READ);
	u32 write = get_pos(ring, RING_RX_WRITE);
	u32 len = ring->rx_len;
	u32 avail, msg, padded;
	__le32 mark[2];

	if (!pos_ok(read, len) || !pos_ok(write, len))
		return -EBADMSG;
	if (read == write)
		return -ENODATA;
	/* The position first, then the data that it covers. */
	dma_rmb();

	avail = write > read ? write - read : write + len - read;
	if (avail < PACKET_FRAME + MTK_CCCI_HDR_LEN)
		return -EBADMSG;
	copy_out(mark, data, len, read, sizeof(mark));
	msg = le32_to_cpu(mark[1]);
	if (mark[0] != cpu_to_le32(PACKET_HEAD) || msg < MTK_CCCI_HDR_LEN ||
	    msg > avail - PACKET_FRAME)
		return -EBADMSG;
	padded = ALIGN(msg, PACKET_ALIGN);
	if (padded > avail - PACKET_FRAME)
		return -EBADMSG;
	copy_out(mark, data, len, advance(read, 8 + padded, len), sizeof(mark));
	if (mark[0] != cpu_to_le32(PACKET_TAIL) || mark[1] != cpu_to_le32(PACKET_TAIL))
		return -EBADMSG;
	if (msg > size)
		return -EMSGSIZE;

	copy_out(buf, data, len, advance(read, 8, len), msg);
	/* The modem may use the space as soon as the position has moved. */
	dma_mb();
	set_pos(ring, RING_RX_READ, advance(read, PACKET_FRAME + padded, len));
	return msg;
}

/*
 * Add a message. Returns -EAGAIN if there is no room now, -EMSGSIZE if the
 * message can never fit, or -EBADMSG if our own position is damaged.
 */
int mtk_ccci_ring_write(struct mtk_ccci_ring *ring, const void *msg, size_t len)
{
	u8 *data = ring->base + RING_DATA + ring->rx_len;
	u32 read = get_pos(ring, RING_TX_READ);
	u32 write = get_pos(ring, RING_TX_WRITE);
	u32 size = ring->tx_len;
	u32 used, padded;
	__le32 mark[2];

	if (len < MTK_CCCI_HDR_LEN)
		return -EINVAL;
	/* A full ring would look like an empty one. */
	if (len > size || ALIGN(len, PACKET_ALIGN) + PACKET_FRAME >= size)
		return -EMSGSIZE;
	if (!pos_ok(write, size))
		return -EBADMSG;
	/* The modem moves its position in several steps. Wait for the last one. */
	if (!pos_ok(read, size))
		return -EAGAIN;
	padded = ALIGN(len, PACKET_ALIGN);
	used = write >= read ? write - read : write + size - read;
	if (padded + PACKET_FRAME >= size - used)
		return -EAGAIN;
	/* The modem has to be done with the space before it is written to. */
	dma_mb();

	mark[0] = cpu_to_le32(PACKET_HEAD);
	mark[1] = cpu_to_le32(len);
	copy_in(data, size, write, mark, sizeof(mark));
	copy_in(data, size, advance(write, 8, size), msg, len);
	mark[0] = cpu_to_le32(PACKET_TAIL);
	mark[1] = cpu_to_le32(PACKET_TAIL);
	copy_in(data, size, advance(write, 8 + padded, size), mark, sizeof(mark));

	/* The data first, then the position that covers it. */
	dma_wmb();
	set_pos(ring, RING_TX_WRITE, advance(write, PACKET_FRAME + padded, size));
	return 0;
}
