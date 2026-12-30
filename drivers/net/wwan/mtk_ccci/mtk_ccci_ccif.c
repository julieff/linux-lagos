// SPDX-License-Identifier: GPL-2.0-only
/*
 * CCIF, the mailbox between the host and the modem: 24 channels that raise an
 * interrupt on the other side, and 512 bytes of memory.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/reset.h>

#include "mtk_ccci.h"

#define CCIF_CON		0x00
#define CCIF_CON_ARB		BIT(0)		/* channels in any order */
#define CCIF_BUSY		0x04
#define CCIF_TCHNUM		0x0c
#define CCIF_RCHNUM		0x10
#define CCIF_ACK		0x14
#define CCIF_SRAM		0x100
#define CCIF_SRAM_WORDS		128

/* The last three words tell the modem where to leave its debug data. */
#define CCIF_SRAM_QUERY		(CCIF_SRAM + MTK_CCCI_HS1_LEN)	/* our message */
#define CCIF_DBG_MAGIC		0x7274626E

#define QUEUE_FILES		4

#define CH_RINGS		GENMASK(14, 0)	/* there is a message in this ring */
#define CH_SRAM			15		/* there is a message in the SRAM */
#define CH_CRASH		GENMASK(19, 16)
#define CH_STOP_YOURSELF	21		/* the modem fails a check on purpose */

/* How often a ring may look damaged before it counts as damaged */
#define RX_TRIES		20

/* irq_lock is held. A start that is waiting ends here. */
static void set_result(struct mtk_ccci *cc, enum mtk_ccci_state state)
{
	bool starting = cc->state == MTK_CCCI_STARTING;

	if (starting || (state == MTK_CCCI_FAILED &&
			 (cc->state == MTK_CCCI_HANDSHAKE1 || cc->state == MTK_CCCI_READY)))
		cc->state = state;
	wake_up_interruptible(&cc->wait);
	if (starting)
		complete(&cc->started);
}

static void read_message(struct mtk_ccci *cc)
{
	u32 msg[MTK_CCCI_HS1_LEN / sizeof(u32)];

	__ioread32_copy(msg, cc->ap + CCIF_SRAM, ARRAY_SIZE(msg));
	if (cc->state != MTK_CCCI_STARTING || mtk_ccci_check_hs1(msg, sizeof(msg))) {
		cc->rejected++;
		return;
	}
	memcpy(cc->hs1, msg, sizeof(msg));
	set_result(cc, MTK_CCCI_HANDSHAKE1);
}

/*
 * Both interrupts come here: which channel raises which one is not documented,
 * and a handler that acknowledged a channel it does not know would lose it.
 */
static irqreturn_t ccif_irq(int irq, void *data)
{
	struct mtk_ccci *cc = data;
	unsigned long channels;
	unsigned int ch;

	guard(spinlock)(&cc->irq_lock);
	channels = readl(cc->ap + CCIF_RCHNUM);
	if (!channels)
		return IRQ_NONE;
	writel(channels, cc->ap + CCIF_ACK);
	mtk_ccci_wake(cc);

	for_each_set_bit(ch, &channels, MTK_CCCI_CHANNELS)
		cc->irqs[ch]++;
	if (channels & BIT(CH_SRAM))
		read_message(cc);
	if (channels & CH_RINGS)
		schedule_work(&cc->rx_work);
	if (channels & CH_CRASH)
		set_result(cc, MTK_CCCI_FAILED);
	if (channels & CH_CRASH)
		schedule_work(&cc->crash_work);
	return IRQ_HANDLED;
}

/* Raise an interrupt on the other side. */
static void ring_bell(struct mtk_ccci *cc, unsigned int ch)
{
	writel(BIT(ch), cc->ap + CCIF_BUSY);
	writel(ch, cc->ap + CCIF_TCHNUM);
}

/* The answer to handshake 1 goes the same way. The rings are used after it. */
void mtk_ccci_ccif_send_query(struct mtk_ccci *cc, const void *msg, size_t len)
{
	guard(spinlock_irqsave)(&cc->tx_lock);
	__iowrite32_copy(cc->ap + CCIF_SRAM_QUERY, msg, len / 4);
	ring_bell(cc, CH_SRAM);
	cc->tx_seq[CH_CONTROL_TX] = 1;
	cc->tx_on = true;
}

/*
 * For tests of what happens then: let the modem crash, or with @damage make the
 * queue of file requests look damaged. Returns -EPIPE if the modem does not run.
 */
int mtk_ccci_ccif_crash(struct mtk_ccci *cc, bool damage)
{
	guard(spinlock_irqsave)(&cc->tx_lock);
	if (!cc->tx_on)
		return -EPIPE;
	if (damage) {
		mtk_ccci_ring_damage(&cc->ring[QUEUE_FILES]);
		schedule_work(&cc->rx_work);
	} else {
		ring_bell(cc, CH_STOP_YOURSELF);
	}
	return 0;
}

static int channel_queue(u16 channel)
{
	switch (channel) {
	case CH_CONTROL_TX:
	case CH_SYSTEM_TX:
		return 0;
	case CH_RPC_TX:
		return 1;
	case CH_FILES_TX:
		return QUEUE_FILES;
	case CH_AT_TX:
		return 5;
	default:
		return -EINVAL;
	}
}

/*
 * Send @msg, which begins with a header. This fills in the channel and the
 * sequence number, the caller the rest. Returns -EAGAIN if the ring is full
 * and -EPIPE if the modem does not run.
 */
int mtk_ccci_send(struct mtk_ccci *cc, u16 channel, void *msg, size_t len)
{
	int ret, queue = channel_queue(channel);
	struct mtk_ccci_hdr *hdr = msg;
	u16 seq;

	if (queue < 0 || len < MTK_CCCI_HDR_LEN)
		return -EINVAL;

	guard(spinlock_irqsave)(&cc->tx_lock);
	if (!cc->tx_on)
		return -EPIPE;
	/* The modem checks the numbers of messages with the top bit. It gets the
	 * ones to its file and RPC tasks in any order once it has started.
	 */
	seq = cc->tx_seq[channel] & 0x7fff;
	if (READ_ONCE(cc->state) != MTK_CCCI_READY ||
	    (channel != CH_FILES_TX && channel != CH_RPC_TX))
		seq |= BIT(15);
	hdr->channel = cpu_to_le16(channel);
	hdr->seq = cpu_to_le16(seq);
	ret = mtk_ccci_ring_write(&cc->ring[queue], msg, len);
	if (ret) {
		if (ret != -EAGAIN)
			dev_err_ratelimited(cc->dev, "cannot send on queue %d: %d, ring %*ph\n",
					    queue, ret, 32, cc->ring[queue].base);
		return ret;
	}
	cc->tx_seq[channel]++;
	ring_bell(cc, queue);
	return 0;
}

/* Files and AT have readers that may be slow. Leave their messages in the ring. */
static bool queue_ready(struct mtk_ccci *cc, int queue)
{
	return queue != QUEUE_FILES || mtk_ccci_files_ready(cc);
}

/* A reader has room again. */
void mtk_ccci_kick(struct mtk_ccci *cc)
{
	guard(spinlock_irqsave)(&cc->tx_lock);
	if (cc->tx_on)
		schedule_work(&cc->rx_work);
}

static void rx_work(struct work_struct *work)
{
	struct mtk_ccci *cc = container_of(work, struct mtk_ccci, rx_work);
	ssize_t len;
	int i, tries;

	for (i = 0; i < MTK_CCCI_QUEUES; i++) {
		if (!cc->ring[i].rx_len || test_bit(i, &cc->broken))
			continue;
		len = -ENODATA;
		tries = 0;
		while (READ_ONCE(cc->tx_on) && queue_ready(cc, i)) {
			len = mtk_ccci_ring_read(&cc->ring[i], cc->rx_msg, sizeof(cc->rx_msg));
			if (len > 0) {
				mtk_ccci_receive(cc, cc->rx_msg, len);
				tries = 0;
			} else if (len != -EBADMSG || ++tries > RX_TRIES) {
				break;
			} else {
				/* The modem may be in the middle of a change. */
				usleep_range(500, 1000);
			}
		}
		if (len < 0 && len != -ENODATA) {
			/* Whoever waits for this queue would wait for ever. */
			dev_err(cc->dev, "queue %d is damaged: %zd\n", i, len);
			__set_bit(i, &cc->broken);
			scoped_guard(spinlock_irqsave, &cc->irq_lock)
				set_result(cc, MTK_CCCI_FAILED);
			schedule_work(&cc->crash_work);
		}
	}
}

int mtk_ccci_ccif_start(struct mtk_ccci *cc)
{
	void __iomem *sram = cc->ap + CCIF_SRAM;
	int i, ret;

	/* Clears what is pending, but not the SRAM. */
	ret = reset_control_reset(cc->mailbox_reset);
	if (ret)
		return ret;
	for (i = 0; i < CCIF_SRAM_WORDS; i++) {
		writel(0, sram + i * 4);
		writel(0, cc->md + CCIF_SRAM + i * 4);
	}
	writel(CCIF_DBG_MAGIC, sram + (CCIF_SRAM_WORDS - 3) * 4);
	writel(mtk_ccci_nc_modem_addr(cc->area[MTK_CCCI_NC].phys, MTK_CCCI_NC_DBG),
	       sram + (CCIF_SRAM_WORDS - 2) * 4);
	writel(MTK_CCCI_NC_DBG_SIZE, sram + (CCIF_SRAM_WORDS - 1) * 4);

	cc->broken = 0;
	memset(cc->tx_seq, 0, sizeof(cc->tx_seq));
	enable_irq(cc->ccif_irq[0]);
	enable_irq(cc->ccif_irq[1]);
	return 0;
}

void mtk_ccci_ccif_stop(struct mtk_ccci *cc)
{
	scoped_guard(spinlock_irqsave, &cc->tx_lock)
		cc->tx_on = false;
	disable_irq(cc->ccif_irq[0]);
	disable_irq(cc->ccif_irq[1]);
	cancel_work_sync(&cc->rx_work);
	reset_control_reset(cc->mailbox_reset);
}

/* After a sleep; the mode is set again as in MediaTek's driver. */
void mtk_ccci_ccif_resume(struct mtk_ccci *cc)
{
	writel(CCIF_CON_ARB, cc->ap + CCIF_CON);
	mtk_ccci_kick(cc);
}

u32 mtk_ccci_ccif_pending(struct mtk_ccci *cc)
{
	return readl(cc->ap + CCIF_RCHNUM);
}

int mtk_ccci_ccif_init(struct mtk_ccci *cc)
{
	static const char * const names[] = { "ccif0", "ccif1" };
	struct platform_device *pdev = to_platform_device(cc->dev);
	int i, ret;

	spin_lock_init(&cc->tx_lock);
	INIT_WORK(&cc->rx_work, rx_work);
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		cc->ccif_irq[i] = platform_get_irq_byname(pdev, names[i]);
		if (cc->ccif_irq[i] < 0)
			return cc->ccif_irq[i];
		ret = devm_request_irq(cc->dev, cc->ccif_irq[i], ccif_irq, IRQF_NO_AUTOEN,
				       names[i], cc);
		if (ret)
			return dev_err_probe(cc->dev, ret, "cannot get interrupt %s\n", names[i]);
	}
	return 0;
}
