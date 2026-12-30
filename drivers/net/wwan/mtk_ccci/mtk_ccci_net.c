// SPDX-License-Identifier: GPL-2.0-only
/*
 * Mobile data: a DMA engine, CLDMA, and network interfaces on top of it. All
 * interfaces share one ring for sending and one for receiving. Which of them
 * a packet belongs to is the number of its link, chosen by the modem.
 */

#include <linux/clk.h>
#include <linux/dma-mapping.h>
#include <linux/if_arp.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/netdevice.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/reset.h>
#include <linux/rtnetlink.h>
#include <linux/seq_file.h>
#include <linux/skbuff.h>
#include <linux/wwan.h>
#include <net/page_pool/helpers.h>

#include "mtk_ccci.h"
#include "mtk_ccci_dma.h"

/* The block that is always on */
#define AO_TX_START_COPY	0x004
#define AO_TX_START_COPY_HIGH	0x014
#define AO_RX_CFG		0x400
#define AO_RX_CFG_ON		BIT(0)
#define AO_RX_START		0x404
#define AO_RX_START_HIGH	0x40c
#define AO_RX_STATUS		0x414
#define AO_RX_SIZE		0x418
#define AO_RX_MASK		0x800
#define AO_RX_MASK_CLR		0x804
#define AO_RX_MASK_SET		0x808

/* The other one */
#define PD_TX_START		0x000
#define PD_TX_START_HIGH	0x010
#define PD_TX_STATUS		0x028
#define PD_TX_CMD_START		0x030
#define PD_TX_CMD_RESUME	0x034
#define PD_TX_CMD_STOP		0x038
#define PD_TX_CFG		0x040
#define PD_TX_CFG_36BIT		BIT(6)
#define PD_RX_CMD_START		0x404
#define PD_RX_CMD_RESUME	0x408
#define PD_RX_CMD_STOP		0x40c
#define PD_TX_IRQ		0x800
#define PD_TX_MASK		0x804
#define PD_TX_MASK_CLR		0x808
#define PD_TX_MASK_SET		0x80c
#define PD_TX_ERR0		0x810
#define PD_TX_ERR1		0x814
#define PD_RX_IRQ		0x830
#define PD_RX_ERR0		0x838
#define PD_RX_ERR1		0x83c
#define PD_BUSY			0x860

/* Of the four queues for sending, the first; there is one for receiving. */
#define QUEUE			BIT(0)
#define ALL_QUEUES		GENMASK(3, 0)

#define TX_DONE			BIT(0)
#define TX_EMPTY		BIT(4)
#define TX_ERROR		BIT(8)
#define TX_IRQS			(TX_DONE | TX_EMPTY | TX_ERROR)

/* In the mask registers. The status has a byte for each. */
#define RX_DONE			BIT(0)
#define RX_EMPTY		BIT(1)
#define RX_ERROR		BIT(2)
#define RX_IRQS			(RX_DONE | RX_EMPTY | RX_ERROR)
#define RX_STATUS_DONE		BIT(0)
#define RX_STATUS_EMPTY		BIT(8)
#define RX_STATUS_ERROR		BIT(16)

/* infracfg: the engine may wake the processor */
#define INFRA_DATA_CTRL		0xc00
#define INFRA_DATA_WAKE		BIT(1)

#define TX_COUNT		256
#define TX_WAKE			64
#define RX_COUNT		512

#define RX_SIZE			3584
#define RX_HEADROOM		NET_SKB_PAD

#define LINKS			(MTK_CCCI_LINK_MAX + 1)

struct tx_entry {
	struct sk_buff *skb;
	struct net_device *dev;	/* NULL once it is down */
	dma_addr_t addr;
};

struct mtk_ccci_net {
	struct mtk_ccci *cc;
	void __iomem *ao;
	void __iomem *pd;
	struct clk *clk;
	struct reset_control *ao_reset;
	struct reset_control *pd_reset;
	int irq;

	struct net_device *napi_dev;	/* carries what all interfaces share */
	struct napi_struct tx_napi;
	struct napi_struct rx_napi;

	void *desc;			/* those for sending, then for receiving */
	dma_addr_t desc_dma;

	spinlock_t tx_lock;		/* the fields below */
	struct mtk_ccci_dma_ring tx;
	struct tx_entry tx_entry[TX_COUNT];
	bool tx_started;
	bool tx_full;

	/* Only for the NAPI function, and while it is off */
	struct mtk_ccci_dma_ring rx;
	struct page_pool *pool;
	struct page *rx_page[RX_COUNT];

	struct mutex lock;		/* the interfaces come or go */
	bool registered;
	struct net_device __rcu *link[LINKS];	/* changed under the RTNL */

	unsigned int sent;
	unsigned int received;
	unsigned int dropped;
	unsigned int errors;
};

struct link_priv {
	struct mtk_ccci_net *net;
	unsigned int link;
};

/* The registers that set and clear bits of the receive mask keep what is
 * written to them, so a bit must not stay in the other one.
 */
static void rx_mask(struct mtk_ccci_net *net, u32 bits, bool masked)
{
	u32 reg = masked ? AO_RX_MASK_SET : AO_RX_MASK_CLR;
	u32 other = masked ? AO_RX_MASK_CLR : AO_RX_MASK_SET;

	writel(readl(net->ao + other) & ~bits, net->ao + other);
	writel(bits, net->ao + reg);
	/* Arrived before the caller goes on */
	readl(net->ao + reg);
}

static void ring_start(void __iomem *base, u32 reg, u32 high, dma_addr_t dma)
{
	writel(lower_32_bits(dma), base + reg);
	writel((readl(base + high) & ~0xf) | (upper_32_bits(dma) & 0xf), base + high);
}

/* The engine stops at the first descriptor that it does not own. Tell it to
 * look again if it has done so. When it stops later than this, it says so with
 * an interrupt, and we come here once more.
 */
static void tx_resume(struct mtk_ccci_net *net)
{
	/* The descriptor has to be there before the engine's state is read. */
	mb();
	if (!net->tx_started) {
		writel(QUEUE, net->pd + PD_TX_CMD_START);
		net->tx_started = true;
	} else if (!(readl(net->pd + PD_TX_STATUS) & QUEUE)) {
		writel(QUEUE, net->pd + PD_TX_CMD_RESUME);
	}
}

static void rx_resume(struct mtk_ccci_net *net)
{
	mb();	/* as above */
	if (!(readl(net->ao + AO_RX_STATUS) & QUEUE))
		writel(QUEUE, net->pd + PD_RX_CMD_RESUME);
}

static void tx_wake_links(struct mtk_ccci_net *net)
{
	struct net_device *dev;
	int i;

	guard(rcu)();
	for (i = 0; i < LINKS; i++) {
		dev = rcu_dereference(net->link[i]);
		if (dev && netif_running(dev))
			netif_wake_queue(dev);
	}
}

static int tx_poll(struct napi_struct *napi, int budget)
{
	struct mtk_ccci_net *net = container_of(napi, struct mtk_ccci_net, tx_napi);
	struct net_device *dev = NULL;
	unsigned int bytes = 0, packets = 0;
	struct sk_buff_head done;
	struct sk_buff *skb;
	int i;

	__skb_queue_head_init(&done);
	scoped_guard(spinlock, &net->tx_lock) {
		while ((i = mtk_ccci_dma_tx_done(&net->tx)) >= 0) {
			struct tx_entry *entry = &net->tx_entry[i];

			if (entry->dev != dev) {
				if (dev)
					netdev_completed_queue(dev, packets, bytes);
				dev = entry->dev;
				packets = 0;
				bytes = 0;
			}
			packets++;
			bytes += entry->skb->len;
			dma_unmap_single(net->cc->dev, entry->addr, entry->skb->len,
					 DMA_TO_DEVICE);
			__skb_queue_tail(&done, entry->skb);
			entry->skb = NULL;
			net->sent++;
		}
		if (dev)
			netdev_completed_queue(dev, packets, bytes);
		if (net->tx_full && mtk_ccci_dma_space(&net->tx) >= TX_WAKE) {
			net->tx_full = false;
			tx_wake_links(net);
		}
		if (mtk_ccci_dma_space(&net->tx) < TX_COUNT - 1)
			tx_resume(net);
	}
	while ((skb = __skb_dequeue(&done)))
		napi_consume_skb(skb, budget);

	/* What has finished meanwhile raises the interrupt at once. */
	if (napi_complete_done(napi, 0))
		writel(TX_DONE | TX_EMPTY, net->pd + PD_TX_MASK_CLR);
	return 0;
}

/* Returns whether the engine has at least one buffer. */
static bool rx_fill(struct mtk_ccci_net *net)
{
	struct page *page;
	int i;

	while (mtk_ccci_dma_space(&net->rx)) {
		page = page_pool_dev_alloc_pages(net->pool);
		if (!page)
			break;
		i = mtk_ccci_dma_rx_put(&net->rx, page_pool_get_dma_addr(page) + RX_HEADROOM);
		if (i < 0) {
			page_pool_put_full_page(net->pool, page, false);
			break;
		}
		net->rx_page[i] = page;
	}
	return mtk_ccci_dma_space(&net->rx) < RX_COUNT - 1;
}

static void rx_packet(struct mtk_ccci_net *net, struct page *page, u32 len)
{
	void *start = page_address(page);
	struct net_device *dev = NULL;
	struct sk_buff *skb;
	unsigned int link;
	int proto;

	page_pool_dma_sync_for_cpu(net->pool, page, 0, len);
	guard(rcu)();
	proto = mtk_ccci_packet_check(start + RX_HEADROOM, len, &link);
	if (proto >= 0)
		dev = rcu_dereference(net->link[link]);
	if (!dev || !netif_running(dev))
		goto drop;
	skb = napi_build_skb(start, PAGE_SIZE);
	if (!skb) {
		dev_core_stats_rx_dropped_inc(dev);
		goto drop;
	}
	skb_mark_for_recycle(skb);
	skb_reserve(skb, RX_HEADROOM + MTK_CCCI_PACKET_HDR);
	skb_put(skb, len - MTK_CCCI_PACKET_HDR);
	skb->dev = dev;
	skb->protocol = htons(proto);
	skb_reset_mac_header(skb);
	dev_sw_netstats_rx_add(dev, skb->len);
	net->received++;
	napi_gro_receive(&net->rx_napi, skb);
	return;
drop:
	net->dropped++;
	page_pool_recycle_direct(net->pool, page);
}

static int rx_poll(struct napi_struct *napi, int budget)
{
	struct mtk_ccci_net *net = container_of(napi, struct mtk_ccci_net, rx_napi);
	int i, done = 0;
	u32 len;

	while (done < budget) {
		i = mtk_ccci_dma_rx_take(&net->rx, &len);
		if (i < 0)
			break;
		rx_packet(net, net->rx_page[i], len);
		net->rx_page[i] = NULL;
		done++;
	}
	/* Without any buffer there would be no interrupt either: try again. */
	if (!rx_fill(net))
		return budget;
	rx_resume(net);
	if (done < budget && napi_complete_done(napi, done))
		rx_mask(net, RX_DONE | RX_EMPTY, false);
	return done;
}

static irqreturn_t data_irq(int irq, void *data)
{
	struct mtk_ccci_net *net = data;
	u32 tx, rx, masked, rx_ack = 0;

	tx = readl(net->pd + PD_TX_IRQ) & ~readl(net->pd + PD_TX_MASK) & TX_IRQS;
	masked = readl(net->ao + AO_RX_MASK);
	rx = readl(net->pd + PD_RX_IRQ);
	if (!(masked & RX_DONE))
		rx_ack |= rx & RX_STATUS_DONE;
	if (!(masked & RX_EMPTY))
		rx_ack |= rx & RX_STATUS_EMPTY;
	if (!(masked & RX_ERROR))
		rx_ack |= rx & RX_STATUS_ERROR;
	if (!tx && !rx_ack)
		return IRQ_NONE;

	if (tx) {
		writel(tx, net->pd + PD_TX_IRQ);
		writel(tx, net->pd + PD_TX_MASK_SET);
	}
	if (rx_ack) {
		mtk_ccci_wake(net->cc);
		writel(rx_ack, net->pd + PD_RX_IRQ);
		writel(readl(net->pd + PD_BUSY), net->pd + PD_BUSY);
	}
	/* Errors are reported once and stay masked until the next start. */
	if (tx & TX_ERROR) {
		net->errors++;
		dev_err(net->cc->dev, "error while sending data: 0x%x 0x%x\n",
			readl(net->pd + PD_TX_ERR0), readl(net->pd + PD_TX_ERR1));
	}
	if (rx_ack & RX_STATUS_ERROR) {
		net->errors++;
		rx_mask(net, RX_ERROR, true);
		dev_err(net->cc->dev, "error while receiving data: 0x%x 0x%x\n",
			readl(net->pd + PD_RX_ERR0), readl(net->pd + PD_RX_ERR1));
	}
	if (tx & (TX_DONE | TX_EMPTY)) {
		writel(TX_DONE | TX_EMPTY, net->pd + PD_TX_MASK_SET);
		napi_schedule(&net->tx_napi);
	}
	if (rx_ack & (RX_STATUS_DONE | RX_STATUS_EMPTY)) {
		rx_mask(net, RX_DONE | RX_EMPTY, true);
		napi_schedule(&net->rx_napi);
	}
	return IRQ_HANDLED;
}

static netdev_tx_t link_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct link_priv *priv = wwan_netdev_drvpriv(dev);
	struct mtk_ccci_net *net = priv->net;
	unsigned int len = skb->len;
	dma_addr_t addr;
	int i;

	guard(spinlock)(&net->tx_lock);
	if (!mtk_ccci_dma_space(&net->tx)) {
		/* Another interface has taken the last place. */
		net->tx_full = true;
		netif_stop_queue(dev);
		return NETDEV_TX_BUSY;
	}
	addr = dma_map_single(net->cc->dev, skb->data, len, DMA_TO_DEVICE);
	if (dma_mapping_error(net->cc->dev, addr))
		goto drop;
	skb_tx_timestamp(skb);
	i = mtk_ccci_dma_tx_put(&net->tx, addr, len, priv->link);
	if (i < 0) {
		dma_unmap_single(net->cc->dev, addr, len, DMA_TO_DEVICE);
		goto drop;
	}
	net->tx_entry[i].skb = skb;
	net->tx_entry[i].dev = dev;
	net->tx_entry[i].addr = addr;
	netdev_sent_queue(dev, len);
	dev_sw_netstats_tx_add(dev, 1, len);
	if (!mtk_ccci_dma_space(&net->tx)) {
		net->tx_full = true;
		netif_stop_queue(dev);
	}
	tx_resume(net);
	return NETDEV_TX_OK;

drop:
	dev_core_stats_tx_dropped_inc(dev);
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static int link_open(struct net_device *dev)
{
	netdev_reset_queue(dev);
	netif_start_queue(dev);
	return 0;
}

static int link_stop(struct net_device *dev)
{
	struct link_priv *priv = wwan_netdev_drvpriv(dev);
	struct mtk_ccci_net *net = priv->net;
	int i;

	netif_tx_disable(dev);
	/* Its packets on the way still go, but no longer count for it. */
	guard(spinlock_bh)(&net->tx_lock);
	for (i = 0; i < TX_COUNT; i++)
		if (net->tx_entry[i].dev == dev)
			net->tx_entry[i].dev = NULL;
	return 0;
}

static void link_tx_timeout(struct net_device *dev, unsigned int queue)
{
	struct link_priv *priv = wwan_netdev_drvpriv(dev);
	struct mtk_ccci_net *net = priv->net;

	netdev_warn(dev, "the modem takes no packets, status 0x%x\n",
		    readl(net->pd + PD_TX_STATUS));
	netif_trans_update(dev);
	napi_schedule(&net->tx_napi);
}

static const struct net_device_ops link_ops = {
	.ndo_open = link_open,
	.ndo_stop = link_stop,
	.ndo_start_xmit = link_xmit,
	.ndo_tx_timeout = link_tx_timeout,
};

static void link_setup(struct net_device *dev)
{
	dev->netdev_ops = &link_ops;
	dev->type = ARPHRD_NONE;
	dev->flags = IFF_POINTOPOINT | IFF_NOARP;
	dev->mtu = ETH_DATA_LEN;
	dev->min_mtu = ETH_MIN_MTU;
	dev->max_mtu = ETH_DATA_LEN;
	dev->tx_queue_len = 1000;
	dev->watchdog_timeo = 5 * HZ;
	dev->pcpu_stat_type = NETDEV_PCPU_STAT_TSTATS;
	dev->needs_free_netdev = true;
}

static int link_new(void *ctxt, struct net_device *dev, u32 link,
		    struct netlink_ext_ack *extack)
{
	struct link_priv *priv = wwan_netdev_drvpriv(dev);
	struct mtk_ccci_net *net = ctxt;
	int ret;

	if (link >= LINKS) {
		NL_SET_ERR_MSG(extack, "the modem has links 0 to 31");
		return -EINVAL;
	}
	if (rtnl_dereference(net->link[link]))
		return -EBUSY;
	priv->net = net;
	priv->link = link;
	ret = register_netdevice(dev);
	if (ret)
		return ret;
	rcu_assign_pointer(net->link[link], dev);
	return 0;
}

static void link_del(void *ctxt, struct net_device *dev, struct list_head *head)
{
	struct link_priv *priv = wwan_netdev_drvpriv(dev);

	/* The removal waits for those who still use it. */
	RCU_INIT_POINTER(priv->net->link[priv->link], NULL);
	unregister_netdevice_queue(dev, head);
}

static const struct wwan_ops wwan_ops = {
	.priv_size = sizeof(struct link_priv),
	.setup = link_setup,
	.newlink = link_new,
	.dellink = link_del,
};

/* From the reader of the rings, when the modem says that it is ready */
void mtk_ccci_net_start(struct mtk_ccci *cc)
{
	struct mtk_ccci_net *net = cc->net;
	int ret;

	guard(mutex)(&net->lock);
	/* A stop changes the state before it takes the lock. */
	if (net->registered || READ_ONCE(cc->state) != MTK_CCCI_READY)
		return;
	ret = wwan_register_ops(cc->dev, &wwan_ops, net, 0);
	if (ret)
		dev_err(cc->dev, "cannot make the network interface: %d\n", ret);
	else
		net->registered = true;
}

void mtk_ccci_net_stop(struct mtk_ccci *cc)
{
	struct mtk_ccci_net *net = cc->net;

	guard(mutex)(&net->lock);
	if (net->registered)
		wwan_unregister_ops(cc->dev);
	net->registered = false;
}

static void free_buffers(struct mtk_ccci_net *net)
{
	int i;

	for (i = 0; i < TX_COUNT; i++) {
		struct tx_entry *entry = &net->tx_entry[i];

		if (!entry->skb)
			continue;
		dma_unmap_single(net->cc->dev, entry->addr, entry->skb->len, DMA_TO_DEVICE);
		dev_kfree_skb_any(entry->skb);
		entry->skb = NULL;
		entry->dev = NULL;
	}
	for (i = 0; i < RX_COUNT; i++) {
		if (net->rx_page[i])
			page_pool_put_full_page(net->pool, net->rx_page[i], false);
		net->rx_page[i] = NULL;
	}
	/* Packets that somebody still reads keep their pages. */
	page_pool_destroy(net->pool);
	net->pool = NULL;
}

static int reset_engine(struct mtk_ccci_net *net)
{
	return reset_control_reset(net->ao_reset) ?: reset_control_reset(net->pd_reset);
}

/*
 * Before the modem runs: it sets up its side of the engine as it starts, and a
 * reset would undo that.
 */
int mtk_ccci_dma_on(struct mtk_ccci *cc)
{
	struct mtk_ccci_net *net = cc->net;
	struct page_pool_params params = {
		.flags = PP_FLAG_DMA_MAP | PP_FLAG_DMA_SYNC_DEV,
		.pool_size = RX_COUNT,
		.nid = NUMA_NO_NODE,
		.dev = cc->dev,
		.napi = &net->rx_napi,
		.dma_dir = DMA_FROM_DEVICE,
		.offset = RX_HEADROOM,
		.max_len = RX_SIZE,
	};
	dma_addr_t rx_dma = net->desc_dma + TX_COUNT * MTK_CCCI_DESC_LEN;
	int ret;

	net->sent = 0;
	net->received = 0;
	net->dropped = 0;
	net->errors = 0;
	net->tx_started = false;
	net->tx_full = false;
	mtk_ccci_dma_ring_init(&net->tx, net->desc, net->desc_dma, TX_COUNT, 0);
	mtk_ccci_dma_ring_init(&net->rx, net->desc + TX_COUNT * MTK_CCCI_DESC_LEN, rx_dma,
			       RX_COUNT, RX_SIZE);
	net->pool = page_pool_create(&params);
	if (IS_ERR(net->pool)) {
		ret = PTR_ERR(net->pool);
		net->pool = NULL;
		return ret;
	}
	if (!rx_fill(net)) {
		ret = -ENOMEM;
		goto free;
	}
	ret = clk_prepare_enable(net->clk);
	if (ret)
		goto free;
	ret = reset_engine(net);
	if (ret)
		goto clk;
	regmap_set_bits(cc->infracfg, INFRA_DATA_CTRL, INFRA_DATA_WAKE);

	writel(U32_MAX, net->pd + PD_TX_MASK_SET);
	rx_mask(net, U32_MAX, true);
	writel(U32_MAX, net->pd + PD_TX_IRQ);
	writel(U32_MAX, net->pd + PD_RX_IRQ);

	writel(readl(net->pd + PD_TX_CFG) | PD_TX_CFG_36BIT, net->pd + PD_TX_CFG);
	writel(RX_SIZE, net->ao + AO_RX_SIZE);
	writel(readl(net->ao + AO_RX_CFG) | AO_RX_CFG_ON, net->ao + AO_RX_CFG);
	ring_start(net->pd, PD_TX_START, PD_TX_START_HIGH, net->desc_dma);
	ring_start(net->ao, AO_TX_START_COPY, AO_TX_START_COPY_HIGH, net->desc_dma);
	ring_start(net->ao, AO_RX_START, AO_RX_START_HIGH, rx_dma);

	napi_enable(&net->tx_napi);
	napi_enable(&net->rx_napi);
	enable_irq(net->irq);
	writel(QUEUE, net->pd + PD_RX_CMD_START);
	writel(TX_IRQS, net->pd + PD_TX_MASK_CLR);
	rx_mask(net, RX_IRQS, false);
	return 0;

clk:
	clk_disable_unprepare(net->clk);
free:
	free_buffers(net);
	return ret;
}

/* After the modem has lost its power, so that nothing moves any more */
void mtk_ccci_dma_off(struct mtk_ccci *cc)
{
	struct mtk_ccci_net *net = cc->net;
	u32 busy;

	writel(ALL_QUEUES, net->pd + PD_TX_CMD_STOP);
	writel(ALL_QUEUES, net->pd + PD_RX_CMD_STOP);
	/* The receiving side keeps saying that it runs, until it is reset. */
	if (readl_poll_timeout(net->pd + PD_BUSY, busy, !busy, 1000, 100000) ||
	    readl_poll_timeout(net->pd + PD_TX_STATUS, busy, !(busy & QUEUE), 1000, 100000))
		dev_warn(cc->dev, "the data engine does not stop: 0x%x\n", busy);
	disable_irq(net->irq);
	napi_disable(&net->tx_napi);
	napi_disable(&net->rx_napi);
	/* From here on it cannot write to memory, stopped or not. */
	if (reset_engine(net) || readl(net->ao + AO_RX_STATUS) & QUEUE)
		dev_err(cc->dev, "cannot reset the data engine\n");
	free_buffers(net);
	clk_disable_unprepare(net->clk);
}

void mtk_ccci_net_show(struct mtk_ccci *cc, struct seq_file *s)
{
	struct mtk_ccci_net *net = cc->net;
	int i, buffers = 0;

	for (i = 0; i < RX_COUNT; i++)
		buffers += !!READ_ONCE(net->rx_page[i]);
	for (i = 0; i < TX_COUNT; i++)
		buffers += !!READ_ONCE(net->tx_entry[i].skb);
	seq_printf(s, "data buffers: %d\n", buffers);
	seq_printf(s, "data sent: %u\n", net->sent);
	seq_printf(s, "data received: %u\n", net->received);
	seq_printf(s, "data dropped: %u\n", net->dropped);
	seq_printf(s, "data errors: %u\n", net->errors);
}

int mtk_ccci_net_irq(struct mtk_ccci *cc)
{
	return cc->net->irq;
}

static void remove_napi(void *data)
{
	struct mtk_ccci_net *net = data;

	netif_napi_del(&net->tx_napi);
	netif_napi_del(&net->rx_napi);
	free_netdev(net->napi_dev);
}

int mtk_ccci_net_init(struct mtk_ccci *cc)
{
	struct platform_device *pdev = to_platform_device(cc->dev);
	struct device *dev = cc->dev;
	struct mtk_ccci_net *net;
	int ret;

	/* A buffer is one page, with the space that build_skb() needs. */
	BUILD_BUG_ON(SKB_DATA_ALIGN(RX_HEADROOM + RX_SIZE) +
		     SKB_DATA_ALIGN(sizeof(struct skb_shared_info)) > PAGE_SIZE);

	net = devm_kzalloc(dev, sizeof(*net), GFP_KERNEL);
	if (!net)
		return -ENOMEM;
	net->cc = cc;
	cc->net = net;
	mutex_init(&net->lock);
	spin_lock_init(&net->tx_lock);

	net->ao = devm_platform_ioremap_resource_byname(pdev, "data-ao");
	if (IS_ERR(net->ao))
		return dev_err_probe(dev, PTR_ERR(net->ao), "cannot map data-ao\n");
	net->pd = devm_platform_ioremap_resource_byname(pdev, "data");
	if (IS_ERR(net->pd))
		return dev_err_probe(dev, PTR_ERR(net->pd), "cannot map data\n");
	net->clk = devm_clk_get(dev, "data");
	if (IS_ERR(net->clk))
		return dev_err_probe(dev, PTR_ERR(net->clk), "no clock for data\n");
	net->ao_reset = devm_reset_control_get_exclusive(dev, "data-ao");
	if (IS_ERR(net->ao_reset))
		return dev_err_probe(dev, PTR_ERR(net->ao_reset), "no reset data-ao\n");
	net->pd_reset = devm_reset_control_get_exclusive(dev, "data");
	if (IS_ERR(net->pd_reset))
		return dev_err_probe(dev, PTR_ERR(net->pd_reset), "no reset data\n");

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(36));
	if (ret)
		return dev_err_probe(dev, ret, "no DMA\n");
	net->desc = dmam_alloc_coherent(dev, (TX_COUNT + RX_COUNT) * MTK_CCCI_DESC_LEN,
					&net->desc_dma, GFP_KERNEL);
	if (!net->desc)
		return -ENOMEM;

	net->napi_dev = alloc_netdev_dummy(0);
	if (!net->napi_dev)
		return -ENOMEM;
	netif_napi_add_tx(net->napi_dev, &net->tx_napi, tx_poll);
	netif_napi_add(net->napi_dev, &net->rx_napi, rx_poll);
	ret = devm_add_action_or_reset(dev, remove_napi, net);
	if (ret)
		return ret;

	net->irq = platform_get_irq_byname(pdev, "data");
	if (net->irq < 0)
		return net->irq;
	ret = devm_request_irq(dev, net->irq, data_irq, IRQF_NO_AUTOEN, "modem-data", net);
	if (ret)
		return dev_err_probe(dev, ret, "cannot get the data interrupt\n");
	return 0;
}
