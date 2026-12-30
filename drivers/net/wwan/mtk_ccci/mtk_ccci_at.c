// SPDX-License-Identifier: GPL-2.0-only
/* AT commands: a port of the WWAN subsystem while the modem is ready. */

#include <linux/skbuff.h>
#include <linux/wwan.h>

#include "mtk_ccci.h"

#define AT_MSG_MAX		3456

static int at_open(struct wwan_port *port)
{
	struct mtk_ccci *cc = wwan_port_get_drvdata(port);

	WRITE_ONCE(cc->at_open, true);
	return 0;
}

static void at_close(struct wwan_port *port)
{
	struct mtk_ccci *cc = wwan_port_get_drvdata(port);

	WRITE_ONCE(cc->at_open, false);
}

static int at_send(struct wwan_port *port, struct sk_buff *skb)
{
	struct mtk_ccci *cc = wwan_port_get_drvdata(port);
	struct mtk_ccci_hdr *hdr;
	int ret;

	if (skb->len > AT_MSG_MAX)
		return -EMSGSIZE;
	ret = skb_cow_head(skb, sizeof(*hdr));
	if (ret)
		return ret;
	hdr = skb_push(skb, sizeof(*hdr));
	memset(hdr, 0, sizeof(*hdr));
	hdr->len = cpu_to_le32(skb->len);
	ret = mtk_ccci_send(cc, CH_AT_TX, skb->data, skb->len);
	if (!ret)
		consume_skb(skb);
	return ret;
}

static const struct wwan_port_ops at_ops = {
	.start = at_open,
	.stop = at_close,
	.tx = at_send,
};

/* From the reader of the rings, when the modem says that it is ready */
void mtk_ccci_at_start(struct mtk_ccci *cc)
{
	struct wwan_port *port;

	guard(mutex)(&cc->at_lock);
	/* A stop changes the state before it takes the lock. */
	if (cc->at_port || READ_ONCE(cc->state) != MTK_CCCI_READY)
		return;
	port = wwan_create_port(cc->dev, WWAN_PORT_AT, &at_ops, NULL, cc);
	if (IS_ERR(port))
		dev_err(cc->dev, "cannot make the AT port: %pe\n", port);
	else
		cc->at_port = port;
}

void mtk_ccci_at_stop(struct mtk_ccci *cc)
{
	guard(mutex)(&cc->at_lock);
	if (cc->at_port)
		wwan_remove_port(cc->at_port);
	cc->at_port = NULL;
}

void mtk_ccci_at_receive(struct mtk_ccci *cc, const void *msg, size_t len)
{
	struct sk_buff *skb;

	len -= sizeof(struct mtk_ccci_hdr);
	guard(mutex)(&cc->at_lock);
	if (!cc->at_port || !READ_ONCE(cc->at_open) || !len)
		return;
	skb = alloc_skb(len, GFP_KERNEL);
	if (!skb)
		return;
	skb_put_data(skb, msg + sizeof(struct mtk_ccci_hdr), len);
	wwan_port_rx(cc->at_port, skb);
}
