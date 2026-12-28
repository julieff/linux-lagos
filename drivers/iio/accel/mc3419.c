// SPDX-License-Identifier: GPL-2.0-only
/*
 * mCube MC3419 3-axis accelerometer on SPI
 *
 * The register names and the order of the setup are those of mCube's public
 * example driver (mCube_mc34x9_arduino_driver).
 *
 * Copyright (C) 2026 julieff
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/iio/iio.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/pm.h>
#include <linux/regulator/consumer.h>
#include <linux/spi/spi.h>
#include <linux/unaligned.h>

#define MC3419_REG_INTR_CTRL		0x06
#define MC3419_REG_MODE			0x07
#define MC3419_MODE_MASK		GENMASK(1, 0)
#define MC3419_MODE_WAKE		1
#define MC3419_MODE_STANDBY		3
#define MC3419_REG_SAMPLE_RATE		0x08
#define MC3419_SAMPLE_RATE_50HZ		0x11
#define MC3419_REG_XOUT			0x0d
#define MC3419_REG_CHIP_ID		0x18
#define MC3419_CHIP_ID			0xa4
#define MC3419_REG_RANGE		0x20
#define MC3419_RANGE_MASK		GENMASK(6, 4)
#define MC3419_RANGE_8G			2

#define MC3419_SPI_READ			BIT(7)

/* The first sample is ready one period (20 ms) after waking up. */
#define MC3419_WAKE_MS			50

struct mc3419 {
	struct spi_device *spi;
	struct iio_mount_matrix orientation;
};

static int mc3419_read(struct mc3419 *mc, u8 reg, void *buf, size_t len)
{
	/* The chip sends its answer after one idle byte. */
	u8 cmd[2] = { reg | MC3419_SPI_READ, 0 };

	return spi_write_then_read(mc->spi, cmd, sizeof(cmd), buf, len);
}

static int mc3419_write(struct mc3419 *mc, u8 reg, u8 val)
{
	u8 cmd[2] = { reg, val };

	return spi_write_then_read(mc->spi, cmd, sizeof(cmd), NULL, 0);
}

static int mc3419_update(struct mc3419 *mc, u8 reg, u8 mask, u8 val)
{
	u8 old, new;
	int ret;

	ret = mc3419_read(mc, reg, &old, 1);
	if (ret)
		return ret;

	ret = mc3419_write(mc, reg, (old & ~mask) | val);
	if (ret)
		return ret;

	ret = mc3419_read(mc, reg, &new, 1);
	if (ret)
		return ret;

	return (new & mask) == val ? 0 : -EIO;
}

static int mc3419_set_mode(struct mc3419 *mc, u8 mode)
{
	return mc3419_update(mc, MC3419_REG_MODE, MC3419_MODE_MASK, mode);
}

static int mc3419_setup(struct mc3419 *mc)
{
	int ret;

	/* The settings can only be changed in standby. */
	ret = mc3419_set_mode(mc, MC3419_MODE_STANDBY);
	if (ret)
		return ret;

	ret = mc3419_write(mc, MC3419_REG_INTR_CTRL, 0);
	if (ret)
		return ret;

	ret = mc3419_update(mc, MC3419_REG_RANGE, MC3419_RANGE_MASK,
			    FIELD_PREP(MC3419_RANGE_MASK, MC3419_RANGE_8G));
	if (ret)
		return ret;

	ret = mc3419_write(mc, MC3419_REG_SAMPLE_RATE, MC3419_SAMPLE_RATE_50HZ);
	if (ret)
		return ret;

	ret = mc3419_set_mode(mc, MC3419_MODE_WAKE);
	if (ret)
		return ret;

	msleep(MC3419_WAKE_MS);

	return 0;
}

static int mc3419_read_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int *val, int *val2, long mask)
{
	struct mc3419 *mc = iio_priv(indio_dev);
	u8 buf[2];
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = mc3419_read(mc, chan->address, buf, sizeof(buf));
		if (ret)
			return ret;
		*val = (s16)get_unaligned_le16(buf);
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		/* +-8 g in 16 bits: 8 * 9.80665 / 32768 m/s^2 */
		*val = 0;
		*val2 = 2394202;
		return IIO_VAL_INT_PLUS_NANO;
	case IIO_CHAN_INFO_SAMP_FREQ:
		*val = 50;
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static const struct iio_info mc3419_info = {
	.read_raw = mc3419_read_raw,
};

static const struct iio_mount_matrix *
mc3419_get_mount_matrix(const struct iio_dev *indio_dev,
			const struct iio_chan_spec *chan)
{
	struct mc3419 *mc = iio_priv(indio_dev);

	return &mc->orientation;
}

static const struct iio_chan_spec_ext_info mc3419_ext_info[] = {
	IIO_MOUNT_MATRIX(IIO_SHARED_BY_DIR, mc3419_get_mount_matrix),
	{ }
};

#define MC3419_CHANNEL(_axis, _index) {					\
	.type = IIO_ACCEL,						\
	.modified = 1,							\
	.channel2 = IIO_MOD_##_axis,					\
	.address = MC3419_REG_XOUT + 2 * (_index),			\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),			\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE) |		\
				    BIT(IIO_CHAN_INFO_SAMP_FREQ),	\
	.ext_info = mc3419_ext_info,					\
}

static const struct iio_chan_spec mc3419_channels[] = {
	MC3419_CHANNEL(X, 0),
	MC3419_CHANNEL(Y, 1),
	MC3419_CHANNEL(Z, 2),
};

static void mc3419_standby(void *data)
{
	mc3419_set_mode(data, MC3419_MODE_STANDBY);
}

static int mc3419_probe(struct spi_device *spi)
{
	static const char * const supplies[] = { "vdd", "vddio" };
	struct device *dev = &spi->dev;
	struct iio_dev *indio_dev;
	struct mc3419 *mc;
	u8 id;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*mc));
	if (!indio_dev)
		return -ENOMEM;

	mc = iio_priv(indio_dev);
	mc->spi = spi;

	ret = devm_regulator_bulk_get_enable(dev, ARRAY_SIZE(supplies), supplies);
	if (ret)
		return dev_err_probe(dev, ret, "cannot enable the supplies\n");

	ret = iio_read_mount_matrix(dev, &mc->orientation);
	if (ret)
		return ret;

	/* Time to start up after the supplies come on. */
	msleep(20);

	ret = mc3419_read(mc, MC3419_REG_CHIP_ID, &id, 1);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the chip ID\n");
	if (id != MC3419_CHIP_ID)
		return dev_err_probe(dev, -ENODEV, "unknown chip ID 0x%02x\n", id);

	ret = devm_add_action_or_reset(dev, mc3419_standby, mc);
	if (ret)
		return ret;

	ret = mc3419_setup(mc);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up the chip\n");

	spi_set_drvdata(spi, mc);

	indio_dev->name = "mc3419";
	indio_dev->info = &mc3419_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = mc3419_channels;
	indio_dev->num_channels = ARRAY_SIZE(mc3419_channels);

	return devm_iio_device_register(dev, indio_dev);
}

static int mc3419_suspend(struct device *dev)
{
	return mc3419_set_mode(dev_get_drvdata(dev), MC3419_MODE_STANDBY);
}

static int mc3419_resume(struct device *dev)
{
	return mc3419_setup(dev_get_drvdata(dev));
}

static DEFINE_SIMPLE_DEV_PM_OPS(mc3419_pm_ops, mc3419_suspend, mc3419_resume);

static const struct of_device_id mc3419_of_match[] = {
	{ .compatible = "mcube,mc3419" },
	{ }
};
MODULE_DEVICE_TABLE(of, mc3419_of_match);

static const struct spi_device_id mc3419_id[] = {
	{ "mc3419" },
	{ }
};
MODULE_DEVICE_TABLE(spi, mc3419_id);

static struct spi_driver mc3419_driver = {
	.driver = {
		.name = "mc3419",
		.of_match_table = mc3419_of_match,
		.pm = pm_sleep_ptr(&mc3419_pm_ops),
	},
	.probe = mc3419_probe,
	.id_table = mc3419_id,
};
module_spi_driver(mc3419_driver);

MODULE_AUTHOR("julieff <julieff@users.noreply.github.com>");
MODULE_DESCRIPTION("mCube MC3419 accelerometer driver");
MODULE_LICENSE("GPL");
