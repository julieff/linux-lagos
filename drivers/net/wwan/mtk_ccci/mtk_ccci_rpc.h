/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_RPC_H
#define __MTK_CCCI_RPC_H

#include <linux/types.h>

/* The longest request or reply, with its header */
#define MTK_CCCI_RPC_MAX	2048

/* Asks for a property of Android, by name */
#define MTK_CCCI_RPC_PROPERTY	0x400f

/* Detection of four radio bands; detect, clock, reset and data of two SIMs */
#define MTK_CCCI_PINS		12

/* How the modem is wired on this board. Negative: not known. */
struct mtk_ccci_board {
	int pins[MTK_CCCI_PINS];
	int adc;
};

int mtk_ccci_rpc_answer(const struct mtk_ccci_board *board, const void *req, size_t len,
			void *reply, size_t size);

#endif
