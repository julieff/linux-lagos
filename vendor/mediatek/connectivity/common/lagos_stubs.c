// SPDX-License-Identifier: GPL-2.0
/*
 * Stand-ins for parts of the Android kernel and for the external-chip
 * interfaces that are left out of this build. Each one fails the way the
 * code expects a missing piece to fail, so the on-SoC path can be brought up
 * first. The BTIF ones are the transport of the SoC connectivity processor
 * and have to be replaced by a real port of the BTIF driver.
 */
#include <linux/errno.h>
#include <linux/types.h>
#include "wmt_core.h"
#include "stp_sdio.h"
#include "mtk_btif_exp.h"

MTK_WCN_STP_SDIO_HIF_INFO g_stp_sdio_host_info;
WMT_IC_OPS wmt_ic_ops_mt6632;

VOID stp_sdio_retry_flag_ctrl(INT32 flag) { }
VOID stp_sdio_dump_register(VOID) { }
int sdio_detect_exit(void) { return 0; }
int mtk_wcn_stp_uart_drv_init(void) { return 0; }
int mtk_wcn_stp_uart_drv_exit(void) { return 0; }

int connectivity_export_gpio_get_tristate_input(unsigned int pin)
{
	return -ENOSYS;
}

int mtk_wcn_btif_write(unsigned long u_id, const u8 *p_buf, u32 buf_len)
{
	return -ENODEV;
}

int mtk_wcn_btif_rx_cb_register(unsigned long u_id, MTK_WCN_BTIF_RX_CB rx_cb)
{
	return -ENODEV;
}

#include <linux/sched.h>
#include "sdio_detect.h"
#include "wmt_dev.h"

WMT_IC_OPS wmt_ic_ops_mt6628;

void connectivity_export_show_stack(struct task_struct *tsk, unsigned long *sp) { }
int mtk_btif_exp_rx_has_pending_data(unsigned long u_id) { return 0; }
struct task_struct *mtk_btif_exp_rx_thread_get(unsigned long u_id) { return NULL; }
int mtk_wcn_btif_dbg_ctrl(unsigned long u_id, enum _ENUM_BTIF_DBG_ID_ flag) { return -ENODEV; }
INT32 mtk_wcn_hif_sdio_f0_readb(MTK_WCN_HIF_SDIO_CLTCTX ctx, UINT32 offset, PUINT8 pvb) { return -ENODEV; }
int mtk_wcn_stp_sdio_drv_init(void) { return 0; }
int sdio_detect_init(void) { return 0; }
VOID stp_sdio_txdbg_dump(VOID) { }
