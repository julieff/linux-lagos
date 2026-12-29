// SPDX-License-Identifier: GPL-2.0-only
/* Driver for the modem built into MediaTek's MT6768. */

#include <linux/debugfs.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/unaligned.h>

#include "mtk_ccci.h"

/* What the modem's firmware image says about itself, in the tag "md1_chk" */
struct md_check_header {
	char magic[12];
	__le32 version;
	__le32 product;
	__le32 image_type;
	char platform[16];
	char build_time[64];
	char build_ver[64];
	u8 system_id;
	u8 attributes;
	u8 reserved[2];
	__le32 mem_size;
	__le32 image_size;
	__le32 reserved_info;
	__le32 size;
} __packed;

struct smem_layout {
	__le64 base;
	__le32 nc_offset;
	__le32 nc_size;
} __packed;

struct cache_info {
	__le64 base;
	__le32 modem_offset;
	__le32 size;
	__le32 count;
} __packed;

/* The strings come from outside: stop at their end, escape what is not text. */
static void show_string(struct seq_file *s, const char *key, const char *str, size_t size)
{
	seq_printf(s, "%s: %*pE\n", key, (int)strnlen(str, size), str);
}

static void show_values(struct seq_file *s, const struct mtk_ccci_tags *tags)
{
	const struct md_check_header *hdr;
	const struct smem_layout *smem;
	const struct cache_info *cache;
	const void *data;
	size_t len;

	if (!mtk_ccci_tag_get(tags, "hdr_count", sizeof(u32), &data, &len))
		seq_printf(s, "hdr_count: %u\n", get_unaligned_le32(data));

	if (!mtk_ccci_tag_get(tags, "md1_chk", sizeof(*hdr), &data, &len)) {
		hdr = data;
		if (memcmp(hdr->magic, "CHECK_HEADER", sizeof(hdr->magic))) {
			seq_puts(s, "md1_chk: not an image header\n");
		} else {
			seq_printf(s, "header version: %u\n", le32_to_cpu(hdr->version));
			show_string(s, "platform", hdr->platform, sizeof(hdr->platform));
			show_string(s, "build_time", hdr->build_time, sizeof(hdr->build_time));
			show_string(s, "build_ver", hdr->build_ver, sizeof(hdr->build_ver));
			seq_printf(s, "mem_size: 0x%x\n", le32_to_cpu(hdr->mem_size));
			seq_printf(s, "image_size: 0x%x\n", le32_to_cpu(hdr->image_size));
		}
	}

	if (!mtk_ccci_tag_get(tags, "smem_layout", sizeof(*smem), &data, &len)) {
		smem = data;
		seq_printf(s, "smem_layout: 0x%llx+0x%x size 0x%x\n", le64_to_cpu(smem->base),
			   le32_to_cpu(smem->nc_offset), le32_to_cpu(smem->nc_size));
	}

	if (!mtk_ccci_tag_get(tags, "md1_bank4_cache_info", sizeof(*cache), &data, &len)) {
		cache = data;
		seq_printf(s, "cache_info: 0x%llx modem offset 0x%x size 0x%x count %u\n",
			   le64_to_cpu(cache->base), le32_to_cpu(cache->modem_offset),
			   le32_to_cpu(cache->size), le32_to_cpu(cache->count));
	}
}

static int layout_show(struct seq_file *s, void *unused)
{
	static const char * const names[MTK_CCCI_AREAS] = {
		[MTK_CCCI_TAGS] = "tags",
		[MTK_CCCI_IMAGE] = "image",
		[MTK_CCCI_NC] = "nc",
		[MTK_CCCI_C] = "c",
	};
	struct mtk_ccci *cc = s->private;
	const char *name;
	size_t len;
	int i;

	for (i = 0; i < MTK_CCCI_AREAS; i++)
		seq_printf(s, "area %s: %pa+0x%zx\n", names[i], &cc->area[i].phys,
			   cc->area[i].size);
	seq_printf(s, "nc modem address: 0x%08x\n",
		   mtk_ccci_nc_modem_addr(cc->area[MTK_CCCI_NC].phys, 0));
	seq_printf(s, "tag format: %d\ntag count: %d\n", cc->tags.version, cc->tags.count);
	for (i = 0; (name = mtk_ccci_tag_name(&cc->tags, i, &len)); i++)
		seq_printf(s, "tag %s: %zu bytes\n", name, len);
	show_values(s, &cc->tags);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(layout);

static int mtk_ccci_probe(struct platform_device *pdev)
{
	struct mtk_ccci *cc;
	int ret;

	cc = devm_kzalloc(&pdev->dev, sizeof(*cc), GFP_KERNEL);
	if (!cc)
		return -ENOMEM;
	cc->dev = &pdev->dev;
	platform_set_drvdata(pdev, cc);

	ret = mtk_ccci_shm_init(cc);
	if (ret)
		return ret;

	cc->debugfs = debugfs_create_dir("mtk_ccci", NULL);
	debugfs_create_file("layout", 0400, cc->debugfs, cc, &layout_fops);
	return 0;
}

static void mtk_ccci_remove(struct platform_device *pdev)
{
	struct mtk_ccci *cc = platform_get_drvdata(pdev);

	debugfs_remove_recursive(cc->debugfs);
}

static const struct of_device_id mtk_ccci_of_match[] = {
	{ .compatible = "mediatek,mt6768-ccci" },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_ccci_of_match);

static struct platform_driver mtk_ccci_driver = {
	.probe = mtk_ccci_probe,
	.remove = mtk_ccci_remove,
	.driver = {
		.name = "mtk_ccci",
		.of_match_table = mtk_ccci_of_match,
	},
};
module_platform_driver(mtk_ccci_driver);

MODULE_DESCRIPTION("MediaTek MT6768 built-in modem");
MODULE_LICENSE("GPL");
