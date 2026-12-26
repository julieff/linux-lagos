// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6768 connectivity chip
 *
 * The SoC contains a block with its own processor that provides Bluetooth and
 * Wi-Fi. This driver owns its power and the serial link to it.
 */

#include <linux/cleanup.h>
#include <linux/debugfs.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include <linux/serdev.h>

#include "mtk-consys.h"

static const char * const consys_state_names[] = {
	[MTK_CONSYS_OFF] = "off",
	[MTK_CONSYS_ROM_RUNNING] = "rom-running",
};

static int consys_power_set(void *data, u64 on)
{
	struct mtk_consys *cs = data;

	guard(mutex)(&cs->lock);
	if (!on) {
		mtk_consys_hw_off(cs);
		return 0;
	}
	return cs->state == MTK_CONSYS_OFF ? mtk_consys_hw_on(cs) : 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(consys_power_fops, NULL, consys_power_set, "%llu\n");

static int consys_state_show(struct seq_file *s, void *unused)
{
	struct mtk_consys *cs = s->private;

	guard(mutex)(&cs->lock);
	seq_printf(s, "state: %s\n", consys_state_names[cs->state]);
	seq_printf(s, "version: %#x\n", cs->version);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(consys_state);

static void consys_debugfs_remove(void *dir)
{
	debugfs_remove_recursive(dir);
}

static int mtk_consys_probe(struct serdev_device *serdev)
{
	struct device *dev = &serdev->dev;
	struct mtk_consys *cs;
	struct dentry *dir;
	int ret;

	cs = devm_kzalloc(dev, sizeof(*cs), GFP_KERNEL);
	if (!cs)
		return -ENOMEM;
	cs->dev = dev;
	cs->serdev = serdev;
	ret = devm_mutex_init(dev, &cs->lock);
	if (ret)
		return ret;
	serdev_device_set_drvdata(serdev, cs);

	ret = mtk_consys_hw_probe(cs);
	if (ret)
		return ret;

	dir = debugfs_create_dir("mtk-consys", NULL);
	debugfs_create_file_unsafe("power", 0200, dir, cs, &consys_power_fops);
	debugfs_create_file("state", 0400, dir, cs, &consys_state_fops);
	return devm_add_action_or_reset(dev, consys_debugfs_remove, dir);
}

static void mtk_consys_remove(struct serdev_device *serdev)
{
	struct mtk_consys *cs = serdev_device_get_drvdata(serdev);

	guard(mutex)(&cs->lock);
	mtk_consys_hw_off(cs);
}

static const struct of_device_id mtk_consys_of_match[] = {
	{ .compatible = "mediatek,mt6768-connectivity" },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_consys_of_match);

static struct serdev_device_driver mtk_consys_driver = {
	.probe = mtk_consys_probe,
	.remove = mtk_consys_remove,
	.driver = {
		.name = "mtk-consys",
		.of_match_table = mtk_consys_of_match,
	},
};
module_serdev_device_driver(mtk_consys_driver);

MODULE_DESCRIPTION("MediaTek MT6768 connectivity chip");
MODULE_LICENSE("GPL");
