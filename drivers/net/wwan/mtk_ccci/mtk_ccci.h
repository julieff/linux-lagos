/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_H
#define __MTK_CCCI_H

#include <linux/cdev.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/ktime.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "mtk_ccci_layout.h"
#include "mtk_ccci_ring.h"
#include "mtk_ccci_tags.h"
#include "mtk_ccci_rpc.h"

struct dentry;
struct device;
struct mtk_ccci_net;
struct platform_device;
struct regmap;
struct regulator;
struct wwan_port;
struct reset_control;
struct seq_file;

#define MTK_CCCI_CHANNELS	24	/* of the mailbox */
#define MTK_CCCI_MSG_CHANNELS	256	/* of messages */

/* Message channels. The modem sends on the even ones. */
#define CH_CONTROL_RX		0
#define CH_CONTROL_TX		1
#define CH_SYSTEM_RX		2
#define CH_SYSTEM_TX		3
#define CH_AT_RX		10
#define CH_AT_TX		12
#define CH_FILES_RX		14
#define CH_FILES_TX		15
#define CH_RPC_RX		32
#define CH_RPC_TX		33

struct mtk_ccci_area {
	phys_addr_t phys;
	size_t size;
	void *virt;	/* NULL for the modem's own memory */
};

enum mtk_ccci_state {
	MTK_CCCI_OFF,
	MTK_CCCI_STARTING,
	MTK_CCCI_HANDSHAKE1,	/* the modem runs and has sent its first message */
	MTK_CCCI_READY,		/* it has started completely */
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
	STEP_ANSWER,
	STEPS
};

/* The first messages after a start, without what is in them */
struct mtk_ccci_trace {
	u16 channel;
	u16 seq;
	u32 len;
	u32 kind;	/* control and system messages: which; files and RPC: the operation */
	unsigned int ms;
};

#define MTK_CCCI_TRACES		64

struct mtk_ccci {
	struct device *dev;
	struct dentry *debugfs;
	struct mtk_ccci_area area[MTK_CCCI_AREAS];
	struct mtk_ccci_tags tags;
	struct mtk_ccci_board board;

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
	bool wakes;			/* its interrupts may end a sleep */

	struct mutex lock;		/* one start or stop at a time */
	enum mtk_ccci_step step;	/* the last one begun */
	unsigned long on;		/* what a stop has to undo */
	unsigned int start_ms;
	u32 boot_status[2];
	u32 rchnum;

	struct mtk_ccci_ring ring[MTK_CCCI_QUEUES];
	struct work_struct rx_work;	/* the only reader of the rings */
	u8 rx_msg[MTK_CCCI_MSG_MAX];
	unsigned long broken;		/* queues with a damaged ring */
	spinlock_t tx_lock;		/* the two fields below, writing to the rings */
	bool tx_on;
	u16 tx_seq[MTK_CCCI_MSG_CHANNELS];

	struct cdev files_cdev;
	dev_t files_dev;
	unsigned long files_open;	/* bit 0 */
	struct sk_buff_head files_rx;
	wait_queue_head_t wait;		/* for a message or another state */
	struct mutex at_lock;		/* the port */
	struct wwan_port *at_port;
	bool at_open;

	struct mtk_ccci_net *net;

	struct work_struct crash_work;
	struct notifier_block domain_nb;
	bool domain_on;			/* as the power domain itself reports */
	bool domain_cycled;
	struct notifier_block reboot_nb;
	bool going_down;		/* no more starts */

	spinlock_t irq_lock;		/* the fields below */
	enum mtk_ccci_state state;
	struct completion started;
	unsigned int irqs[MTK_CCCI_CHANNELS];
	unsigned int rejected;
	unsigned int wdt_count;
	u8 hs1[MTK_CCCI_HS1_LEN];
	unsigned int msgs[MTK_CCCI_MSG_CHANNELS];
	unsigned int traces;
	struct mtk_ccci_trace trace[MTK_CCCI_TRACES];
	ktime_t answered;
};

int mtk_ccci_shm_init(struct mtk_ccci *cc);
int mtk_ccci_shm_prepare(struct mtk_ccci *cc);

void mtk_ccci_receive(struct mtk_ccci *cc, const void *msg, size_t len);

int mtk_ccci_ccif_init(struct mtk_ccci *cc);
int mtk_ccci_ccif_start(struct mtk_ccci *cc);
void mtk_ccci_ccif_stop(struct mtk_ccci *cc);
u32 mtk_ccci_ccif_pending(struct mtk_ccci *cc);
void mtk_ccci_ccif_resume(struct mtk_ccci *cc);
void mtk_ccci_ccif_send_query(struct mtk_ccci *cc, const void *msg, size_t len);
int mtk_ccci_ccif_crash(struct mtk_ccci *cc, bool damage);
int mtk_ccci_send(struct mtk_ccci *cc, u16 channel, void *msg, size_t len);

int mtk_ccci_start(struct mtk_ccci *cc);
void mtk_ccci_stop(struct mtk_ccci *cc);
void mtk_ccci_wake(struct mtk_ccci *cc);
void mtk_ccci_kick(struct mtk_ccci *cc);

int mtk_ccci_files_init(struct mtk_ccci *cc);
void mtk_ccci_files_exit(struct mtk_ccci *cc);
bool mtk_ccci_files_ready(struct mtk_ccci *cc);
void mtk_ccci_files_receive(struct mtk_ccci *cc, const void *msg, size_t len);

void mtk_ccci_at_start(struct mtk_ccci *cc);
void mtk_ccci_at_stop(struct mtk_ccci *cc);
void mtk_ccci_at_receive(struct mtk_ccci *cc, const void *msg, size_t len);

int mtk_ccci_net_init(struct mtk_ccci *cc);
void mtk_ccci_net_start(struct mtk_ccci *cc);
void mtk_ccci_net_stop(struct mtk_ccci *cc);
int mtk_ccci_net_irq(struct mtk_ccci *cc);
void mtk_ccci_net_show(struct mtk_ccci *cc, struct seq_file *s);
int mtk_ccci_dma_on(struct mtk_ccci *cc);
void mtk_ccci_dma_off(struct mtk_ccci *cc);

int mtk_ccci_power_init(struct mtk_ccci *cc);
int mtk_ccci_power_on(struct mtk_ccci *cc, enum mtk_ccci_step last);
void mtk_ccci_power_settle(struct mtk_ccci *cc);
void mtk_ccci_power_off(struct mtk_ccci *cc);

#endif
