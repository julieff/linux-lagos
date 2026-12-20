// SPDX-License-Identifier: GPL-2.0
//
// mt6358-accdet.c  --  MT6358 headset plug detection (ACCDET)
//
// Minimal driver: reports "headphone" and "headset with microphone" to an
// ASoC jack. Buttons, water detection and the AUXADC calibration of the
// vendor driver are not implemented.
//
// The register sequence follows MediaTek's mt6358-accdet driver.

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <sound/jack.h>
#include <sound/soc.h>

#include "mt6358-accdet.h"

/* audio top: clock, reset */
#define AUD_TOP_CKPDN_CON0		0x220c
#define   ACCDET_CK_PDN			BIT(0)
#define AUD_TOP_RST_CON0		0x2220
#define   ACCDET_RST			BIT(1)

/* analog front end */
#define AUDENC_ANA_CON6			0x2394
#define   AUDSPARE_FAST_DISCHARGE	(BIT(5) | BIT(6))
#define AUDENC_ANA_CON10		0x239c
#define   MICBIAS1_VREF_MASK		GENMASK(6, 4)
#define   MICBIAS1_LOWPEN		BIT(2)
#define AUDENC_ANA_CON11		0x239e
#define   ACCDET_MODE_ACC		0x0807

/* accdet block */
#define ACCDET_CON1			0x250a
#define   ACCDET_EN			BIT(0)
#define   ACCDET_SEQ_INIT		BIT(1)
#define ACCDET_CON2			0x250c
#define   ACCDET_CMP_PWM_EN		GENMASK(2, 0)
#define   ACCDET_EINT0_PWM_EN		BIT(3)
#define   ACCDET_CMP_PWM_IDLE		GENMASK(10, 8)
#define   ACCDET_EINT0_PWM_IDLE		BIT(11)
#define ACCDET_PWM_WIDTH		0x250e
#define ACCDET_PWM_THRESH		0x2510
#define ACCDET_RISE_DELAY		0x2512
#define ACCDET_DEBOUNCE0		0x2514
#define ACCDET_DEBOUNCE1		0x2516
#define ACCDET_DEBOUNCE3		0x251a
#define ACCDET_DEBOUNCE4		0x251c
#define ACCDET_IRQ			0x2520
#define   ACCDET_IRQ_PENDING		BIT(0)
#define   ACCDET_EINT0_IRQ_PENDING	BIT(2)
#define   ACCDET_IRQ_CLR		BIT(8)
#define   ACCDET_EINT0_IRQ_CLR		BIT(10)
#define   ACCDET_EINT0_IRQ_POLARITY	BIT(14)
#define ACCDET_MEM_IN			0x2524
#define   ACCDET_MEM_IN_AB		GENMASK(7, 6)
#define ACCDET_CON15			0x2526
#define   ACCDET_EINT0_DEBOUNCE		GENMASK(6, 3)
#define   ACCDET_EINT0_PWM_THRESH	0x0600
#define   ACCDET_EINT0_PWM_WIDTH	0x2000
#define ACCDET_CON24			0x2538
#define   ACCDET_HWMODE_SEL		BIT(2)
#define   ACCDET_FAST_DISCHARGE		BIT(4)

#define EINT_DEBOUNCE_PLUG_IN		0x0e	/* about 256 ms */
#define EINT_DEBOUNCE_PLUG_OUT		0x01

#define AB_HEADPHONE			0
#define AB_HEADSET			1
#define AB_NOTHING			3

/* timing of the stock board (debounce counts are 1/32768 s) */
#define PWM_WIDTH			0x500
#define PWM_THRESH			0x500
#define FALL_DELAY			1
#define RISE_DELAY			0x1f0
#define DEBOUNCE0			0x800
#define DEBOUNCE1			0x800
#define DEBOUNCE3			0x20
#define DEBOUNCE4			0x44
#define MICBIAS_VREF			6	/* 2.7 V */

#define IRQ_CLEAR_TIMEOUT_US		400

struct mt6358_accdet {
	struct device *dev;
	struct regmap *regmap;
	struct snd_soc_jack *jack;
	struct mutex lock;
	bool plugged;
	unsigned int jack_type;
};

static void accdet_report(struct mt6358_accdet *priv)
{
	if (priv->jack)
		snd_soc_jack_report(priv->jack, priv->jack_type,
				    SND_JACK_HEADSET);
}

static void accdet_clear_irq(struct mt6358_accdet *priv, u32 pending, u32 clr)
{
	unsigned int val;

	regmap_update_bits(priv->regmap, ACCDET_IRQ, clr, clr);
	regmap_read_poll_timeout(priv->regmap, ACCDET_IRQ, val,
				 !(val & pending), 1, IRQ_CLEAR_TIMEOUT_US);
	regmap_update_bits(priv->regmap, ACCDET_IRQ, clr, 0);
}

/* Debounce and sequencer set-up, done at each plug-in. */
static void accdet_start_sequencer(struct mt6358_accdet *priv)
{
	struct regmap *map = priv->regmap;

	regmap_update_bits(map, ACCDET_CON1, ACCDET_SEQ_INIT, ACCDET_SEQ_INIT);
	usleep_range(2000, 3000);
	regmap_update_bits(map, ACCDET_CON1, ACCDET_SEQ_INIT, 0);
	usleep_range(1000, 1500);

	regmap_write(map, ACCDET_DEBOUNCE0, DEBOUNCE0);
	regmap_write(map, ACCDET_DEBOUNCE1, DEBOUNCE1);
	regmap_write(map, ACCDET_DEBOUNCE3, DEBOUNCE3);
	regmap_write(map, ACCDET_DEBOUNCE4, DEBOUNCE4);
}

static void accdet_plug_in(struct mt6358_accdet *priv)
{
	struct regmap *map = priv->regmap;

	accdet_start_sequencer(priv);
	regmap_update_bits(map, ACCDET_CON2,
			   ACCDET_CMP_PWM_IDLE | ACCDET_EINT0_PWM_IDLE,
			   ACCDET_CMP_PWM_IDLE | ACCDET_EINT0_PWM_IDLE);
	regmap_update_bits(map, ACCDET_CON2, ACCDET_CMP_PWM_EN,
			   ACCDET_CMP_PWM_EN);
	regmap_update_bits(map, ACCDET_CON1, ACCDET_EN, ACCDET_EN);
}

static void accdet_plug_out(struct mt6358_accdet *priv)
{
	struct regmap *map = priv->regmap;

	regmap_update_bits(map, ACCDET_CON2, ACCDET_CMP_PWM_IDLE, 0);

	/* let a pending cable-type interrupt finish before switching off */
	accdet_clear_irq(priv, ACCDET_IRQ_PENDING, ACCDET_IRQ_CLR);
	regmap_write(map, ACCDET_DEBOUNCE0, DEBOUNCE0);
	regmap_write(map, ACCDET_DEBOUNCE3, DEBOUNCE3);
	regmap_update_bits(map, ACCDET_CON1, ACCDET_EN, 0);
	regmap_update_bits(map, ACCDET_CON2, ACCDET_CMP_PWM_EN, 0);

	priv->jack_type = 0;
}

static irqreturn_t accdet_eint_irq(int irq, void *data)
{
	struct mt6358_accdet *priv = data;
	struct regmap *map = priv->regmap;
	unsigned int val;

	regmap_read(map, ACCDET_IRQ, &val);
	if (!(val & ACCDET_EINT0_IRQ_PENDING))
		return IRQ_NONE;

	mutex_lock(&priv->lock);

	/*
	 * The line is level triggered, low while a plug is in: after each
	 * event listen for the opposite level. Insertion is debounced for a long time, removal
	 * for a short one, and the debounce set here is the one for the
	 * event that comes next.
	 */
	if (!priv->plugged) {
		regmap_update_bits(map, ACCDET_IRQ, ACCDET_EINT0_IRQ_POLARITY,
				   ACCDET_EINT0_IRQ_POLARITY);
		regmap_update_bits(map, ACCDET_CON15, ACCDET_EINT0_DEBOUNCE,
				   EINT_DEBOUNCE_PLUG_OUT << 3);
	} else {
		regmap_update_bits(map, ACCDET_IRQ, ACCDET_EINT0_IRQ_POLARITY, 0);
		regmap_update_bits(map, ACCDET_CON15, ACCDET_EINT0_DEBOUNCE,
				   EINT_DEBOUNCE_PLUG_IN << 3);
	}
	accdet_clear_irq(priv, ACCDET_EINT0_IRQ_PENDING, ACCDET_EINT0_IRQ_CLR);

	priv->plugged = !priv->plugged;
	if (priv->plugged) {
		accdet_plug_in(priv);
	} else {
		accdet_plug_out(priv);
		accdet_report(priv);
	}
	dev_dbg(priv->dev, "plug %s\n", priv->plugged ? "in" : "out");

	mutex_unlock(&priv->lock);
	return IRQ_HANDLED;
}

static irqreturn_t accdet_irq(int irq, void *data)
{
	struct mt6358_accdet *priv = data;
	struct regmap *map = priv->regmap;
	unsigned int val, ab;

	regmap_read(map, ACCDET_IRQ, &val);
	if (!(val & ACCDET_IRQ_PENDING))
		return IRQ_NONE;

	mutex_lock(&priv->lock);

	regmap_update_bits(map, ACCDET_IRQ, ACCDET_IRQ_CLR, ACCDET_IRQ_CLR);
	regmap_read(map, ACCDET_MEM_IN, &val);
	ab = FIELD_GET(ACCDET_MEM_IN_AB, val);
	accdet_clear_irq(priv, ACCDET_IRQ_PENDING, ACCDET_IRQ_CLR);

	if (priv->plugged) {
		switch (ab) {
		case AB_HEADSET:
			priv->jack_type = SND_JACK_HEADSET;
			break;
		case AB_HEADPHONE:
			/* a button press on a headset reads the same */
			if (!priv->jack_type)
				priv->jack_type = SND_JACK_HEADPHONE;
			break;
		default:
			break;
		}
		accdet_report(priv);
	}
	dev_dbg(priv->dev, "state %u, jack 0x%x\n", ab, priv->jack_type);

	mutex_unlock(&priv->lock);
	return IRQ_HANDLED;
}

static void accdet_hw_init(struct mt6358_accdet *priv)
{
	struct regmap *map = priv->regmap;

	/* clock on, reset the block */
	regmap_update_bits(map, AUD_TOP_CKPDN_CON0, ACCDET_CK_PDN, 0);
	regmap_update_bits(map, AUD_TOP_RST_CON0, ACCDET_RST, ACCDET_RST);
	regmap_update_bits(map, AUD_TOP_RST_CON0, ACCDET_RST, 0);

	accdet_start_sequencer(priv);
	regmap_update_bits(map, ACCDET_CON15, ACCDET_EINT0_DEBOUNCE,
			   EINT_DEBOUNCE_PLUG_IN << 3);

	regmap_write(map, ACCDET_PWM_WIDTH, PWM_WIDTH - 1);
	regmap_write(map, ACCDET_PWM_THRESH, PWM_THRESH - 1);
	regmap_write(map, ACCDET_RISE_DELAY, FALL_DELAY << 15 | RISE_DELAY);

	/* microphone bias and the "ACC" headset mode */
	regmap_update_bits(map, AUDENC_ANA_CON10,
			   MICBIAS1_VREF_MASK | MICBIAS1_LOWPEN,
			   FIELD_PREP(MICBIAS1_VREF_MASK, MICBIAS_VREF) |
			   MICBIAS1_LOWPEN);
	regmap_update_bits(map, AUDENC_ANA_CON11, ACCDET_MODE_ACC,
			   ACCDET_MODE_ACC);
	regmap_update_bits(map, AUDENC_ANA_CON6, AUDSPARE_FAST_DISCHARGE,
			   AUDSPARE_FAST_DISCHARGE);

	/* the plug detect line: PWM sampling, software controlled */
	regmap_update_bits(map, ACCDET_CON15,
			   ACCDET_EINT0_PWM_THRESH | ACCDET_EINT0_PWM_WIDTH,
			   ACCDET_EINT0_PWM_THRESH | ACCDET_EINT0_PWM_WIDTH);
	regmap_update_bits(map, ACCDET_CON2,
			   ACCDET_EINT0_PWM_EN | ACCDET_EINT0_PWM_IDLE,
			   ACCDET_EINT0_PWM_EN | ACCDET_EINT0_PWM_IDLE);
	regmap_update_bits(map, ACCDET_CON24,
			   ACCDET_HWMODE_SEL | ACCDET_FAST_DISCHARGE,
			   ACCDET_FAST_DISCHARGE);

	/* the line is low while a plug is in, so wait for low (the reset value) */

	/* only the plug detection runs until something is plugged in */
	regmap_write(map, ACCDET_CON1, BIT(2));
}

/**
 * mt6358_accdet_enable_jack_detect - report plug events to an ASoC jack
 * @dev: the accdet device
 * @jack: jack that gets SND_JACK_HEADPHONE or SND_JACK_HEADSET
 */
int mt6358_accdet_enable_jack_detect(struct device *dev,
				     struct snd_soc_jack *jack)
{
	struct mt6358_accdet *priv = dev_get_drvdata(dev);

	if (!priv)
		return -EPROBE_DEFER;

	mutex_lock(&priv->lock);
	priv->jack = jack;
	accdet_report(priv);
	mutex_unlock(&priv->lock);
	return 0;
}
EXPORT_SYMBOL_GPL(mt6358_accdet_enable_jack_detect);

static int mt6358_accdet_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct mt6358_accdet *priv;
	int irq, ret;

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = &pdev->dev;
	priv->regmap = chip->regmap;
	mutex_init(&priv->lock);

	accdet_hw_init(priv);

	irq = platform_get_irq_byname(pdev, "accdet_eint0");
	if (irq < 0)
		return irq;
	ret = devm_request_threaded_irq(&pdev->dev, irq, NULL, accdet_eint_irq,
					IRQF_ONESHOT, "accdet_eint0", priv);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "plug irq\n");

	irq = platform_get_irq_byname(pdev, "accdet_irq");
	if (irq < 0)
		return irq;
	ret = devm_request_threaded_irq(&pdev->dev, irq, NULL, accdet_irq,
					IRQF_ONESHOT, "accdet_irq", priv);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "cable irq\n");

	platform_set_drvdata(pdev, priv);
	return 0;
}

static const struct of_device_id mt6358_accdet_of_match[] = {
	{ .compatible = "mediatek,mt6358-accdet", },
	{}
};
MODULE_DEVICE_TABLE(of, mt6358_accdet_of_match);

static struct platform_driver mt6358_accdet_driver = {
	.driver = {
		.name = "mt6358-accdet",
		.of_match_table = mt6358_accdet_of_match,
	},
	.probe = mt6358_accdet_probe,
};
module_platform_driver(mt6358_accdet_driver);

MODULE_DESCRIPTION("MT6358 headset plug detection");
MODULE_LICENSE("GPL");
