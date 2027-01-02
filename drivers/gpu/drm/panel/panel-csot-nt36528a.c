// SPDX-License-Identifier: GPL-2.0-only
/*
 * CSOT NT36528A 720x1640 video mode panel of the Motorola Moto G06.
 * Commands, timings and power order are those of the vendor's GPL module.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <video/mipi_display.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

/* The vendor's limit outside its sunlight boost, and its mid-scale. */
#define CSOT_MAX_BRIGHTNESS	1555
#define CSOT_DEF_BRIGHTNESS	484

struct csot_nt36528a {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *reset;
	struct regulator *vddpos;
	struct regulator *vddneg;
	bool prepared;
};

static inline struct csot_nt36528a *to_csot(struct drm_panel *panel)
{
	return container_of(panel, struct csot_nt36528a, panel);
}

static void csot_set_reset(struct csot_nt36528a *ctx, int asserted, int ms)
{
	gpiod_set_value_cansleep(ctx->reset, asserted);
	msleep(ms);
}

static void csot_init_sequence(struct mipi_dsi_multi_context *ctx)
{
	mipi_dsi_generic_write_seq_multi(ctx, 0xff, 0x23);
	mipi_dsi_generic_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x10, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x11, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x12, 0xb9);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x15, 0xe3);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x16, 0x14);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x03, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x30, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x31, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x32, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x33, 0xfb);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x34, 0xf6);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x35, 0xf2);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x36, 0xf0);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x37, 0xee);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x38, 0xec);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x39, 0xea);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3a, 0xe8);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3b, 0xe6);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3d, 0xe4);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3f, 0xe2);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x40, 0xe0);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x41, 0xde);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x58, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x59, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5a, 0xf8);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5b, 0xee);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5c, 0xe4);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5d, 0xdc);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5e, 0xd8);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5f, 0xd4);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x60, 0xcd);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x61, 0xc9);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x62, 0xc5);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x63, 0xc1);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x64, 0xbf);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x65, 0xbd);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x66, 0xbb);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x67, 0xb9);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x19, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1a, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1b, 0x10);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1c, 0x20);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1d, 0x24);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1e, 0x26);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1f, 0x28);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x20, 0x2a);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x21, 0x2c);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x22, 0x2e);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x23, 0x30);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x24, 0x32);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x25, 0x34);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x26, 0x36);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x27, 0x38);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x28, 0x3a);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x29, 0x10);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x2b, 0x3f);
	mipi_dsi_generic_write_seq_multi(ctx, 0xff, 0x20);
	mipi_dsi_generic_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(ctx, 0xc0, 0x02, 0x03, 0x05, 0x06, 0x08, 0x0c, 0x10, 0x12,
					  0x20, 0x2c, 0x30, 0x30, 0x2c, 0x24, 0x24, 0x20);
	mipi_dsi_generic_write_seq_multi(ctx, 0xc1, 0x1a, 0x18, 0x16, 0x14, 0x10, 0x0c, 0x08, 0x06,
					  0x05, 0x04, 0x03, 0x02);
	mipi_dsi_generic_write_seq_multi(ctx, 0xc2, 0x02, 0x03, 0x05, 0x06, 0x08, 0x0c, 0x10, 0x12,
					  0x20, 0x2c, 0x30, 0x30, 0x2c, 0x24, 0x24, 0x20);
	mipi_dsi_generic_write_seq_multi(ctx, 0xc3, 0x1a, 0x18, 0x16, 0x14, 0x10, 0x0c, 0x08, 0x06,
					  0x05, 0x04, 0x03, 0x02);
	mipi_dsi_generic_write_seq_multi(ctx, 0xc4, 0x02, 0x03, 0x05, 0x06, 0x08, 0x0c, 0x10, 0x12,
					  0x20, 0x2c, 0x30, 0x30, 0x2c, 0x24, 0x24, 0x20);
	mipi_dsi_generic_write_seq_multi(ctx, 0xc5, 0x1a, 0x18, 0x16, 0x14, 0x10, 0x0c, 0x08, 0x06,
					  0x05, 0x04, 0x03, 0x02);
	mipi_dsi_generic_write_seq_multi(ctx, 0xff, 0x23);
	mipi_dsi_generic_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x8d, 0x01);
	mipi_dsi_generic_write_seq_multi(ctx, 0xff, 0x27);
	mipi_dsi_generic_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5f, 0x01);
	mipi_dsi_generic_write_seq_multi(ctx, 0xff, 0x10);
	mipi_dsi_generic_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(ctx, 0xba, 0x03);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x51, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x53, 0x2c);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x68, 0x03, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x55, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x35, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x11);
	mipi_dsi_msleep(ctx, 100);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x29);
	mipi_dsi_msleep(ctx, 40);
}

static int csot_prepare(struct drm_panel *panel)
{
	struct csot_nt36528a *csot = to_csot(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = csot->dsi };
	struct device *dev = &csot->dsi->dev;
	u8 id[3] = {};
	int ret, i;

	csot_set_reset(csot, 1, 5);

	ret = regulator_enable(csot->vddpos);
	if (ret)
		return ret;
	ret = regulator_enable(csot->vddneg);
	if (ret) {
		regulator_disable(csot->vddpos);
		return ret;
	}

	/* Release, then two more pulses, as the vendor does before init. */
	for (i = 0; i < 2; i++) {
		csot_set_reset(csot, 0, 5);
		csot_set_reset(csot, 1, 5);
	}
	csot_set_reset(csot, 0, 10);

	/* The panel sends one byte unless told how many are wanted. */
	mipi_dsi_set_maximum_return_packet_size(csot->dsi, sizeof(id));
	ret = mipi_dsi_dcs_read(csot->dsi, 0x04, id, sizeof(id));
	/*
	 * Phones of this model are also built with other panels, which must
	 * not get this one's commands. 01 68 is this one; a panel that does
	 * not answer is not known to be it.
	 */
	if (ret >= 0)
		dev_info(dev, "panel ID %3ph\n", id);
	if (ret < 0 || id[0] != 0x01 || id[1] != 0x68) {
		dev_err(dev, "not the CSOT NT36528A (%d), leaving it alone\n", ret);
		regulator_disable(csot->vddneg);
		regulator_disable(csot->vddpos);
		return ret < 0 ? ret : -ENODEV;
	}

	csot_init_sequence(&ctx);
	if (ctx.accum_err) {
		regulator_disable(csot->vddneg);
		regulator_disable(csot->vddpos);
		return ctx.accum_err;
	}

	csot->prepared = true;
	return 0;
}

static int csot_unprepare(struct drm_panel *panel)
{
	struct csot_nt36528a *csot = to_csot(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = csot->dsi };

	csot->prepared = false;

	mipi_dsi_dcs_set_display_brightness_multi(&ctx, 0);
	mipi_dsi_dcs_set_display_off_multi(&ctx);
	mipi_dsi_msleep(&ctx, 1);
	mipi_dsi_dcs_enter_sleep_mode_multi(&ctx);
	mipi_dsi_msleep(&ctx, 60);

	regulator_disable(csot->vddneg);
	msleep(3);
	regulator_disable(csot->vddpos);

	return 0;
}

/*
 * The refresh rates differ only in the vertical front porch, as in the
 * vendor's driver; the panel needs no commands for them.
 * The vendor runs the link at 1254 Mbit/s per lane (pll_clk 627) and
 * widens the horizontal front porch to suit; mtk_dsi derives the link rate
 * from the pixel clock, so these modes do both. With the vendor's 186919 kHz
 * and htotal 780 the blanking cannot hold the per-line HS/LP switch and the
 * panel runs at about 54.5 Hz instead of 60.
 */
#define CSOT_MODE(_vfp, _type)				\
	.clock = 209000,				\
	.hdisplay = 720,				\
	.hsync_start = 720 + 120,			\
	.hsync_end = 720 + 120 + 4,			\
	.htotal = 720 + 120 + 4 + 28,			\
	.vdisplay = 1640,				\
	.vsync_start = 1640 + (_vfp),			\
	.vsync_end = 1640 + (_vfp) + 2,			\
	.vtotal = 1640 + (_vfp) + 2 + 24,		\
	.width_mm = 70,					\
	.height_mm = 160,				\
	.type = DRM_MODE_TYPE_DRIVER | (_type)

static const struct drm_display_mode csot_modes[] = {
	{ CSOT_MODE(331, DRM_MODE_TYPE_PREFERRED) },	/* 120 Hz */
	{ CSOT_MODE(996, 0) },				/* 90 Hz */
	{ CSOT_MODE(2328, 0) },				/* 60 Hz */
};

static int csot_get_modes(struct drm_panel *panel,
			  struct drm_connector *connector)
{
	struct drm_display_mode *mode;
	int i;

	for (i = 0; i < ARRAY_SIZE(csot_modes); i++) {
		mode = drm_mode_duplicate(connector->dev, &csot_modes[i]);
		if (!mode)
			return i ? i : -ENOMEM;

		drm_mode_set_name(mode);
		drm_mode_probed_add(connector, mode);
	}

	connector->display_info.width_mm = csot_modes[0].width_mm;
	connector->display_info.height_mm = csot_modes[0].height_mm;

	return i;
}

static const struct drm_panel_funcs csot_funcs = {
	.prepare = csot_prepare,
	.unprepare = csot_unprepare,
	.get_modes = csot_get_modes,
};

/* The panel dims its own backlight: DCS 0x51 with a 12-bit value. */
static int csot_bl_update_status(struct backlight_device *bl)
{
	struct csot_nt36528a *csot = bl_get_data(bl);

	if (!csot->prepared)
		return 0;

	return mipi_dsi_dcs_set_display_brightness_large(csot->dsi,
					backlight_get_brightness(bl));
}

static const struct backlight_ops csot_bl_ops = {
	.update_status = csot_bl_update_status,
};

static int csot_probe(struct mipi_dsi_device *dsi)
{
	static const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = CSOT_DEF_BRIGHTNESS,
		.max_brightness = CSOT_MAX_BRIGHTNESS,
	};
	struct device *dev = &dsi->dev;
	struct csot_nt36528a *csot;
	int ret;

	csot = devm_drm_panel_alloc(dev, struct csot_nt36528a, panel,
				    &csot_funcs, DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(csot))
		return PTR_ERR(csot);

	csot->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, csot);

	/* Not in reset: the panel keeps showing what the bootloader drew. */
	csot->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(csot->reset))
		return dev_err_probe(dev, PTR_ERR(csot->reset), "no reset GPIO\n");

	csot->vddpos = devm_regulator_get(dev, "vddpos");
	if (IS_ERR(csot->vddpos))
		return dev_err_probe(dev, PTR_ERR(csot->vddpos), "no vddpos\n");
	csot->vddneg = devm_regulator_get(dev, "vddneg");
	if (IS_ERR(csot->vddneg))
		return dev_err_probe(dev, PTR_ERR(csot->vddneg), "no vddneg\n");

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
			  MIPI_DSI_MODE_LPM;

	/* The commands need the DSI host already powered. */
	csot->panel.prepare_prev_first = true;
	csot->panel.backlight = devm_backlight_device_register(dev,
				dev_name(dev), dev, csot, &csot_bl_ops, &props);
	if (IS_ERR(csot->panel.backlight))
		return PTR_ERR(csot->panel.backlight);

	drm_panel_add(&csot->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&csot->panel);
		return dev_err_probe(dev, ret, "cannot attach to the DSI host\n");
	}

	return 0;
}

static void csot_remove(struct mipi_dsi_device *dsi)
{
	struct csot_nt36528a *csot = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&csot->panel);
}

static const struct of_device_id csot_of_match[] = {
	{ .compatible = "csot,nt36528a-lagos" },
	{ }
};
MODULE_DEVICE_TABLE(of, csot_of_match);

static struct mipi_dsi_driver csot_driver = {
	.probe = csot_probe,
	.remove = csot_remove,
	.driver = {
		.name = "panel-csot-nt36528a",
		.of_match_table = csot_of_match,
	},
};
module_mipi_dsi_driver(csot_driver);

MODULE_DESCRIPTION("CSOT NT36528A DSI panel of the Motorola Moto G06");
MODULE_LICENSE("GPL");
