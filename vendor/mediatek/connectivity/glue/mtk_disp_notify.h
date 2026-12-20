/* SPDX-License-Identifier: GPL-2.0 */
/* Stand-in for the Android kernel's display on/off notifier. */
#ifndef _GLUE_MTK_DISP_NOTIFY_H
#define _GLUE_MTK_DISP_NOTIFY_H
#include <linux/notifier.h>

#define MTK_DISP_EVENT_BLANK		0x01
#define MTK_DISP_BLANK_UNBLANK		0x00
#define MTK_DISP_BLANK_POWERDOWN	0x01

static inline int mtk_disp_notifier_register(const char *name,
					     struct notifier_block *nb)
{
	return 0;
}

static inline int mtk_disp_notifier_unregister(struct notifier_block *nb)
{
	return 0;
}
#endif
