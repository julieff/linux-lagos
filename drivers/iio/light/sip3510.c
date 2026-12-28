// SPDX-License-Identifier: GPL-2.0-only
/*
 * SIP3510 ambient light and proximity sensor
 *
 * There is no public data sheet. The registers, the settings and the lux
 * formula were read from the sensor firmware of a phone with this chip
 * (Motorola moto g06), so most registers have no name here.
 *
 * Copyright (C) 2026 julieff
 */

#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/unaligned.h>

#define SIP3510_REG_CHIP_ID		0x03
#define SIP3510_CHIP_ID			0x0c
#define SIP3510_REG_POWER		0x05
#define SIP3510_POWER_ON		BIT(1)
#define SIP3510_REG_PS_ENABLE		0x0c
#define SIP3510_PS_ENABLE_MASK		(BIT(3) | BIT(1) | BIT(0))
#define SIP3510_PS_ENABLE		(BIT(1) | BIT(0))
#define SIP3510_REG_PS_PERIOD_ENABLE	0x0d
#define SIP3510_REG_ALS_ENABLE		0x50
#define SIP3510_ALS_ENABLE_MASK		GENMASK(2, 0)
#define SIP3510_REG_ALS_GAIN		0x60
#define SIP3510_REG_ALS_TIME		0x62
#define SIP3510_REG_PS_DATA		0xa0
#define SIP3510_REG_ALS_DATA		0xa4

/* 28 steps of 2.781 ms */
#define SIP3510_ALS_TIME		28
#define SIP3510_ALS_TIME_US		77868

/* The first light value takes 81 ms, the first distance 5 ms. */
#define SIP3510_START_MS		120
#define SIP3510_AUTOSUSPEND_MS		2000

/* Outside of these counts, another gain gives a better light value. */
#define SIP3510_ALS_LOW			200
#define SIP3510_ALS_HIGH		16000

struct sip3510_gain {
	u8 reg;
	u32 milli;	/* the measured gain */
};

static const struct sip3510_gain sip3510_gains[] = {
	{ 0x44,  17123 },
	{ 0x77, 134490 },
	{ 0xaa, 954973 },
};

struct sip3510 {
	struct regmap *regmap;
	struct mutex lock;	/* protects the gain */
	unsigned int gain;
	u32 near_level;
};

static const struct regmap_config sip3510_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static const struct reg_sequence sip3510_init_regs[] = {
	/* proximity */
	{ 0x08, 0x07 },
	{ 0x39, 0x00 },
	{ 0x3a, 0x06 },
	{ 0x47, 0x31 },
	{ 0xff, 0xed },
	{ 0x48, 0x06 },
	{ 0x0f, 0x04 },
	{ 0x15, 0x04 },
	{ 0x29, 0x01 },		/* sample time, 2 ms */
	{ 0x2a, 0x1f },
	{ 0x24, 0x03 },		/* one sample every 83 ms */
	{ 0x26, 0xda },
	{ 0x2b, 0x33 },		/* LED pulse, 76 us */
	{ 0x2d, 0x01 },
	{ 0x4c, 0x3c },		/* LED current, 120 mA */
	/* light */
	{ 0x51, 0x10 },
	{ 0x52, 0x18 },
	{ 0x64, 0xff },
	{ 0x65, 0xf1 },
	{ 0x67, 0x08 },
	{ 0x69, 0x08 },
	{ SIP3510_REG_ALS_TIME, SIP3510_ALS_TIME },
};

static int sip3510_stop(struct sip3510 *sip)
{
	int ret, ret2;

	ret = regmap_update_bits(sip->regmap, SIP3510_REG_PS_ENABLE,
				 SIP3510_PS_ENABLE_MASK, 0);
	ret2 = regmap_update_bits(sip->regmap, SIP3510_REG_ALS_ENABLE,
				  SIP3510_ALS_ENABLE_MASK, 0);

	return ret ?: ret2;
}

static void sip3510_stop_action(void *data)
{
	sip3510_stop(data);
}

static int sip3510_start(struct sip3510 *sip)
{
	int ret;

	ret = regmap_update_bits(sip->regmap, SIP3510_REG_PS_ENABLE,
				 SIP3510_PS_ENABLE_MASK, SIP3510_PS_ENABLE);
	if (ret)
		return ret;

	ret = regmap_update_bits(sip->regmap, SIP3510_REG_ALS_ENABLE,
				 SIP3510_ALS_ENABLE_MASK, SIP3510_ALS_ENABLE_MASK);
	if (ret)
		return ret;

	msleep(SIP3510_START_MS);

	return 0;
}

static int sip3510_setup(struct sip3510 *sip)
{
	struct regmap *map = sip->regmap;
	int ret;

	ret = regmap_write(map, SIP3510_REG_POWER, 0);	/* reset */
	if (ret)
		return ret;
	msleep(20);

	ret = regmap_multi_reg_write(map, sip3510_init_regs,
				     ARRAY_SIZE(sip3510_init_regs));
	if (ret)
		return ret;

	ret = regmap_update_bits(map, 0x06, BIT(4), 0);
	if (ret)
		return ret;

	ret = regmap_update_bits(map, 0x14, GENMASK(5, 4) | GENMASK(1, 0), 0x13);
	if (ret)
		return ret;

	ret = regmap_write(map, SIP3510_REG_ALS_GAIN, sip3510_gains[sip->gain].reg);
	if (ret)
		return ret;

	ret = regmap_set_bits(map, SIP3510_REG_POWER, SIP3510_POWER_ON);
	if (ret)
		return ret;

	return regmap_set_bits(map, SIP3510_REG_PS_PERIOD_ENABLE, BIT(0));
}

static int sip3510_read_light(struct sip3510 *sip, u16 *ch0, u16 *ch1)
{
	unsigned int gain;
	u8 buf[4];
	int ret;

	for (;;) {
		ret = regmap_bulk_read(sip->regmap, SIP3510_REG_ALS_DATA, buf, sizeof(buf));
		if (ret)
			return ret;
		*ch0 = get_unaligned_be16(&buf[0]);
		*ch1 = get_unaligned_be16(&buf[2]);

		gain = sip->gain;
		if (max(*ch0, *ch1) > SIP3510_ALS_HIGH && gain > 0)
			gain--;
		else if (max(*ch0, *ch1) < SIP3510_ALS_LOW &&
			 gain < ARRAY_SIZE(sip3510_gains) - 1)
			gain++;
		else
			return 0;

		ret = regmap_write(sip->regmap, SIP3510_REG_ALS_GAIN,
				   sip3510_gains[gain].reg);
		if (ret)
			return ret;
		sip->gain = gain;

		/* The sample that is running still has some of the old gain. */
		msleep(2 * SIP3510_START_MS);
	}
}

static int sip3510_read_lux(struct sip3510 *sip, int *val, int *val2)
{
	u32 factor, rem;
	u16 ch0, ch1;
	u64 millilux;
	int ret;

	guard(mutex)(&sip->lock);

	ret = sip3510_read_light(sip, &ch0, &ch1);
	if (ret)
		return ret;

	/* The kind of light: the factor depends on the ratio of the channels. */
	if (ch0 * 100 < ch1 * 62)
		factor = 190044;
	else if (ch0 * 100 < ch1 * 171)
		factor = 73672;
	else if (ch0 * 100 < ch1 * 276)
		factor = 61744;
	else
		factor = 43385;

	/* lux = channel 1 * factor / 10 / (gain * time in ms) */
	millilux = div64_u64((u64)ch1 * factor * 100000000,
			     (u64)sip3510_gains[sip->gain].milli * SIP3510_ALS_TIME_US);
	*val = div_u64_rem(millilux, 1000, &rem);
	*val2 = rem * 1000;

	return IIO_VAL_INT_PLUS_MICRO;
}

static int sip3510_read_proximity(struct sip3510 *sip, int *val)
{
	__be16 buf;
	int ret;

	ret = regmap_bulk_read(sip->regmap, SIP3510_REG_PS_DATA, &buf, sizeof(buf));
	if (ret)
		return ret;

	*val = be16_to_cpu(buf);

	return IIO_VAL_INT;
}

static int sip3510_read_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int *val, int *val2, long mask)
{
	struct sip3510 *sip = iio_priv(indio_dev);
	struct device *dev = regmap_get_device(sip->regmap);
	int ret;

	ret = pm_runtime_resume_and_get(dev);
	if (ret)
		return ret;

	if (chan->type == IIO_PROXIMITY && mask == IIO_CHAN_INFO_RAW)
		ret = sip3510_read_proximity(sip, val);
	else if (chan->type == IIO_LIGHT && mask == IIO_CHAN_INFO_PROCESSED)
		ret = sip3510_read_lux(sip, val, val2);
	else
		ret = -EINVAL;

	pm_runtime_mark_last_busy(dev);
	pm_runtime_put_autosuspend(dev);

	return ret;
}

static const struct iio_info sip3510_info = {
	.read_raw = sip3510_read_raw,
};

static ssize_t sip3510_read_near_level(struct iio_dev *indio_dev, uintptr_t priv,
				       const struct iio_chan_spec *chan, char *buf)
{
	struct sip3510 *sip = iio_priv(indio_dev);

	return sysfs_emit(buf, "%u\n", sip->near_level);
}

static const struct iio_chan_spec_ext_info sip3510_ext_info[] = {
	{
		.name = "nearlevel",
		.shared = IIO_SEPARATE,
		.read = sip3510_read_near_level,
	},
	{ }
};

static const struct iio_chan_spec sip3510_channels[] = {
	{
		.type = IIO_LIGHT,
		.info_mask_separate = BIT(IIO_CHAN_INFO_PROCESSED),
	},
	{
		.type = IIO_PROXIMITY,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
		.ext_info = sip3510_ext_info,
	},
};

static int sip3510_probe(struct i2c_client *client)
{
	static const char * const supplies[] = { "vdd", "vddio" };
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct sip3510 *sip;
	unsigned int id;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*sip));
	if (!indio_dev)
		return -ENOMEM;

	sip = iio_priv(indio_dev);
	i2c_set_clientdata(client, sip);
	sip->gain = 1;
	device_property_read_u32(dev, "proximity-near-level", &sip->near_level);

	ret = devm_mutex_init(dev, &sip->lock);
	if (ret)
		return ret;

	sip->regmap = devm_regmap_init_i2c(client, &sip3510_regmap_config);
	if (IS_ERR(sip->regmap))
		return PTR_ERR(sip->regmap);

	ret = devm_regulator_bulk_get_enable(dev, ARRAY_SIZE(supplies), supplies);
	if (ret)
		return dev_err_probe(dev, ret, "cannot enable the supplies\n");

	/* Time to start up after the supplies come on. */
	msleep(20);

	ret = regmap_read(sip->regmap, SIP3510_REG_CHIP_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the chip ID\n");
	if (id != SIP3510_CHIP_ID)
		return dev_err_probe(dev, -ENODEV, "unknown chip ID 0x%02x\n", id);

	ret = sip3510_setup(sip);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up the chip\n");

	ret = devm_add_action_or_reset(dev, sip3510_stop_action, sip);
	if (ret)
		return ret;

	pm_runtime_set_autosuspend_delay(dev, SIP3510_AUTOSUSPEND_MS);
	pm_runtime_use_autosuspend(dev);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;

	indio_dev->name = "sip3510";
	indio_dev->info = &sip3510_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = sip3510_channels;
	indio_dev->num_channels = ARRAY_SIZE(sip3510_channels);

	return devm_iio_device_register(dev, indio_dev);
}

static int sip3510_runtime_suspend(struct device *dev)
{
	return sip3510_stop(dev_get_drvdata(dev));
}

static int sip3510_runtime_resume(struct device *dev)
{
	return sip3510_start(dev_get_drvdata(dev));
}

static DEFINE_RUNTIME_DEV_PM_OPS(sip3510_pm_ops, sip3510_runtime_suspend,
				 sip3510_runtime_resume, NULL);

static const struct of_device_id sip3510_of_match[] = {
	{ .compatible = "sip,sip3510" },
	{ }
};
MODULE_DEVICE_TABLE(of, sip3510_of_match);

static const struct i2c_device_id sip3510_id[] = {
	{ "sip3510" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sip3510_id);

static struct i2c_driver sip3510_driver = {
	.driver = {
		.name = "sip3510",
		.of_match_table = sip3510_of_match,
		.pm = pm_ptr(&sip3510_pm_ops),
	},
	.probe = sip3510_probe,
	.id_table = sip3510_id,
};
module_i2c_driver(sip3510_driver);

MODULE_AUTHOR("julieff <julieff@users.noreply.github.com>");
MODULE_DESCRIPTION("SIP3510 ambient light and proximity sensor driver");
MODULE_LICENSE("GPL");
