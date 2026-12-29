/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MTK_CCCI_H
#define __MTK_CCCI_H

#include <linux/types.h>

#include "mtk_ccci_layout.h"
#include "mtk_ccci_tags.h"

struct dentry;
struct device;

struct mtk_ccci_area {
	phys_addr_t phys;
	size_t size;
	void *virt;	/* NULL for the modem's own memory */
};

struct mtk_ccci {
	struct device *dev;
	struct dentry *debugfs;
	struct mtk_ccci_area area[MTK_CCCI_AREAS];
	struct mtk_ccci_tags tags;
};

int mtk_ccci_shm_init(struct mtk_ccci *cc);

#endif
