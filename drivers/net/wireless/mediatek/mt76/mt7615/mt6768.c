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

static void mt6768_wmac_restart_queues(struct mt7615_dev *dev,
				       struct mt6768_wmac *wmac)
{
	int i;

	mt76_worker_enable(&dev->mt76.tx_worker);
	mt76_for_each_q_rx(&dev->mt76, i)
		napi_enable(&dev->mt76.napi[i]);
	napi_enable(&dev->mt76.tx_napi);
	enable_irq(wmac->irq);

	/* for what has come in between */
	local_bh_disable();
	mt76_for_each_q_rx(&dev->mt76, i)
		napi_schedule(&dev->mt76.napi[i]);
	napi_schedule(&dev->mt76.tx_napi);
	local_bh_enable();
}

/* By now mac80211 has disconnected; it sets everything up again afterwards. */
static int mt6768_wmac_suspend(struct device *device)
{
	struct mt7615_dev *dev = dev_get_drvdata(device);
	struct mt6768_wmac *wmac = container_of(dev->consys, struct mt6768_wmac,
						shared);
	int i, err;

	if (!mt7615_wait_for_mcu_init(dev))
		return 0;

	dev->pm.suspended = true;
	cancel_delayed_work_sync(&dev->pm.ps_work);

	err = mt7615_mcu_set_drv_ctrl(dev);
	if (err) {
		dev->pm.suspended = false;
		return err;
	}

	disable_irq(wmac->irq);
	tasklet_kill(&dev->mt76.irq_tasklet);
	mt76_worker_disable(&dev->mt76.tx_worker);
	napi_disable(&dev->mt76.tx_napi);
	mt76_for_each_q_rx(&dev->mt76, i)
		napi_disable(&dev->mt76.napi[i]);
	cancel_work_sync(&dev->pm.wake_work);

	err = mt7615_mcu_set_fw_ctrl(dev);
	if (!err)
		return 0;

	mt6768_wmac_restart_queues(dev, wmac);
	dev->pm.suspended = false;
	return err;
}

static int mt6768_wmac_resume(struct device *device)
{
	struct mt7615_dev *dev = dev_get_drvdata(device);
	struct mt6768_wmac *wmac = container_of(dev->consys, struct mt6768_wmac,
						shared);
	int err;

	if (!mt7615_wait_for_mcu_init(dev))
		return 0;

	err = mt7615_mcu_set_drv_ctrl(dev);
	mt6768_wmac_restart_queues(dev, wmac);
	dev->pm.suspended = false;

	return err;
}

static DEFINE_SIMPLE_DEV_PM_OPS(mt6768_wmac_pm_ops, mt6768_wmac_suspend,
				mt6768_wmac_resume);

static const struct of_device_id mt6768_wmac_of_match[] = {
	{ .compatible = "mediatek,mt6768-wmac" },
	{}
};
MODULE_DEVICE_TABLE(of, mt6768_wmac_of_match);

static struct platform_driver mt6768_wmac_driver = {
	.driver = {
		.name = "mt6768-wmac",
		.of_match_table = mt6768_wmac_of_match,
		.pm = pm_sleep_ptr(&mt6768_wmac_pm_ops),
	},
	.probe = mt6768_wmac_probe,
	.remove = mt6768_wmac_remove,
};
module_platform_driver(mt6768_wmac_driver);

MODULE_FIRMWARE(MT6768_FIRMWARE);
MODULE_DESCRIPTION("MediaTek MT6768 built-in Wi-Fi");
MODULE_LICENSE("Dual BSD/GPL");
