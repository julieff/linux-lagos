// SPDX-License-Identifier: GPL-2.0
/*
 * FourSemi FS1800 two channel analog input speaker amplifier
 *
 * The register sequences and the format of the tuning file come from
 * FourSemi's GPL "frsm" driver, Copyright (C) Shanghai FourSemi
 * Semiconductor Co., Ltd.
 */

#include <linux/crc16.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/unaligned.h>
#include <sound/soc.h>

#define FS1800_DEVID			0x01
#define FS1800_DEVID_VALUE		0x57
#define FS1800_PWRCTRL			0x10
#define FS1800_PWRCTRL_UP		0x0000
#define FS1800_PWRCTRL_DOWN		0x0001
#define FS1800_PWRCTRL_RESET		0x0003
#define FS1800_SYSCTRL			0x11
#define FS1800_SYSCTRL_SYSTEM		GENMASK(1, 0)

/* Commands in a register table; anything below is a register to write. */
#define FS1800_CMD_UPDATE		0xfd
#define FS1800_CMD_DELAY		0xff
#define FS1800_CMD_LAST_REG		0xf8

/* Tuning file: header, then an index of the tables that follow it. */
#define FS1800_FW_HEADER_SIZE		32
#define FS1800_FW_CRC_SIZE_OFFSET	12
#define FS1800_FW_CRC_OFFSET		10
#define FS1800_FW_CHIP_TYPE_OFFSET	14
#define FS1800_FW_TABLE_HEADER_SIZE	6	/* char name[4]; u16 size; */
#define FS1800_FW_INDEX_SCENE		2
#define FS1800_FW_INDEX_REG		4
#define FS1800_FW_INDEX_STRING		6
#define FS1800_FW_SCENE_SIZE		8	/* u16 name, reg, model, effect */

/*
 * The names are the scenes in the tuning file. The receiver is first, and so
 * the default: its gain is meant for a speaker held against the ear.
 */
static const char * const fs1800_scenes[] = {
	"RCV_CH1", "TOP_LEFT_CH1", "BOT_RIGHT_CH2", "MUSIC", "VOICE", "VOIP",
};

struct fs1800 {
	struct device *dev;
	struct regmap *regmap;
	const struct firmware *fw;
	const char *fw_name;
	unsigned int scene;
	bool powered;
	struct mutex lock; /* scene and power state */
};

/* The bytes at @offset of the tables, or NULL if they are not all there. */
static const u8 *fs1800_fw_at(struct fs1800 *fs1800, size_t offset, size_t len)
{
	size_t size = fs1800->fw->size - FS1800_FW_HEADER_SIZE;

	if (offset > size || len > size - offset)
		return NULL;

	return fs1800->fw->data + FS1800_FW_HEADER_SIZE + offset;
}

static int fs1800_fw_table(struct fs1800 *fs1800, u16 type, size_t *offset,
			   size_t *size)
{
	const u8 *index, *entry;
	size_t i, len;

	index = fs1800_fw_at(fs1800, 0, FS1800_FW_TABLE_HEADER_SIZE);
	if (!index)
		return -EINVAL;
	len = get_unaligned_le16(index + 4);

	for (i = 0; i + 4 <= len; i += 4) {
		entry = fs1800_fw_at(fs1800, FS1800_FW_TABLE_HEADER_SIZE + i, 4);
		if (!entry)
			return -EINVAL;
		if (get_unaligned_le16(entry) != type)
			continue;

		*offset = get_unaligned_le16(entry + 2);
		index = fs1800_fw_at(fs1800, *offset,
				     FS1800_FW_TABLE_HEADER_SIZE);
		if (!index)
			return -EINVAL;
		if (size)
			*size = get_unaligned_le16(index + 4);
		return 0;
	}

	return -EINVAL;
}

static int fs1800_write_table(struct fs1800 *fs1800, u16 table)
{
	const u8 *p;
	size_t offset, len, i = 0;
	int ret;

	ret = fs1800_fw_table(fs1800, FS1800_FW_INDEX_REG, &offset, NULL);
	if (ret)
		return ret;
	offset += table;

	p = fs1800_fw_at(fs1800, offset, 2);
	if (!p)
		return -EINVAL;
	len = get_unaligned_le16(p);
	p = fs1800_fw_at(fs1800, offset + 2, len);
	if (!p)
		return -EINVAL;

	while (i < len) {
		if (p[i] <= FS1800_CMD_LAST_REG && i + 3 <= len) {
			ret = regmap_write(fs1800->regmap, p[i],
					   get_unaligned_le16(p + i + 1));
			i += 3;
		} else if (p[i] == FS1800_CMD_UPDATE && i + 6 <= len) {
			ret = regmap_update_bits(fs1800->regmap, p[i + 1],
						 get_unaligned_le16(p + i + 4),
						 get_unaligned_le16(p + i + 2));
			i += 6;
		} else if (p[i] == FS1800_CMD_DELAY && i + 3 <= len) {
			fsleep(get_unaligned_le16(p + i + 1) * USEC_PER_MSEC);
			i += 3;
		} else {
			return -EINVAL;
		}
		if (ret)
			return ret;
	}

	return 0;
}

/* The first entry of the scene table sets the chip up; find one by name. */
static int fs1800_write_scene(struct fs1800 *fs1800, const char *name)
{
	size_t scenes, strings, size, i;
	const u8 *entry, *string;
	int ret;

	ret = fs1800_fw_table(fs1800, FS1800_FW_INDEX_SCENE, &scenes, &size);
	if (ret)
		return ret;
	ret = fs1800_fw_table(fs1800, FS1800_FW_INDEX_STRING, &strings, NULL);
	if (ret)
		return ret;

	for (i = 0; i + FS1800_FW_SCENE_SIZE <= size; i += FS1800_FW_SCENE_SIZE) {
		entry = fs1800_fw_at(fs1800,
				     scenes + FS1800_FW_TABLE_HEADER_SIZE + i,
				     FS1800_FW_SCENE_SIZE);
		if (!entry)
			return -EINVAL;

		if (name) {
			string = fs1800_fw_at(fs1800,
					      strings + get_unaligned_le16(entry),
					      strlen(name) + 1);
			if (!string || memcmp(string, name, strlen(name) + 1))
				continue;
		}

		return fs1800_write_table(fs1800, get_unaligned_le16(entry + 2));
	}

	return -ENOENT;
}

static int fs1800_load_firmware(struct fs1800 *fs1800)
{
	const struct firmware *fw;
	const u8 *data;
	u16 crc_size;
	int ret;

	if (fs1800->fw)
		return 0;

	ret = request_firmware(&fw, fs1800->fw_name, fs1800->dev);
	if (ret)
		return ret;
	data = fw->data;

	if (fw->size < FS1800_FW_HEADER_SIZE)
		goto err;
	crc_size = get_unaligned_le16(data + FS1800_FW_CRC_SIZE_OFFSET);
	if (crc_size > fw->size - FS1800_FW_CRC_SIZE_OFFSET ||
	    crc16(0, data + FS1800_FW_CRC_SIZE_OFFSET, crc_size) !=
	    get_unaligned_le16(data + FS1800_FW_CRC_OFFSET) ||
	    data[FS1800_FW_CHIP_TYPE_OFFSET] != FS1800_DEVID_VALUE)
		goto err;

	fs1800->fw = fw;
	return 0;

err:
	dev_err(fs1800->dev, "%s is not an FS1800 tuning file\n",
		fs1800->fw_name);
	release_firmware(fw);
	return -EINVAL;
}

static int fs1800_power_up(struct fs1800 *fs1800)
{
	int ret;

	ret = fs1800_load_firmware(fs1800);
	if (ret)
		return ret;

	ret = regmap_write(fs1800->regmap, FS1800_PWRCTRL,
			   FS1800_PWRCTRL_RESET);
	if (ret)
		return ret;
	fsleep(5 * USEC_PER_MSEC);

	ret = fs1800_write_scene(fs1800, NULL);
	if (ret)
		return ret;
	ret = fs1800_write_scene(fs1800, fs1800_scenes[fs1800->scene]);
	if (ret)
		return ret;

	ret = regmap_write(fs1800->regmap, FS1800_PWRCTRL, FS1800_PWRCTRL_UP);
	if (ret)
		return ret;

	return regmap_set_bits(fs1800->regmap, FS1800_SYSCTRL,
			       FS1800_SYSCTRL_SYSTEM);
}

static void fs1800_power_down(struct fs1800 *fs1800)
{
	regmap_write(fs1800->regmap, FS1800_PWRCTRL, FS1800_PWRCTRL_DOWN);
	regmap_clear_bits(fs1800->regmap, FS1800_SYSCTRL, FS1800_SYSCTRL_SYSTEM);
}

static int fs1800_power_event(struct snd_soc_dapm_widget *w,
			      struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	struct fs1800 *fs1800 = snd_soc_component_get_drvdata(component);
	int ret = 0;

	guard(mutex)(&fs1800->lock);

	if (event == SND_SOC_DAPM_POST_PMU) {
		ret = fs1800_power_up(fs1800);
		if (ret)
			dev_err(fs1800->dev, "failed to power up: %d\n", ret);
		fs1800->powered = !ret;
	} else {
		fs1800_power_down(fs1800);
		fs1800->powered = false;
	}

	return ret;
}

static const struct snd_soc_dapm_widget fs1800_dapm_widgets[] = {
	SND_SOC_DAPM_INPUT("AMP IN1"),
	SND_SOC_DAPM_INPUT("AMP IN2"),
	SND_SOC_DAPM_SUPPLY("AMP Power", SND_SOC_NOPM, 0, 0, fs1800_power_event,
			    SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_PGA("AMP CH1", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA("AMP CH2", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_OUTPUT("AMP OUT1"),
	SND_SOC_DAPM_OUTPUT("AMP OUT2"),
};

static const struct snd_soc_dapm_route fs1800_dapm_routes[] = {
	{ "AMP CH1", NULL, "AMP IN1" },
	{ "AMP CH1", NULL, "AMP Power" },
	{ "AMP OUT1", NULL, "AMP CH1" },
	{ "AMP CH2", NULL, "AMP IN2" },
	{ "AMP CH2", NULL, "AMP Power" },
	{ "AMP OUT2", NULL, "AMP CH2" },
};

static SOC_ENUM_SINGLE_EXT_DECL(fs1800_scene_enum, fs1800_scenes);

static int fs1800_scene_get(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct fs1800 *fs1800 = snd_soc_component_get_drvdata(component);

	ucontrol->value.enumerated.item[0] = fs1800->scene;
	return 0;
}

static int fs1800_scene_put(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct fs1800 *fs1800 = snd_soc_component_get_drvdata(component);
	unsigned int scene = ucontrol->value.enumerated.item[0];
	int ret;

	if (scene >= ARRAY_SIZE(fs1800_scenes))
		return -EINVAL;

	guard(mutex)(&fs1800->lock);

	if (scene == fs1800->scene)
		return 0;
	fs1800->scene = scene;

	/* A table is only safe to load into a chip that is powered down. */
	if (fs1800->powered) {
		fs1800_power_down(fs1800);
		ret = fs1800_power_up(fs1800);
		fs1800->powered = !ret;
		if (ret)
			return ret;
	}

	return 1;
}

static const struct snd_kcontrol_new fs1800_controls[] = {
	SOC_ENUM_EXT("Amp Scene", fs1800_scene_enum,
		     fs1800_scene_get, fs1800_scene_put),
};

static const struct snd_soc_component_driver fs1800_component = {
	.name = "fs1800",
	.controls = fs1800_controls,
	.num_controls = ARRAY_SIZE(fs1800_controls),
	.dapm_widgets = fs1800_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(fs1800_dapm_widgets),
	.dapm_routes = fs1800_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(fs1800_dapm_routes),
};

static const struct regmap_config fs1800_regmap = {
	.reg_bits = 8,
	.val_bits = 16,
	.val_format_endian = REGMAP_ENDIAN_BIG,
	.max_register = 0xf8,
};

static void fs1800_release_firmware(void *data)
{
	struct fs1800 *fs1800 = data;

	release_firmware(fs1800->fw);
}

static int fs1800_i2c_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gpio_desc *reset;
	struct fs1800 *fs1800;
	unsigned int id;
	int ret;

	fs1800 = devm_kzalloc(dev, sizeof(*fs1800), GFP_KERNEL);
	if (!fs1800)
		return -ENOMEM;
	fs1800->dev = dev;
	i2c_set_clientdata(client, fs1800);
	ret = devm_mutex_init(dev, &fs1800->lock);
	if (ret)
		return ret;

	if (device_property_read_string(dev, "firmware-name", &fs1800->fw_name))
		fs1800->fw_name = "spk-fs1800.bin";

	reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "no reset GPIO\n");
	if (reset) {
		fsleep(10 * USEC_PER_MSEC);
		gpiod_set_value_cansleep(reset, 0);
		fsleep(10 * USEC_PER_MSEC);
	}

	fs1800->regmap = devm_regmap_init_i2c(client, &fs1800_regmap);
	if (IS_ERR(fs1800->regmap))
		return PTR_ERR(fs1800->regmap);

	ret = regmap_read(fs1800->regmap, FS1800_DEVID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the chip ID\n");
	if ((id & 0xff) != FS1800_DEVID_VALUE)
		return dev_err_probe(dev, -ENODEV, "unknown chip ID %#06x\n", id);

	ret = devm_add_action_or_reset(dev, fs1800_release_firmware, fs1800);
	if (ret)
		return ret;

	return devm_snd_soc_register_component(dev, &fs1800_component, NULL, 0);
}

static const struct of_device_id fs1800_of_match[] = {
	{ .compatible = "foursemi,fs1800" },
	{ }
};
MODULE_DEVICE_TABLE(of, fs1800_of_match);

static const struct i2c_device_id fs1800_i2c_id[] = {
	{ "fs1800" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, fs1800_i2c_id);

static struct i2c_driver fs1800_i2c_driver = {
	.driver = {
		.name = "fs1800",
		.of_match_table = fs1800_of_match,
	},
	.probe = fs1800_i2c_probe,
	.id_table = fs1800_i2c_id,
};
module_i2c_driver(fs1800_i2c_driver);

MODULE_DESCRIPTION("FourSemi FS1800 speaker amplifier driver");
MODULE_LICENSE("GPL");
