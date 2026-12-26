/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CONSYS_H
#define __MTK_CONSYS_H

#include <linux/ioport.h>
#include <linux/mutex.h>
#include <linux/types.h>

struct device;
struct pinctrl;
struct pinctrl_state;
struct regmap;
struct regulator;
struct reset_control;
struct serdev_device;

#define MTK_CONSYS_FW_DIR	"mediatek/mt6768/"

enum mtk_consys_state {
	MTK_CONSYS_OFF,
	MTK_CONSYS_ROM_RUNNING,
};

struct mtk_consys {
	struct device *dev;
	struct serdev_device *serdev;
	struct mutex lock;		/* power state and commands */
	enum mtk_consys_state state;

	void __iomem *mcu;
	void __iomem *misc_off;
	void __iomem *afe;
	void __iomem *misc_on;
	void __iomem *mem;		/* shared with the chip's processor */
	struct resource mem_res;
	struct regmap *infracfg;
	struct reset_control *reset;
	struct regulator *vcn18;
	struct regulator *vcn28;
	struct regulator *vcn33;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_on;
	struct pinctrl_state *pins_off;
	u32 version;
};

int mtk_consys_hw_probe(struct mtk_consys *cs);
/* The chip runs its own ROM afterwards, with the RAM images in place. */
int mtk_consys_hw_on(struct mtk_consys *cs);
void mtk_consys_hw_off(struct mtk_consys *cs);

#endif
