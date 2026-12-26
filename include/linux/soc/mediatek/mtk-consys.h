/* SPDX-License-Identifier: GPL-2.0-only */
/* What the Bluetooth and Wi-Fi drivers need from the MT6768 connectivity chip */
#ifndef __LINUX_SOC_MEDIATEK_MTK_CONSYS_H
#define __LINUX_SOC_MEDIATEK_MTK_CONSYS_H

#include <linux/types.h>

struct device;
struct mtk_consys;

/* The numbers are the firmware's. */
enum mtk_consys_func {
	MTK_CONSYS_BT = 0,
	MTK_CONSYS_WIFI = 3,
};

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
int mtk_consys_func_on(struct mtk_consys *cs, enum mtk_consys_func func);
void mtk_consys_func_off(struct mtk_consys *cs, enum mtk_consys_func func);

/* The memory shared with the chip */
phys_addr_t mtk_consys_mem(struct mtk_consys *cs, size_t *size);

#endif
