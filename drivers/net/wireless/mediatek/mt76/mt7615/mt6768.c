// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * The Wi-Fi built into MediaTek MT6768. The connectivity driver (mtk-consys)
 * powers the chip and switches its Wi-Fi function on; from then on it works
 * like an MT7663 whose registers and memory the host can reach directly.
 */

#include <linux/dma-mapping.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/soc/mediatek/mtk-consys.h>

#include "mt7615.h"
#include "regs.h"

#define MT6768_LPCTL		0x7000

struct mt6768_wmac {
	struct device *dev;
	struct mtk_consys *cs;
	struct mt7615_consys shared;
	int irq;
};

static void mt6768_wmac_failed(void *priv)
{
	struct mt6768_wmac *wmac = priv;

	dev_err(wmac->dev, "the chip failed, Wi-Fi is off\n");
}

static const struct mtk_consys_ops mt6768_wmac_consys_ops = {
	.failed = mt6768_wmac_failed,
};

/* Until the host owns the chip, other registers must not be used. */
static int mt6768_wmac_own(void __iomem *base)
{
	u32 val;

	writel(MT_CFG_LPCR_HOST_DRV_OWN, base + MT6768_LPCTL);
	return readl_poll_timeout(base + MT6768_LPCTL, val,
				  !(val & MT_CFG_LPCR_HOST_FW_OWN), 1000,
				  1000 * USEC_PER_MSEC);
}

static int mt6768_wmac_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6768_wmac *wmac;
	void __iomem *base;
	phys_addr_t mem;
	int ret;

	wmac = devm_kzalloc(dev, sizeof(*wmac), GFP_KERNEL);
	if (!wmac)
		return -ENOMEM;
	wmac->dev = dev;

	wmac->cs = devm_mtk_consys_get(dev);
	if (IS_ERR(wmac->cs))
		return dev_err_probe(dev, PTR_ERR(wmac->cs),
				     "no connectivity chip\n");
	mem = mtk_consys_mem(wmac->cs, &wmac->shared.size);
	wmac->shared.mem = devm_ioremap_wc(dev, mem, wmac->shared.size);
	if (!wmac->shared.mem)
		return -ENOMEM;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);
	wmac->irq = platform_get_irq(pdev, 0);
	if (wmac->irq < 0)
		return wmac->irq;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	ret = mtk_consys_func_on(wmac->cs, MTK_CONSYS_WIFI,
				 &mt6768_wmac_consys_ops, wmac);
	if (ret)
		return dev_err_probe(dev, ret, "cannot switch Wi-Fi on\n");

	ret = mt6768_wmac_own(base);
	if (ret) {
		dev_err(dev, "the chip does not hand over control\n");
		goto err_off;
	}

	ret = mt7615_mmio_probe(dev, base, wmac->irq, mt7663e_reg_map,
				&wmac->shared);
	if (ret)
		goto err_off;
	return 0;

err_off:
	mtk_consys_func_off(wmac->cs, MTK_CONSYS_WIFI);
	return ret;
}

static void mt6768_wmac_remove(struct platform_device *pdev)
{
	struct mt7615_dev *dev = platform_get_drvdata(pdev);
	struct mt6768_wmac *wmac = container_of(dev->consys, struct mt6768_wmac,
						shared);

	mt7615_unregister_device(dev);
	devm_free_irq(&pdev->dev, wmac->irq, dev);
	mtk_consys_func_off(wmac->cs, MTK_CONSYS_WIFI);
}

static const struct of_device_id mt6768_wmac_of_match[] = {
	{ .compatible = "mediatek,mt6768-wmac" },
	{}
};
MODULE_DEVICE_TABLE(of, mt6768_wmac_of_match);

static struct platform_driver mt6768_wmac_driver = {
	.driver = {
		.name = "mt6768-wmac",
		.of_match_table = mt6768_wmac_of_match,
	},
	.probe = mt6768_wmac_probe,
	.remove = mt6768_wmac_remove,
};
module_platform_driver(mt6768_wmac_driver);

MODULE_FIRMWARE(MT6768_FIRMWARE);
MODULE_DESCRIPTION("MediaTek MT6768 built-in Wi-Fi");
MODULE_LICENSE("Dual BSD/GPL");
