/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_LAYOUT_H
#define __MTK_CCCI_LAYOUT_H

#include <linux/sizes.h>
#include <linux/types.h>

/* Memory that the bootloader reserved for the modem */
enum mtk_ccci_area_id {
	MTK_CCCI_TAGS,	/* the bootloader's description */
	MTK_CCCI_IMAGE,	/* the modem's own memory, never touched */
	MTK_CCCI_NC,	/* shared, uncached by the modem */
	MTK_CCCI_C,	/* shared, cached by the modem */
	MTK_CCCI_AREAS
};

/* Offsets in the uncached area */
#define MTK_CCCI_NC_DBG			0x00800
#define MTK_CCCI_NC_DBG_SIZE		0x02800
#define MTK_CCCI_NC_RUNTIME		0x0e800
#define MTK_CCCI_NC_DBM			0x0ff50
#define MTK_CCCI_NC_NETD		0x19000
#define MTK_CCCI_NC_USB			0x1a000
#define MTK_CCCI_NC_AUDIO		0x1b000
#define MTK_CCCI_NC_AUDIO_SIZE		0x0d000
#define MTK_CCCI_NC_DFD			0x100000	/* then UDC data */
#define MTK_CCCI_NC_RINGS		0x28000
#define MTK_CCCI_NC_RINGS_SIZE		(721 * SZ_1K)
#define MTK_CCCI_NC_EXP_RINGS		0xdc400
#define MTK_CCCI_NC_EXP_RINGS_SIZE	(121 * SZ_1K)

#define MTK_CCCI_QUEUES			16
#define MTK_CCCI_HS1_LEN		240

/* Bytes that a queue holds in each direction, seen from the host */
struct mtk_ccci_ring_size {
	u32 rx;
	u32 tx;
};

extern const struct mtk_ccci_ring_size mtk_ccci_rings[MTK_CCCI_QUEUES];
extern const struct mtk_ccci_ring_size mtk_ccci_exp_rings[MTK_CCCI_QUEUES];

/* Shared memory starts here for the modem. */
#define MTK_CCCI_MODEM_SHARED		0x40000000

int mtk_ccci_area_match(const char *node_name);
u32 mtk_ccci_nc_modem_addr(phys_addr_t nc_base, u32 offset);
int mtk_ccci_rings_init(void *region, size_t size,
			const struct mtk_ccci_ring_size *sizes, u32 *offs);
int mtk_ccci_check_hs1(const void *msg, size_t len);

#endif
