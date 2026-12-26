/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CONSYS_H
#define __MTK_CONSYS_H

#include <linux/completion.h>
#include <linux/ioport.h>
#include <linux/kfifo.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/sizes.h>
#include <linux/soc/mediatek/mtk-consys.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#include "mtk-consys-stp.h"

struct auxiliary_device;
struct dentry;
struct device;
struct pinctrl;
struct pinctrl_state;
struct regmap;
struct regulator;
struct reset_control;
struct serdev_device;

#define MTK_CONSYS_FW_DIR	"mediatek/mt6768/"

/* The start of an event is enough: only calibration data is longer. */
#define MTK_CONSYS_EVT_SIZE	32
/* Room for a full window of the largest frames, twice */
#define MTK_CONSYS_TX_FIFO_SIZE	SZ_64K

#define MTK_CONSYS_FUNCS	(MTK_CONSYS_WIFI + 1)

struct mtk_consys_client {
	const struct mtk_consys_ops *ops;
	void *priv;
	bool on;			/* wants to hear if the chip fails */
};

struct mtk_consys {
	struct device *dev;
	struct serdev_device *serdev;
	struct list_head list;

	struct mutex lock;		/* start, stop, functions, commands */
	bool powered;
	bool vcn28_on;
	bool ready;			/* the firmware runs */
	bool off_pending;		/* Wi-Fi may still use its registers */
	wait_queue_head_t off_wait;
	unsigned long funcs;		/* functions switched on */
	unsigned int starts;

	/*
	 * Keeps the port open during a wake pulse. Not link_lock: the tty has
	 * locks of its own there.
	 */
	struct mutex wake_lock;

	struct mutex link_lock;		/* everything down to evt */
	bool link_open;
	struct mtk_stp stp;
	struct delayed_work ack_work;
	bool evt_wanted;
	u8 evt_op;			/* the command it answers */
	bool link_failed;
	struct mtk_consys_client clients[MTK_CONSYS_FUNCS];
	bool bt_blocked;		/* owes a bt_tx_ready() */
	unsigned int resends;
	size_t evt_len;			/* received, of which evt has the start */
	u8 evt[MTK_CONSYS_EVT_SIZE];

	struct completion evt_done;
	struct kfifo tx_fifo;		/* filled under link_lock */
	struct work_struct tx_work;	/* empties it */
	struct auxiliary_device *bt_adev;
	struct dentry *debugfs;
	bool mute;			/* test aid: drop what arrives */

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
/* The radio is calibrated: switch off what only that needed. */
void mtk_consys_hw_calibrated(struct mtk_consys *cs);
void mtk_consys_hw_off(struct mtk_consys *cs);

#endif
