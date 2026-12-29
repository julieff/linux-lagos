// SPDX-License-Identifier: GPL-2.0-only
/* The memory that the bootloader reserved for the modem. */

#include <linux/device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>

#include "mtk_ccci.h"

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

int mtk_ccci_shm_init(struct mtk_ccci *cc)
{
	struct mtk_ccci_area *area;
	int i, ret;

	ret = find_areas(cc);
	if (ret)
		return ret;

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
