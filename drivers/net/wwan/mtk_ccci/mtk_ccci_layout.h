/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_LAYOUT_H
#define __MTK_CCCI_LAYOUT_H

#include <linux/types.h>

/* Memory that the bootloader reserved for the modem */
enum mtk_ccci_area_id {
	MTK_CCCI_TAGS,	/* the bootloader's description */
	MTK_CCCI_IMAGE,	/* the modem's own memory, never touched */
	MTK_CCCI_NC,	/* shared, uncached by the modem */
	MTK_CCCI_C,	/* shared, cached by the modem */
	MTK_CCCI_AREAS
};

int mtk_ccci_area_match(const char *node_name);
u32 mtk_ccci_nc_modem_addr(phys_addr_t nc_base, u32 offset);

#endif
