/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_H
#define __MTK_CCCI_H

#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>

#include "mtk_ccci_layout.h"
#include "mtk_ccci_tags.h"

struct dentry;
struct device;
struct platform_device;
struct regmap;
struct regulator;
struct reset_control;

#define MTK_CCCI_CHANNELS	24

struct mtk_ccci_area {
	phys_addr_t phys;
	size_t size;
	void *virt;	/* NULL for the modem's own memory */
};

enum mtk_ccci_state {
	MTK_CCCI_OFF,
	MTK_CCCI_STARTING,
	MTK_CCCI_HANDSHAKE1,	/* the modem runs and has sent its first message */
	MTK_CCCI_PARTIAL,	/* stopped on purpose after an early step */
	MTK_CCCI_FAILED,
	MTK_CCCI_STATES
};

/* The steps of a start, in order */
enum mtk_ccci_step {
	STEP_NONE,
	STEP_MAILBOX,
	STEP_CLOCKS,
	STEP_DOMAIN,
	STEP_ISOLATE,
	STEP_PLL,
	STEP_BOOT,
	STEPS
};

struct mtk_ccci {
	struct device *dev;
	struct dentry *debugfs;
	struct mtk_ccci_area area[MTK_CCCI_AREAS];
	struct mtk_ccci_tags tags;

	void __iomem *ap;	/* mailbox, our side */
	void __iomem *md;	/* mailbox, the modem's side */
	void __iomem *boot;
	/* Behind the modem's power domain and bus protection */
	void __iomem *core;
	void __iomem *rgu;
	void __iomem *pll;
	void __iomem *clksw;

	struct regmap *infracfg;
	struct regmap *apmixed;
	struct reset_control *mailbox_reset;
	struct regulator *vcore;
	struct regulator *vmodem;
	struct clk_bulk_data mailbox_clks[6];
	struct clk_bulk_data modem_clks[2];
	struct platform_device *core_pdev;	/* carries the power domain */
	int ccif_irq[2];
	int wdt_irq;

	struct mutex lock;		/* one start or stop at a time */
	enum mtk_ccci_step step;	/* the last one begun */
	unsigned long on;		/* what a stop has to undo */
	unsigned int start_ms;
	u32 boot_status[2];
	u32 rchnum;

	spinlock_t irq_lock;		/* the fields below */
	enum mtk_ccci_state state;
	struct completion started;
	unsigned int irqs[MTK_CCCI_CHANNELS];
	unsigned int rejected;
	unsigned int wdt_count;
	u8 hs1[MTK_CCCI_HS1_LEN];
};

int mtk_ccci_shm_init(struct mtk_ccci *cc);
int mtk_ccci_shm_prepare(struct mtk_ccci *cc);

int mtk_ccci_ccif_init(struct mtk_ccci *cc);
int mtk_ccci_ccif_start(struct mtk_ccci *cc);
void mtk_ccci_ccif_stop(struct mtk_ccci *cc);
u32 mtk_ccci_ccif_pending(struct mtk_ccci *cc);

int mtk_ccci_power_init(struct mtk_ccci *cc);
int mtk_ccci_power_on(struct mtk_ccci *cc, enum mtk_ccci_step last);
void mtk_ccci_power_settle(struct mtk_ccci *cc);
void mtk_ccci_power_off(struct mtk_ccci *cc);

#endif
