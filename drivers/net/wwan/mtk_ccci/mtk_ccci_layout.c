// SPDX-License-Identifier: GPL-2.0-only
/* Where things are in the memory shared with the modem. Touches no hardware. */

#include <linux/errno.h>
#include <linux/sizes.h>
#include <linux/string.h>

#include "mtk_ccci_layout.h"

#define MTK_CCCI_MODEM_SHARED	0x40000000

/*
 * The bootloader names its reservations "mblock-<number>-<name>". The number
 * depends on what else it has reserved.
 */
int mtk_ccci_area_match(const char *node_name)
{
	static const char * const names[MTK_CCCI_AREAS] = {
		[MTK_CCCI_TAGS] = "-ccci_tag_mem",
		[MTK_CCCI_IMAGE] = "-md_mem_usage",
		[MTK_CCCI_NC] = "-ap_md_nc_smem",
		[MTK_CCCI_C] = "-ap_md_c_smem",
	};
	size_t len = strlen(node_name);
	int i;

	for (i = 0; i < MTK_CCCI_AREAS; i++)
		if (len >= strlen(names[i]) &&
		    !strcmp(node_name + len - strlen(names[i]), names[i]))
			return i;
	return -ENOENT;
}

/* The modem sees the 32 MiB around the area at a fixed address. */
u32 mtk_ccci_nc_modem_addr(phys_addr_t nc_base, u32 offset)
{
	return MTK_CCCI_MODEM_SHARED + (nc_base & (SZ_32M - 1)) + offset;
}
