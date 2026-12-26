/* SPDX-License-Identifier: GPL-2.0-only */
/* What the Bluetooth and Wi-Fi drivers need from the MT6768 connectivity chip */
#ifndef __LINUX_SOC_MEDIATEK_MTK_CONSYS_H
#define __LINUX_SOC_MEDIATEK_MTK_CONSYS_H

#include <linux/types.h>

struct auxiliary_device;
struct device;
struct mtk_consys;

/* The numbers are the firmware's. */
enum mtk_consys_func {
	MTK_CONSYS_BT = 0,
	MTK_CONSYS_WIFI = 3,
};

/*
 * What the chip driver tells the user of a function, from the moment the
 * function is being switched on until mtk_consys_func_off() is called. All are
 * optional. They may sleep but must not call back into the chip driver.
 */
struct mtk_consys_ops {
	/*
	 * The chip is gone, and the function with it. Switch it off, then on.
	 * Until Wi-Fi is switched off its registers can still be reached.
	 */
	void (*failed)(void *priv);
	/* Bluetooth data. Packets may be split or joined. */
	void (*bt_recv)(void *priv, const u8 *data, size_t len);
	/* Try again after an -EAGAIN. */
	void (*bt_tx_ready)(void *priv);
};

/* The chip behind an auxiliary device that the chip driver created */
struct mtk_consys *mtk_consys_from_aux(struct auxiliary_device *adev);

/*
 * Look up the chip behind the "mediatek,connectivity" phandle of @dev.
 * Returns an ERR_PTR, -EPROBE_DEFER while the chip has no driver yet.
 */
struct mtk_consys *devm_mtk_consys_get(struct device *dev);

/*
 * Switch one function on or off. The first one on starts the chip, the last
 * one off stops it. Each function has one user. If the chip stops answering it
 * is switched off, with all its functions; the next mtk_consys_func_on()
 * starts it afresh. Both may sleep for several seconds.
 */
int mtk_consys_func_on(struct mtk_consys *cs, enum mtk_consys_func func,
		       const struct mtk_consys_ops *ops, void *priv);
void mtk_consys_func_off(struct mtk_consys *cs, enum mtk_consys_func func);

/*
 * Send one packet, H4 type byte first. Returns -EAGAIN if the chip has to
 * acknowledge others before, -ENODEV if Bluetooth is off or the chip is gone.
 */
int mtk_consys_bt_send(struct mtk_consys *cs, const u8 *data, size_t len);

/* The memory shared with the chip */
phys_addr_t mtk_consys_mem(struct mtk_consys *cs, size_t *size);

#endif
