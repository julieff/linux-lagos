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
#include <linux/rtnetlink.h>
#include <linux/soc/mediatek/mtk-consys.h>

#include "mt7615.h"
#include "regs.h"

#define MT6768_LPCTL		0x7000

#define MT6768_MAX_FAILURES	3	/* within a minute */

struct mt6768_wmac {
	struct device *dev;
	struct mtk_consys *cs;
	struct mt7615_consys shared;
	int irq;

	bool suspended;			/* the queues are stopped for it */
	const struct mt76_bus_ops *bus;	/* while they stay so after it */

	struct mutex lock;		/* the next two */
	struct mt7615_dev *mt7615;	/* NULL while there is none to restart */
	bool failed;

	/* only for the restart */
	unsigned long failures[MT6768_MAX_FAILURES];
	unsigned int n_failures;
	struct mt76_queue_regs no_regs;
};

static void mt6768_wmac_failed(void *priv)
{
	struct mt6768_wmac *wmac = priv;

	guard(mutex)(&wmac->lock);
	wmac->failed = true;
	if (wmac->mt7615)
		mt6768_mcu_failed(wmac->mt7615);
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

static void mt6768_wmac_stop_queues(struct mt7615_dev *dev,
				    struct mt6768_wmac *wmac)
{
	int i;

	disable_irq(wmac->irq);
	tasklet_kill(&dev->mt76.irq_tasklet);
	mt76_worker_disable(&dev->mt76.tx_worker);
	napi_disable(&dev->mt76.tx_napi);
	mt76_for_each_q_rx(&dev->mt76, i)
		napi_disable(&dev->mt76.napi[i]);
	/* the last polls may have started it again */
	tasklet_kill(&dev->mt76.irq_tasklet);
	cancel_work_sync(&dev->pm.wake_work);
}

static void mt6768_wmac_enable_queues(struct mt7615_dev *dev)
{
	int i;

	mt76_worker_enable(&dev->mt76.tx_worker);
	mt76_for_each_q_rx(&dev->mt76, i)
		napi_enable(&dev->mt76.napi[i]);
	napi_enable(&dev->mt76.tx_napi);
}

static void mt6768_wmac_start_queues(struct mt7615_dev *dev,
				     struct mt6768_wmac *wmac)
{
	int i;

	mt6768_wmac_enable_queues(dev);
	enable_irq(wmac->irq);

	/* for what has come in between */
	local_bh_disable();
	mt76_for_each_q_rx(&dev->mt76, i)
		napi_schedule(&dev->mt76.napi[i]);
	napi_schedule(&dev->mt76.tx_napi);
	local_bh_enable();
}

/* Without power the registers must not be used. */
static u32 mt6768_off_rr(struct mt76_dev *mdev, u32 offset)
{
	return 0;
}

static void mt6768_off_wr(struct mt76_dev *mdev, u32 offset, u32 val)
{
}

static u32 mt6768_off_rmw(struct mt76_dev *mdev, u32 offset, u32 mask, u32 val)
{
	return 0;
}

static void mt6768_off_write_copy(struct mt76_dev *mdev, u32 offset,
				  const void *data, int len)
{
}

static void mt6768_off_read_copy(struct mt76_dev *mdev, u32 offset, void *data,
				 int len)
{
	memset(data, 0, len);
}

static int mt6768_off_wr_rp(struct mt76_dev *mdev, u32 base,
			    const struct mt76_reg_pair *rp, int len)
{
	return -EIO;
}

static int mt6768_off_rd_rp(struct mt76_dev *mdev, u32 base,
			    struct mt76_reg_pair *rp, int len)
{
	return -EIO;
}

static const struct mt76_bus_ops mt6768_off_bus_ops = {
	.rr = mt6768_off_rr,
	.wr = mt6768_off_wr,
	.rmw = mt6768_off_rmw,
	.write_copy = mt6768_off_write_copy,
	.read_copy = mt6768_off_read_copy,
	.wr_rp = mt6768_off_wr_rp,
	.rd_rp = mt6768_off_rd_rp,
	.type = MT76_BUS_MMIO,
};

/* The interface stays, but cannot be used until the driver is bound again. */
static void mt6768_wmac_give_up(struct mt7615_dev *dev,
				struct mt6768_wmac *wmac)
{
	struct mt76_queue_regs __iomem *regs =
		(__force struct mt76_queue_regs __iomem *)&wmac->no_regs;
	int i;

	dev->mt76.bus = &mt6768_off_bus_ops;
	for (i = 0; i < ARRAY_SIZE(dev->mphy.q_tx); i++)
		if (dev->mphy.q_tx[i])
			dev->mphy.q_tx[i]->regs = regs;
	for (i = 0; i < ARRAY_SIZE(dev->mt76.q_mcu); i++)
		if (dev->mt76.q_mcu[i])
			dev->mt76.q_mcu[i]->regs = regs;
	mt76_for_each_q_rx(&dev->mt76, i)
		dev->mt76.q_rx[i].regs = regs;

	atomic_set(&dev->mt76.bus_hung, true);
	mtk_consys_func_off(wmac->cs, MTK_CONSYS_WIFI);
	/* without the interrupt nothing runs in them */
	mt6768_wmac_enable_queues(dev);

	dev_err(wmac->dev, "the chip keeps failing, Wi-Fi stays off\n");
}

/* Called for each failure. */
static bool mt6768_wmac_too_many(struct mt6768_wmac *wmac)
{
	unsigned int n = wmac->n_failures++;
	unsigned long *slot = &wmac->failures[n % MT6768_MAX_FAILURES];
	unsigned long first;

	*slot = jiffies;
	if (n + 1 < MT6768_MAX_FAILURES)
		return false;
	first = wmac->failures[(n + 1) % MT6768_MAX_FAILURES];
	return time_before(jiffies, first + 60 * HZ);
}

static int mt6768_wmac_power_cycle(struct mt7615_dev *dev,
				   struct mt6768_wmac *wmac)
{
	int err;

	mtk_consys_func_off(wmac->cs, MTK_CONSYS_WIFI);
	/* From here on it tells of new failures. */
	atomic_set(&dev->mt76.bus_hung, false);
	err = mtk_consys_func_on(wmac->cs, MTK_CONSYS_WIFI,
				 &mt6768_wmac_consys_ops, wmac);
	if (err)
		return err;
	err = mt6768_wmac_own(dev->mt76.mmio.regs);
	if (err)
		return err;

	mt76_wr(dev, MT_INT_SOURCE_CSR, ~0);
	mt76_wr(dev, MT_CONN_HIF_ON_IRQ_ENA, 1);
	mt7615_dma_restart(dev);
	skb_queue_purge(&dev->mt76.mcu.res_q);
	return 0;
}

/* The chip has power, but may not do anything any more. */
static void mt6768_wmac_stop_all(struct mt7615_dev *dev,
				 struct mt6768_wmac *wmac)
{
	mt6768_wmac_stop_queues(dev, wmac);
	mt76_clear(dev, MT_WPDMA_GLO_CFG, MT_WPDMA_GLO_CFG_TX_DMA_EN |
					  MT_WPDMA_GLO_CFG_RX_DMA_EN);
	usleep_range(1000, 2000);
}

/* If it fails the chip may be without power: do not touch its registers. */
static int mt6768_wmac_try_restart(struct mt7615_dev *dev,
				   struct mt6768_wmac *wmac)
{
	int err;

	err = mt6768_wmac_power_cycle(dev, wmac);
	if (err)
		return err;

	clear_bit(MT76_MCU_RESET, &dev->mphy.state);
	mt6768_wmac_start_queues(dev, wmac);
	err = mt7615_mcu_init(dev);
	if (!err) {
		mt7615_init_work(dev);
		if (!atomic_read(&dev->mt76.bus_hung))
			return 0;
		err = -EIO;
	}
	clear_bit(MT76_STATE_MCU_RUNNING, &dev->mphy.state);
	dev->pm.enable = false;
	set_bit(MT76_MCU_RESET, &dev->mphy.state);
	mt6768_wmac_stop_all(dev, wmac);
	return err;
}

/* mac80211 sets everything up again afterwards. */
static void mt6768_wmac_forget(struct mt7615_dev *dev)
{
	struct cfg80211_scan_info info = { .aborted = true };
	struct mt76_wcid *global = &dev->mt76.global_wcid;
	struct ieee80211_scan_request *rest = dev->phy.scan_rest;

	WRITE_ONCE(dev->phy.scan_rest, NULL);
	kfree(rest);
	if (test_and_clear_bit(MT76_HW_SCANNING, &dev->mphy.state))
		ieee80211_scan_completed(mt76_hw(dev), &info);

	guard(mutex)(&dev->mt76.mutex);
	clear_bit(MT76_STATE_RUNNING, &dev->mphy.state);
	dev->omac_mask = 0;
	dev->phy.omac_mask = 0;
	mt76_reset_device(&dev->mt76);

	/* the first one is free again */
	global->idx = mt76_wcid_alloc(dev->mt76.wcid_mask, MT7615_WTBL_STA - 1);
	rcu_assign_pointer(dev->mt76.wcid[global->idx], global);
}

/*
 * The new firmware numbers the packets from the start again, which the other
 * side takes for a replay: only a new connection helps.
 */
static void mt6768_wmac_disconnect(void *priv, u8 *mac,
				   struct ieee80211_vif *vif)
{
	if (vif->type == NL80211_IFTYPE_STATION)
		ieee80211_hw_restart_disconnect(vif);
}

/* The chip or its Wi-Fi firmware does not answer any more. */
static void mt6768_wmac_restart(struct work_struct *work)
{
	struct mt7615_dev *dev = container_of(work, struct mt7615_dev,
					      reset_work);
	struct mt6768_wmac *wmac = container_of(dev->consys, struct mt6768_wmac,
						shared);
	struct ieee80211_hw *hw = mt76_hw(dev);
	int err;

	/* Another run may have taken care of it already. */
	if (!dev->mcu_pretend && (!atomic_read(&dev->mt76.bus_hung) ||
				  dev->mt76.bus == &mt6768_off_bus_ops))
		return;

	dev_warn(wmac->dev, "no answer, restarting the chip\n");

	set_bit(MT76_RESET, &dev->mphy.state);
	set_bit(MT76_MCU_RESET, &dev->mphy.state);
	wake_up(&dev->mt76.mcu.wait);
	flush_work(&dev->mcu_work);

	wiphy_lock(hw->wiphy);
	ieee80211_stop_queues(hw);
	atomic_set(&dev->mt76.bus_hung, true);
	dev->mcu_pretend = false;

	dev->pm.enable = false;
	dev->pm.suspended = true;
	cancel_delayed_work_sync(&dev->pm.ps_work);
	cancel_work_sync(&dev->pm.wake_work);
	clear_bit(MT76_STATE_PM, &dev->mphy.state);
	clear_bit(MT76_STATE_MCU_RUNNING, &dev->mphy.state);
	wake_up(&dev->pm.wait);
	mt76_connac_free_pending_tx_skbs(&dev->pm, NULL);

	cancel_delayed_work_sync(&dev->mphy.mac_work);
	cancel_delayed_work_sync(&dev->phy.scan_work);
	timer_delete_sync(&dev->phy.roc_timer);
	cancel_work_sync(&dev->phy.roc_work);

	/* lock/unlock all queues to ensure that no tx is pending */
	mt76_txq_schedule_all(&dev->mphy);
	if (wmac->suspended) {
		wmac->suspended = false;
		dev->mt76.bus = wmac->bus;
	} else {
		mt6768_wmac_stop_all(dev, wmac);
	}

	do {
		if (mt6768_wmac_too_many(wmac)) {
			mt6768_wmac_give_up(dev, wmac);
			break;
		}
		err = mt6768_wmac_try_restart(dev, wmac);
		if (err)
			dev_err(wmac->dev, "restart failed: %d\n", err);
	} while (err);

	mt6768_wmac_forget(dev);
	dev->pm.suspended = false;
	if (dev->mt76.bus == &mt6768_off_bus_ops) {
		wiphy_unlock(hw->wiphy);
		rtnl_lock();
		cfg80211_shutdown_all_interfaces(hw->wiphy);
		rtnl_unlock();
		return;
	}

	clear_bit(MT76_RESET, &dev->mphy.state);
	ieee80211_wake_queues(hw);
	ieee80211_restart_hw(hw);
	ieee80211_iterate_active_interfaces(hw, IEEE80211_IFACE_ITER_RESUME_ALL,
					    mt6768_wmac_disconnect, NULL);
	wiphy_unlock(hw->wiphy);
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
	wmac->shared.restart = mt6768_wmac_restart;
	ret = devm_mutex_init(dev, &wmac->lock);
	if (ret)
		return ret;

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

	scoped_guard(mutex, &wmac->lock) {
		wmac->mt7615 = platform_get_drvdata(pdev);
		if (wmac->failed)
			mt6768_mcu_failed(wmac->mt7615);
	}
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

	/* right after system sleep its queues may still be stopped */
	if (dev->mcu_pretend)
		flush_work(&dev->reset_work);

	scoped_guard(mutex, &wmac->lock)
		wmac->mt7615 = NULL;

	mt7615_unregister_device(dev);
	devm_free_irq(&pdev->dev, wmac->irq, dev);
	mtk_consys_func_off(wmac->cs, MTK_CONSYS_WIFI);
}

/* A failure in the meantime is left in bus_hung. */
static void mt6768_wmac_allow_restart(struct mt7615_dev *dev)
{
	enable_work(&dev->reset_work);
	if (dev->mcu_pretend || atomic_read(&dev->mt76.bus_hung))
		queue_work(system_freezable_wq, &dev->reset_work);
}

/*
 * The chip cannot be restarted before the system is awake, but mac80211 sets it
 * up earlier. Let it, without a chip: after the restart it does so again.
 */
static void mt6768_wmac_pretend(struct mt7615_dev *dev,
				struct mt6768_wmac *wmac)
{
	wmac->bus = dev->mt76.bus;
	dev->mt76.bus = &mt6768_off_bus_ops;
	clear_bit(MT76_STATE_PM, &dev->mphy.state);
	set_bit(MT76_MCU_RESET, &dev->mphy.state);
	dev->mcu_pretend = true;
	atomic_set(&dev->mt76.bus_hung, false);
}

/* By now mac80211 has disconnected; it sets everything up again afterwards. */
static int mt6768_wmac_suspend(struct device *device)
{
	struct mt7615_dev *dev = dev_get_drvdata(device);
	struct mt6768_wmac *wmac = container_of(dev->consys, struct mt6768_wmac,
						shared);
	int err, left;

	/* The queues can be stopped only once. */
	disable_work_sync(&dev->reset_work);
	if (wmac->suspended || !mt7615_wait_for_mcu_init(dev))
		return 0;

	dev->pm.suspended = true;
	cancel_delayed_work_sync(&dev->pm.ps_work);

	if (atomic_read(&dev->mt76.bus_hung)) {
		mt6768_wmac_stop_queues(dev, wmac);
		wmac->suspended = true;
		return 0;
	}

	err = mt7615_mcu_set_drv_ctrl(dev);
	if (err)
		goto out;

	/* Otherwise the chip would stay awake. */
	if (read_poll_timeout(READ_ONCE, left, !left, 1000,
			      200 * USEC_PER_MSEC, false, dev->mt76.token_count))
		dev_warn(device, "%d frames not sent before sleep\n", left);

	mt6768_wmac_stop_queues(dev, wmac);

	err = mt7615_mcu_set_fw_ctrl(dev);
	if (!err) {
		wmac->suspended = true;
		return 0;
	}

	mt6768_wmac_start_queues(dev, wmac);
out:
	dev->pm.suspended = false;
	mt6768_wmac_allow_restart(dev);
	return err;
}

static int mt6768_wmac_resume(struct device *device)
{
	struct mt7615_dev *dev = dev_get_drvdata(device);
	struct mt6768_wmac *wmac = container_of(dev->consys, struct mt6768_wmac,
						shared);

	if (wmac->suspended && !dev->mcu_pretend) {
		if (atomic_read(&dev->mt76.bus_hung) ||
		    mt7615_mcu_set_drv_ctrl(dev)) {
			mt6768_wmac_pretend(dev, wmac);
		} else {
			wmac->suspended = false;
			mt6768_wmac_start_queues(dev, wmac);
			dev->pm.suspended = false;
		}
	}

	mt6768_wmac_allow_restart(dev);
	return 0;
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
