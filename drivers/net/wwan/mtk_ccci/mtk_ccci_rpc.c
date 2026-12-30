// SPDX-License-Identifier: GPL-2.0-only
/*
 * Questions that the modem asks while it starts, mostly about the board: it
 * waits for each reply. Touches no hardware.
 */

#include <linux/align.h>
#include <linux/array_size.h>
#include <linux/minmax.h>
#include <linux/errno.h>
#include <linux/math.h>
#include <linux/random.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "mtk_ccci_ring.h"
#include "mtk_ccci_rpc.h"

#define RPC_TDD_IRQ_NUMBER	0x4001
#define RPC_GPIO_NUMBER		0x4002
#define RPC_ADC_NUMBER		0x4003
#define RPC_IRQ_ATTR		0x4005
#define RPC_BOARD_PROPERTY	0x400e
#define RPC_SYSTEM_PROPERTY	MTK_CCCI_RPC_PROPERTY
#define RPC_RANDOM		0x4012
#define RPC_REPLY		0xffff0000

/* Results */
#define RPC_UNKNOWN		-1
#define RPC_BAD_PARAM		-2
#define RPC_FAILED		-5
#define RPC_NO_IRQ_ATTR		-12
#define RPC_NO_IRQ_NAME		-11

/* A message: header, operation, count, then length and data of each piece */
#define RPC_PIECES		(MTK_CCCI_HDR_LEN + 8)
#define RPC_PIECES_MAX		6
#define RPC_BUFFERS		2

struct piece {
	const void *data;
	u32 len;
};

/* The modem's names of its pins, in the order of struct mtk_ccci_board */
static const char * const pin_names[MTK_CCCI_PINS] = {
	"GPIO_FDD_Band_Support_Detection_1",
	"GPIO_FDD_Band_Support_Detection_2",
	"GPIO_FDD_Band_Support_Detection_3",
	"GPIO_FDD_Band_Support_Detection_4",
	"GPIO_SIM1_HOT_PLUG",
	"GPIO_SIM1_SCLK",
	"GPIO_SIM1_SRST",
	"GPIO_SIM1_SIO",
	"GPIO_SIM2_HOT_PLUG",
	"GPIO_SIM2_SCLK",
	"GPIO_SIM2_SRST",
	"GPIO_SIM2_SIO",
};

/* A property of the board: a number and a string of 64. This is for "none". */
#define PROPERTY_LEN		68
#define PROPERTY_NONE		0x0f

/* The interrupts that tell of a SIM card: number, debounce time in ms,
 * polarity, sensitivity, socket type, dedicated, source pin
 */
static const struct { const char *name; int attr[7]; } sim_irqs[] = {
	{ "MD1_SIM1_HOT_PLUG_EINT", { 0, 10, 0, 0, 0, 0, 1 } },
	{ "MD1_SIM2_HOT_PLUG_EINT", { 1, 10, 0, 0, 0, 0, 2 } },
};

/* Names come with or without a zero at the end. */
static bool is_name(const struct piece *piece, const char *name)
{
	size_t len = strnlen(piece->data, piece->len);

	return len == strlen(name) && !memcmp(piece->data, name, len);
}

static int gpio_number(const struct mtk_ccci_board *board, const struct piece *name)
{
	int i;

	for (i = 0; i < MTK_CCCI_PINS; i++)
		if (is_name(name, pin_names[i]))
			return board->pins[i] < 0 ? RPC_FAILED : board->pins[i];
	return RPC_FAILED;
}

static int irq_attr(const struct piece *name, u32 attr, int *value)
{
	int i;

	if (attr >= ARRAY_SIZE(sim_irqs[0].attr))
		return RPC_NO_IRQ_ATTR;
	for (i = 0; i < ARRAY_SIZE(sim_irqs); i++) {
		if (is_name(name, sim_irqs[i].name)) {
			*value = sim_irqs[i].attr[attr];
			return 0;
		}
	}
	return RPC_NO_IRQ_NAME;
}

/*
 * Returns how many pieces the reply has: mostly words, @last is the length of
 * the last one. An error is there twice.
 */
static int answer(const struct mtk_ccci_board *board, u32 op, const struct piece *in, int count,
		  int *out, u32 *last)
{
	switch (op) {
	case RPC_TDD_IRQ_NUMBER:
	case RPC_GPIO_NUMBER:
	case RPC_ADC_NUMBER:
		if (count < 2)
			out[0] = RPC_BAD_PARAM;
		else if (op == RPC_GPIO_NUMBER)
			out[0] = gpio_number(board, &in[0]);
		else
			out[0] = op == RPC_ADC_NUMBER && board->adc >= 0 ? board->adc : RPC_FAILED;
		out[1] = out[0];
		return 2;
	case RPC_IRQ_ATTR:
		if (count < 3 || in[2].len < 4)
			out[0] = RPC_BAD_PARAM;
		else
			out[0] = irq_attr(&in[0], get_unaligned_le32(in[2].data), &out[1]);
		if (out[0])
			out[1] = out[0];
		return 2;
	case RPC_BOARD_PROPERTY:
		out[0] = count < 1 ? RPC_BAD_PARAM : 0;
		out[1] = out[0];
		if (!out[0]) {
			memset(&out[1], PROPERTY_NONE, PROPERTY_LEN);
			*last = PROPERTY_LEN;
		}
		return 2;
	case RPC_SYSTEM_PROPERTY:
		/* The length of the value, then the value: an empty string */
		*last = 1;
		return 2;
	case RPC_RANDOM:
		out[0] = 0;
		out[1] = get_random_u32();
		return 2;
	default:
		out[0] = RPC_UNKNOWN;
		return 1;
	}
}

/*
 * Write the reply to a request. Both begin with a header; the caller sets the
 * channel. Returns the length, -EBADMSG for a request that makes no sense, or
 * -ENOSPC if the reply does not fit.
 */
int mtk_ccci_rpc_answer(const struct mtk_ccci_board *board, const void *req, size_t len,
			void *reply, size_t size)
{
	const struct mtk_ccci_hdr *hdr = req;
	struct piece in[RPC_PIECES_MAX];
	size_t left, off = RPC_PIECES;
	int i, pieces, out[1 + PROPERTY_LEN / 4] = {};
	struct mtk_ccci_hdr *to = reply;
	u32 op, count, last = 4;
	void *p;

	if (len < RPC_PIECES || le32_to_cpu(hdr->extra) > RPC_BUFFERS)
		return -EBADMSG;
	op = get_unaligned_le32(req + MTK_CCCI_HDR_LEN);
	count = get_unaligned_le32(req + MTK_CCCI_HDR_LEN + 4);
	if (count > RPC_PIECES_MAX)
		return -EBADMSG;
	for (i = 0; i < count; i++) {
		left = len - off;
		if (left < 4)
			return -EBADMSG;
		in[i].len = get_unaligned_le32(req + off);
		in[i].data = req + off + 4;
		if (in[i].len > left - 4)
			return -EBADMSG;
		/* The last piece may lack its padding. */
		off = min(len, off + 4 + ALIGN(in[i].len, 4));
	}

	pieces = answer(board, op, in, count, out, &last);
	len = RPC_PIECES + 8 * (pieces - 1) + 4 + ALIGN(last, 4);
	if (size < len)
		return -ENOSPC;
	memset(to, 0, sizeof(*to));
	to->len = cpu_to_le32(len);
	to->extra = hdr->extra;
	put_unaligned_le32(op | RPC_REPLY, reply + MTK_CCCI_HDR_LEN);
	put_unaligned_le32(pieces, reply + MTK_CCCI_HDR_LEN + 4);
	p = reply + RPC_PIECES;
	for (i = 0; i < pieces; i++, p += 8)
		put_unaligned_le32(i == pieces - 1 ? last : 4, p);
	p = reply + RPC_PIECES + 4;
	for (i = 0; i < pieces - 1; i++, p += 8)
		put_unaligned_le32(out[i], p);
	for (i = 0; i < DIV_ROUND_UP(last, 4); i++)
		put_unaligned_le32(out[pieces - 1 + i], p + 4 * i);
	return len;
}
