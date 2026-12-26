/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * STP: the framing MediaTek's connectivity chips use on their serial link.
 *
 * Every frame carries a sequence number, the last sequence number received
 * from the other side and checksums; frames that are not acknowledged in
 * time are sent again.
 */
#ifndef __MTK_CONSYS_STP_H
#define __MTK_CONSYS_STP_H

#include <linux/types.h>

#define MTK_STP_WINDOW		7
#define MTK_STP_TIMEOUT_MS	180
#define MTK_STP_RETRIES		10
#define MTK_STP_MAX_PAYLOAD	2048
#define MTK_STP_HDR_LEN		4
#define MTK_STP_CRC_LEN		2
#define MTK_STP_SEQS		8
#define MTK_STP_MAX_FRAME	(MTK_STP_HDR_LEN + MTK_STP_MAX_PAYLOAD + \
				 MTK_STP_CRC_LEN)

enum mtk_stp_type {
	MTK_STP_BT = 0,
	MTK_STP_WMT = 4,
};

struct mtk_stp_ops {
	/* Queue bytes for the link. */
	void (*xmit)(void *priv, const u8 *data, size_t len);
	/* A payload arrived, in order and exactly once. */
	void (*recv)(void *priv, u8 type, const u8 *data, size_t len);
};

/* The caller serialises all calls; ops run inside them. */
struct mtk_stp {
	const struct mtk_stp_ops *ops;
	void *priv;
	bool plain;

	u8 tx_seq;	/* number of the next new frame */
	u8 tx_acked;	/* last of our frames the chip acknowledged */
	u8 rx_last;	/* last frame received in order */
	unsigned int retries;
	size_t tx_len[MTK_STP_SEQS];
	u8 tx_buf[MTK_STP_SEQS][MTK_STP_MAX_FRAME];

	size_t rx_len;
	u8 rx_buf[MTK_STP_MAX_FRAME];
};

void mtk_stp_init(struct mtk_stp *stp, const struct mtk_stp_ops *ops,
		  void *priv);
/* Forget all sent and half-received frames and start counting afresh. */
void mtk_stp_reset(struct mtk_stp *stp);
/*
 * The same, but use the plain framing the chip starts with: no sequence
 * numbers, checksums or acknowledgements.
 */
void mtk_stp_reset_plain(struct mtk_stp *stp);
/* Returns -EAGAIN while the window is full, -EMSGSIZE for a bad length. */
int mtk_stp_send(struct mtk_stp *stp, u8 type, const u8 *data, size_t len);
void mtk_stp_rx(struct mtk_stp *stp, const u8 *data, size_t len);
/* No acknowledgement for MTK_STP_TIMEOUT_MS: send again, -EIO to give up. */
int mtk_stp_timeout(struct mtk_stp *stp);
bool mtk_stp_pending(const struct mtk_stp *stp);
/* How many frames may be sent before the next acknowledgement */
unsigned int mtk_stp_room(const struct mtk_stp *stp);

#endif
