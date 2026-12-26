// SPDX-License-Identifier: GPL-2.0-only
/*
 * STP framing for MediaTek's built-in connectivity chips.
 *
 *   byte 0   1 | sequence (3 bits) | last sequence received (3 bits)
 *   byte 1   type (4 bits) | length bits 11..8
 *   byte 2   length bits 7..0
 *   byte 3   sum of the three bytes above
 *   payload, then its CRC16, low byte first
 *
 * A header with length 0 is a pure acknowledgement and has no CRC.
 *
 * Until it is told otherwise the chip uses plain frames, in which both numbers,
 * the header sum and the CRC are 0 and nothing is acknowledged.
 */

#include <linux/bits.h>
#include <linux/crc16.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/minmax.h>
#include <linux/string.h>

#include "mtk-consys-stp.h"

#define STP_SYNC	BIT(7)
#define STP_SEQ_MASK	(MTK_STP_SEQS - 1)

static u8 stp_in_flight(const struct mtk_stp *stp)
{
	return (stp->tx_seq - stp->tx_acked - 1) & STP_SEQ_MASK;
}

static void stp_header(struct mtk_stp *stp, u8 *hdr, u8 seq, u8 type,
		       size_t len)
{
	hdr[0] = STP_SYNC | seq << 3 | stp->rx_last;
	hdr[1] = type << 4 | len >> 8;
	hdr[2] = len;
	hdr[3] = hdr[0] + hdr[1] + hdr[2];
}

static void stp_send_ack(struct mtk_stp *stp)
{
	u8 hdr[MTK_STP_HDR_LEN];

	stp_header(stp, hdr, 0, 0, 0);
	stp->ops->xmit(stp->priv, hdr, sizeof(hdr));
}

void mtk_stp_reset(struct mtk_stp *stp)
{
	stp->tx_seq = 0;
	stp->tx_acked = STP_SEQ_MASK;
	stp->rx_last = STP_SEQ_MASK;
	stp->retries = 0;
	stp->rx_len = 0;
	stp->plain = false;
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_reset, "MTK_CONSYS");

void mtk_stp_reset_plain(struct mtk_stp *stp)
{
	mtk_stp_reset(stp);
	stp->plain = true;
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_reset_plain, "MTK_CONSYS");

void mtk_stp_init(struct mtk_stp *stp, const struct mtk_stp_ops *ops,
		  void *priv)
{
	stp->ops = ops;
	stp->priv = priv;
	mtk_stp_reset(stp);
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_init, "MTK_CONSYS");

bool mtk_stp_pending(const struct mtk_stp *stp)
{
	return stp_in_flight(stp);
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_pending, "MTK_CONSYS");

unsigned int mtk_stp_room(const struct mtk_stp *stp)
{
	return MTK_STP_WINDOW - stp_in_flight(stp);
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_room, "MTK_CONSYS");

static void stp_send_plain(struct mtk_stp *stp, u8 type, const u8 *data,
			   size_t len)
{
	u8 *frame = stp->tx_buf[0];

	frame[0] = STP_SYNC;
	frame[1] = type << 4 | len >> 8;
	frame[2] = len;
	frame[3] = 0;
	memcpy(frame + MTK_STP_HDR_LEN, data, len);
	memset(frame + MTK_STP_HDR_LEN + len, 0, MTK_STP_CRC_LEN);
	stp->ops->xmit(stp->priv, frame,
		       MTK_STP_HDR_LEN + len + MTK_STP_CRC_LEN);
}

int mtk_stp_send(struct mtk_stp *stp, u8 type, const u8 *data, size_t len)
{
	u8 seq = stp->tx_seq;
	u8 *frame = stp->tx_buf[seq];
	u16 crc;

	if (!len || len > MTK_STP_MAX_PAYLOAD)
		return -EMSGSIZE;
	if (stp->plain) {
		stp_send_plain(stp, type, data, len);
		return 0;
	}
	if (stp_in_flight(stp) >= MTK_STP_WINDOW)
		return -EAGAIN;

	stp_header(stp, frame, seq, type, len);
	memcpy(frame + MTK_STP_HDR_LEN, data, len);
	crc = crc16(0, data, len);
	frame[MTK_STP_HDR_LEN + len] = crc;
	frame[MTK_STP_HDR_LEN + len + 1] = crc >> 8;

	stp->tx_len[seq] = MTK_STP_HDR_LEN + len + MTK_STP_CRC_LEN;
	stp->tx_seq = (seq + 1) & STP_SEQ_MASK;
	stp->ops->xmit(stp->priv, frame, stp->tx_len[seq]);

	return 0;
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_send, "MTK_CONSYS");

int mtk_stp_timeout(struct mtk_stp *stp)
{
	u8 seq;

	if (!mtk_stp_pending(stp))
		return 0;
	if (stp->retries >= MTK_STP_RETRIES)
		return -EIO;
	stp->retries++;

	for (seq = (stp->tx_acked + 1) & STP_SEQ_MASK; seq != stp->tx_seq;
	     seq = (seq + 1) & STP_SEQ_MASK)
		stp->ops->xmit(stp->priv, stp->tx_buf[seq], stp->tx_len[seq]);

	return 0;
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_timeout, "MTK_CONSYS");

static void stp_handle_ack(struct mtk_stp *stp, u8 ack)
{
	u8 newly = (ack - stp->tx_acked) & STP_SEQ_MASK;

	/* Ignore repeats and numbers that were never sent. */
	if (!newly || newly > stp_in_flight(stp))
		return;
	stp->tx_acked = ack;
	stp->retries = 0;
}

static bool stp_header_ok(const struct mtk_stp *stp)
{
	const u8 *hdr = stp->rx_buf;

	if (((hdr[1] & 0xf) << 8 | hdr[2]) > MTK_STP_MAX_PAYLOAD)
		return false;
	if (stp->plain)
		return hdr[0] == STP_SYNC;
	return (hdr[0] & STP_SYNC) &&
	       hdr[3] == (u8)(hdr[0] + hdr[1] + hdr[2]);
}

static void stp_handle_frame(struct mtk_stp *stp, size_t len)
{
	const u8 *data = stp->rx_buf + MTK_STP_HDR_LEN;
	u8 seq = (stp->rx_buf[0] >> 3) & STP_SEQ_MASK;

	if (stp->plain) {
		stp->ops->recv(stp->priv, stp->rx_buf[1] >> 4, data, len);
		return;
	}

	/* A damaged frame gets no answer: the chip sends it again. */
	if (crc16(0, data, len) != (data[len] | data[len + 1] << 8))
		return;

	stp_handle_ack(stp, stp->rx_buf[0] & STP_SEQ_MASK);

	if (seq != ((stp->rx_last + 1) & STP_SEQ_MASK)) {
		stp_send_ack(stp);
		return;
	}

	stp->rx_last = seq;
	stp_send_ack(stp);
	stp->ops->recv(stp->priv, stp->rx_buf[1] >> 4, data, len);
}

void mtk_stp_rx(struct mtk_stp *stp, const u8 *data, size_t count)
{
	while (count) {
		size_t want = MTK_STP_HDR_LEN, len = 0, n;

		if (stp->rx_len >= MTK_STP_HDR_LEN) {
			len = (stp->rx_buf[1] & 0xf) << 8 | stp->rx_buf[2];
			want += len + MTK_STP_CRC_LEN;
		}

		n = min(count, want - stp->rx_len);
		memcpy(stp->rx_buf + stp->rx_len, data, n);
		stp->rx_len += n;
		data += n;
		count -= n;
		if (stp->rx_len < want)
			return;

		if (len) {
			stp->rx_len = 0;
			stp_handle_frame(stp, len);
		} else if (!stp_header_ok(stp)) {
			/* Not a header: look for one a byte further on. */
			stp->rx_len--;
			memmove(stp->rx_buf, stp->rx_buf + 1, stp->rx_len);
		} else if (!((stp->rx_buf[1] & 0xf) | stp->rx_buf[2])) {
			stp->rx_len = 0;
			if (!stp->plain)
				stp_handle_ack(stp, stp->rx_buf[0] &
						    STP_SEQ_MASK);
		}
	}
}
EXPORT_SYMBOL_NS_GPL(mtk_stp_rx, "MTK_CONSYS");
