// SPDX-License-Identifier: GPL-2.0-only
/*
 * CCIF, the mailbox between the host and the modem: 24 channels that raise an
 * interrupt on the other side, and 512 bytes of memory.
 */

#include <linux/bits.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/reset.h>

#include "mtk_ccci.h"

#define CCIF_RCHNUM		0x10
#define CCIF_ACK		0x14
#define CCIF_SRAM		0x100
#define CCIF_SRAM_WORDS		128

/* The last three words tell the modem where to leave its debug data. */
#define CCIF_DBG_MAGIC		0x7274626E

#define CH_SRAM			15		/* there is a message in the SRAM */
#define CH_CRASH		GENMASK(19, 16)

/* irq_lock is held. A start that is waiting ends here. */
static void set_result(struct mtk_ccci *cc, enum mtk_ccci_state state)
{
	bool starting = cc->state == MTK_CCCI_STARTING;

	if (starting || (cc->state == MTK_CCCI_HANDSHAKE1 && state == MTK_CCCI_FAILED))
		cc->state = state;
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

	for_each_set_bit(ch, &channels, MTK_CCCI_CHANNELS)
		cc->irqs[ch]++;
	if (channels & BIT(CH_SRAM))
		read_message(cc);
	if (channels & CH_CRASH)
		set_result(cc, MTK_CCCI_FAILED);
	return IRQ_HANDLED;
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

	enable_irq(cc->ccif_irq[0]);
	enable_irq(cc->ccif_irq[1]);
	return 0;
}

void mtk_ccci_ccif_stop(struct mtk_ccci *cc)
{
	disable_irq(cc->ccif_irq[0]);
	disable_irq(cc->ccif_irq[1]);
	reset_control_reset(cc->mailbox_reset);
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
