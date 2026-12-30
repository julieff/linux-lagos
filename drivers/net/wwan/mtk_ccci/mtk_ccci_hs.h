/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_HS_H
#define __MTK_CCCI_HS_H

#include <linux/types.h>

/* Our answer to handshake 1: a message in the mailbox and a list in memory */
#define MTK_CCCI_QUERY_LEN	172
#define MTK_CCCI_RUNTIME_SIZE	0x800

struct mtk_ccci_hs_info {
	u32 nc_addr;		/* the shared areas, as the modem sees them */
	u32 nc_size;
	u32 c_addr;
	u32 c_size;
	u32 udc_data;		/* offset in the uncached area */
	u32 udc_data_size;
	u32 udc_table_size;	/* at the end of the cached area */
	u32 random;
	u64 seconds;		/* since 1970 */
};

int mtk_ccci_hs_answer(const void *hs1, const struct mtk_ccci_hs_info *info,
		       void *list, size_t size);
void mtk_ccci_hs_query(const struct mtk_ccci_hs_info *info, void *msg);
bool mtk_ccci_is_hs2(const void *msg, size_t len);

#endif
