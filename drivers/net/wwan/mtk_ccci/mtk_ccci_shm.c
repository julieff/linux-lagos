// SPDX-License-Identifier: GPL-2.0-only
/* The memory that the bootloader reserved for the modem. */

#include <linux/device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>

#include "mtk_ccci.h"

#define DBM_GUARD	0x44444444

/* Parts of the shared areas that MediaTek's driver clears before a start. The
 * bootloader has filled in some of the others.
 */
static const struct { enum mtk_ccci_area_id area; u32 off, len; } cleared[] = {
	{ MTK_CCCI_NC, 0, 0x18000 },
	{ MTK_CCCI_NC, 0x19000, 0x2000 },
	{ MTK_CCCI_C, 0, 0x1600000 },
};

/* U-Boot copies the bootloader's reservations into the device tree. */
static int find_areas(struct mtk_ccci *cc)
{
	struct device_node *parent = of_find_node_by_path("/reserved-memory");
	struct device_node *np;
	struct resource res;
	int i;

	for_each_child_of_node(parent, np) {
		i = mtk_ccci_area_match(np->name);
		if (i < 0 || cc->area[i].size || of_address_to_resource(np, 0, &res))
			continue;
		cc->area[i].phys = res.start;
		cc->area[i].size = resource_size(&res);
	}
	of_node_put(parent);

	for (i = 0; i < MTK_CCCI_AREAS; i++)
		if (!cc->area[i].size)
			return dev_err_probe(cc->dev, -ENODEV,
					     "no memory reserved for the modem (%d)\n", i);
	return 0;
}

/* The modem is off and does not see this memory change. */
int mtk_ccci_shm_prepare(struct mtk_ccci *cc)
{
	void *nc = cc->area[MTK_CCCI_NC].virt;
	u32 offs[MTK_CCCI_QUEUES];
	__le32 *dbm = nc + MTK_CCCI_NC_DBM;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(cleared); i++)
		memset(cc->area[cleared[i].area].virt + cleared[i].off, 0, cleared[i].len);
	ret = mtk_ccci_rings_init(nc + MTK_CCCI_NC_RINGS, MTK_CCCI_NC_RINGS_SIZE,
				  mtk_ccci_rings, offs);
	if (ret)
		return ret;
	for (i = 0; i < MTK_CCCI_QUEUES; i++) {
		cc->ring[i].base = nc + MTK_CCCI_NC_RINGS + offs[i];
		cc->ring[i].rx_len = mtk_ccci_rings[i].rx;
		cc->ring[i].tx_len = mtk_ccci_rings[i].tx;
	}
	/* A table for power limits, all zero, with a guard on each side */
	dbm[0] = cpu_to_le32(DBM_GUARD);
	dbm[1] = cpu_to_le32(DBM_GUARD);
	dbm[42] = cpu_to_le32(DBM_GUARD);
	dbm[43] = cpu_to_le32(DBM_GUARD);
	ret = mtk_ccci_rings_init(nc + MTK_CCCI_NC_EXP_RINGS, MTK_CCCI_NC_EXP_RINGS_SIZE,
				  mtk_ccci_exp_rings, offs);
	/* All of it has to be in memory before the modem starts. */
	wmb();
	return ret;
}

int mtk_ccci_shm_init(struct mtk_ccci *cc)
{
	struct mtk_ccci_area *area;
	int i, ret;

	ret = find_areas(cc);
	if (ret)
		return ret;
	if (cc->area[MTK_CCCI_NC].size < MTK_CCCI_NC_EXP_RINGS + MTK_CCCI_NC_EXP_RINGS_SIZE ||
	    cc->area[MTK_CCCI_C].size < 0x1600000)
		return dev_err_probe(cc->dev, -EINVAL, "the shared memory is too small\n");

	for (i = 0; i < MTK_CCCI_AREAS; i++) {
		if (i == MTK_CCCI_IMAGE)
			continue;
		area = &cc->area[i];
		area->virt = devm_memremap(cc->dev, area->phys, area->size, MEMREMAP_WC);
		if (IS_ERR(area->virt))
			return dev_err_probe(cc->dev, PTR_ERR(area->virt),
					     "cannot map shared memory (%d)\n", i);
	}

	area = &cc->area[MTK_CCCI_TAGS];
	ret = mtk_ccci_tags_init(&cc->tags, area->virt, area->size);
	if (ret)
		return dev_err_probe(cc->dev, ret, "the bootloader's description is not sound\n");
	return 0;
}
