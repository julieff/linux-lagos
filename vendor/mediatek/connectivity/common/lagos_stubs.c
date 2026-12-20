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

#include <linux/sched.h>
#include "sdio_detect.h"
#include "wmt_dev.h"

WMT_IC_OPS wmt_ic_ops_mt6628;

void connectivity_export_show_stack(struct task_struct *tsk, unsigned long *sp) { }
INT32 mtk_wcn_hif_sdio_f0_readb(MTK_WCN_HIF_SDIO_CLTCTX ctx, UINT32 offset, PUINT8 pvb) { return -ENODEV; }
int mtk_wcn_stp_sdio_drv_init(void) { return 0; }
int sdio_detect_init(void) { return 0; }
VOID stp_sdio_txdbg_dump(VOID) { }
INT32 mtk_wcn_hif_sdio_update_cb_reg(INT32(*ts_update)(VOID)) { return -ENODEV; }
int mtk_wcn_stp_sdio_drv_exit(VOID) { return -ENODEV; }
INT32 stp_sdio_rw_retry(ENUM_STP_SDIO_HIF_TYPE_T type, UINT32 retry_limit, MTK_WCN_HIF_SDIO_CLTCTX clt_ctx, UINT32 offset, PUINT32 pData, UINT32 len) { return -ENODEV; }
INT32 stp_sdio_wake_up_ctrl(MTK_WCN_HIF_SDIO_CLTCTX ctx) { return -ENODEV; }
WMT_IC_OPS wmt_ic_ops_mt6620;
WMT_IC_OPS wmt_ic_ops_mt6630;
void connectivity_export_dump_thread_state(const char *name) { }
int mtk_wcn_hif_sdio_driver_exit(VOID) { return -ENODEV; }
int mtk_wcn_hif_sdio_drv_init(void) { return -ENODEV; }
INT32 mtk_wcn_hif_sdio_wmt_control(WMT_SDIO_FUNC_TYPE func_type, MTK_WCN_BOOL is_on) { return -ENODEV; }
int sdio_detect_do_autok(int chipId) { return -ENODEV; }
INT32 stp_sdio_retry_flag_get(VOID) { return -ENODEV; }
