// SPDX-License-Identifier: GPL-2.0-only
/* Power, registers and RAM images of the MT6768 connectivity chip. */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/reset.h>
#include <linux/unaligned.h>

#include "mtk-consys.h"

/* infracfg: which memory the chip sees behind its own addresses */
#define INFRA_CONN_EMI_MAP		0x380
#define   INFRA_CONN_EMI_BASE		GENMASK(11, 0)
#define INFRA_CONN_PERI_MAP		0x388
#define   INFRA_CONN_PERI_BASE		GENMASK(27, 16)
#define   INFRA_PERI_BASE		0x10

#define MCU_EMI_CTRL			0x150
#define   MCU_EMI_CTRL_SW		BIT(21)
#define MCU_ROM_STATE			0x600
#define   MCU_ROM_READY			0x1d1e
#define MISC_OFF_VERSION		0x10
#define   MISC_OFF_VERSION_MT6768	0x10020501
#define AFE_WBG_PLL_03			0x34
#define   AFE_WBG_PLL_03_MASK		GENMASK(20, 19)
#define   AFE_WBG_PLL_03_VAL		BIT(19)
#define MISC_ON_XO_STABLE		0x200
#define   MISC_ON_XO_STABLE_MASK	GENMASK(15, 0)
#define   MISC_ON_XO_STABLE_VAL		0x708
#define MISC_ON_XO_ACK			0x204
#define   MISC_ON_XO_ACK_MASK		(GENMASK(15, 8) | BIT(0))
#define   MISC_ON_XO_ACK_VAL		0x600
#define MISC_ON_RESTORE			0x600
#define   MISC_ON_RESTORE_DONE		BIT(23)

#define RAM_HDR_LEN			48
#define RAM_HDR_ADDR			0x18
#define RAM_ADDR_OFFSET			0xffff00

static const char * const ram_images[] = {
	MTK_CONSYS_FW_DIR "soc1_0_ram_bt_1a_1_hdr.bin",
	MTK_CONSYS_FW_DIR "soc1_0_ram_wifi_1a_1_hdr.bin",
	MTK_CONSYS_FW_DIR "soc1_0_ram_mcu_1a_1_hdr.bin",
};

MODULE_FIRMWARE(MTK_CONSYS_FW_DIR "soc1_0_ram_bt_1a_1_hdr.bin");
MODULE_FIRMWARE(MTK_CONSYS_FW_DIR "soc1_0_ram_wifi_1a_1_hdr.bin");
MODULE_FIRMWARE(MTK_CONSYS_FW_DIR "soc1_0_ram_mcu_1a_1_hdr.bin");

static void consys_rmw(void __iomem *reg, u32 mask, u32 val)
{
	writel((readl(reg) & ~mask) | val, reg);
}

static int consys_load_ram_image(struct mtk_consys *cs, const char *name)
{
	const struct firmware *fw;
	size_t offset, len;
	int ret;

	ret = request_firmware(&fw, name, cs->dev);
	if (ret)
		return dev_err_probe(cs->dev, ret, "cannot load %s\n", name);

	if (fw->size <= RAM_HDR_LEN) {
		dev_err(cs->dev, "%s is too short (%zu bytes)\n", name,
			fw->size);
		ret = -EINVAL;
		goto out;
	}

	offset = get_unaligned_le32(fw->data + RAM_HDR_ADDR) & RAM_ADDR_OFFSET;
	len = fw->size - RAM_HDR_LEN;
	if (offset >= resource_size(&cs->mem_res) ||
	    len > resource_size(&cs->mem_res) - offset) {
		dev_err(cs->dev, "%s does not fit: %zu bytes at %#zx\n", name,
			len, offset);
		ret = -EINVAL;
		goto out;
	}

	memcpy_toio(cs->mem + offset, fw->data + RAM_HDR_LEN, len);
out:
	release_firmware(fw);
	return ret;
}

static int consys_supplies_on(struct mtk_consys *cs)
{
	int ret;

	ret = regulator_set_voltage(cs->vcn33, 3300000, 3300000);
	if (ret)
		return dev_err_probe(cs->dev, ret, "cannot set vcn33\n");
	ret = regulator_enable(cs->vcn18);
	if (ret)
		return dev_err_probe(cs->dev, ret, "cannot enable vcn18\n");
	ret = regulator_enable(cs->vcn33);
	if (ret) {
		dev_err(cs->dev, "cannot enable vcn33: %d\n", ret);
		goto err_vcn18;
	}
	/* The ROM reads the radio's fuses first, which need this supply */
	ret = regulator_enable(cs->vcn28);
	if (ret) {
		dev_err(cs->dev, "cannot enable vcn28: %d\n", ret);
		goto err_vcn33;
	}
	cs->vcn28_on = true;
	return 0;

err_vcn33:
	regulator_disable(cs->vcn33);
err_vcn18:
	regulator_disable(cs->vcn18);
	return ret;
}

void mtk_consys_hw_calibrated(struct mtk_consys *cs)
{
	if (cs->vcn28_on)
		regulator_disable(cs->vcn28);
	cs->vcn28_on = false;
}

static void consys_supplies_off(struct mtk_consys *cs)
{
	mtk_consys_hw_calibrated(cs);
	regulator_disable(cs->vcn33);
	regulator_disable(cs->vcn18);
}

static void consys_setup_registers(struct mtk_consys *cs)
{
	/* The radio shares the SoC's crystal: how long that takes to settle */
	consys_rmw(cs->misc_on + MISC_ON_XO_STABLE, MISC_ON_XO_STABLE_MASK,
		   MISC_ON_XO_STABLE_VAL);
	consys_rmw(cs->misc_on + MISC_ON_XO_ACK, MISC_ON_XO_ACK_MASK,
		   MISC_ON_XO_ACK_VAL);
	/* The chip's hardware asks for memory access by itself */
	consys_rmw(cs->mcu + MCU_EMI_CTRL, MCU_EMI_CTRL_SW, 0);
	consys_rmw(cs->misc_on + MISC_ON_RESTORE, 0, MISC_ON_RESTORE_DONE);
	/* Keeps the radio's PLL locked at low temperature */
	consys_rmw(cs->afe + AFE_WBG_PLL_03, AFE_WBG_PLL_03_MASK,
		   AFE_WBG_PLL_03_VAL);
}

int mtk_consys_hw_on(struct mtk_consys *cs)
{
	unsigned int i;
	u32 val;
	int ret;

	ret = consys_supplies_on(cs);
	if (ret)
		return ret;

	ret = pinctrl_select_state(cs->pinctrl, cs->pins_on);
	if (ret)
		goto err_supplies;
	usleep_range(150, 200);

	ret = reset_control_assert(cs->reset);
	if (ret)
		goto err_pins;
	ret = pm_runtime_resume_and_get(cs->dev);
	if (ret) {
		dev_err(cs->dev, "cannot switch the power domain on: %d\n",
			ret);
		goto err_pins;
	}
	usleep_range(10, 20);

	regmap_update_bits(cs->infracfg, INFRA_CONN_EMI_MAP,
			   INFRA_CONN_EMI_BASE,
			   FIELD_PREP(INFRA_CONN_EMI_BASE,
				      cs->mem_res.start >> 24));
	regmap_update_bits(cs->infracfg, INFRA_CONN_PERI_MAP,
			   INFRA_CONN_PERI_BASE,
			   FIELD_PREP(INFRA_CONN_PERI_BASE, INFRA_PERI_BASE));

	ret = read_poll_timeout(readl, cs->version,
				cs->version == MISC_OFF_VERSION_MT6768,
				20000, 200000, false,
				cs->misc_off + MISC_OFF_VERSION);
	if (ret) {
		dev_err(cs->dev, "unexpected chip version %#x\n", cs->version);
		goto err_domain;
	}

	/* Host and chip leave each other notes in there: start with none. */
	memset_io(cs->mem, 0, resource_size(&cs->mem_res));
	for (i = 0; i < ARRAY_SIZE(ram_images); i++) {
		ret = consys_load_ram_image(cs, ram_images[i]);
		if (ret)
			goto err_domain;
	}

	consys_setup_registers(cs);

	ret = reset_control_deassert(cs->reset);
	if (ret)
		goto err_domain;
	ret = read_poll_timeout(readl, val, val == MCU_ROM_READY, 20000,
				200000, false, cs->mcu + MCU_ROM_STATE);
	if (ret) {
		dev_err(cs->dev, "the chip's ROM did not start (%#x)\n", val);
		goto err_reset;
	}
	msleep(20);

	cs->powered = true;
	return 0;

err_reset:
	reset_control_assert(cs->reset);
err_domain:
	pm_runtime_put_sync(cs->dev);
err_pins:
	pinctrl_select_state(cs->pinctrl, cs->pins_off);
err_supplies:
	consys_supplies_off(cs);
	return ret;
}

void mtk_consys_hw_off(struct mtk_consys *cs)
{
	if (!cs->powered)
		return;

	cs->powered = false;
	reset_control_assert(cs->reset);
	pm_runtime_put_sync(cs->dev);
	pinctrl_select_state(cs->pinctrl, cs->pins_off);
	consys_supplies_off(cs);
}

/*
 * These registers lie inside the Wi-Fi block, and the Wi-Fi driver needs some
 * of them too. It claims the block, so this only maps them.
 */
static void __iomem *consys_map(struct mtk_consys *cs, struct device_node *np,
				const char *name)
{
	int index = of_property_match_string(np, "reg-names", name);
	void __iomem *base;
	struct resource res;
	int ret;

	if (index < 0)
		return IOMEM_ERR_PTR(index);
	ret = of_address_to_resource(np, index, &res);
	if (ret)
		return IOMEM_ERR_PTR(ret);
	base = devm_ioremap(cs->dev, res.start, resource_size(&res));
	return base ?: IOMEM_ERR_PTR(-ENOMEM);
}

static int consys_map_registers(struct mtk_consys *cs)
{
	const struct {
		const char *name;
		void __iomem **base;
	} maps[] = {
		{ "mcu", &cs->mcu },
		{ "misc-off", &cs->misc_off },
		{ "afe", &cs->afe },
		{ "misc-on", &cs->misc_on },
	};
	struct device_node *np;
	unsigned int i;
	int ret = 0;

	np = of_parse_phandle(cs->dev->of_node, "mediatek,consys", 0);
	if (!np)
		return dev_err_probe(cs->dev, -EINVAL, "no register node\n");

	for (i = 0; i < ARRAY_SIZE(maps) && !ret; i++) {
		*maps[i].base = consys_map(cs, np, maps[i].name);
		ret = PTR_ERR_OR_ZERO(*maps[i].base);
		if (ret)
			dev_err_probe(cs->dev, ret, "cannot map %s\n",
				      maps[i].name);
	}
	of_node_put(np);
	return ret;
}

int mtk_consys_hw_probe(struct mtk_consys *cs)
{
	struct device *dev = cs->dev;
	int ret;

	ret = consys_map_registers(cs);
	if (ret)
		return ret;

	cs->infracfg = syscon_regmap_lookup_by_phandle(dev->of_node,
						       "mediatek,infracfg");
	if (IS_ERR(cs->infracfg))
		return dev_err_probe(dev, PTR_ERR(cs->infracfg),
				     "no infracfg\n");
	cs->reset = devm_reset_control_get_exclusive(dev, NULL);
	if (IS_ERR(cs->reset))
		return dev_err_probe(dev, PTR_ERR(cs->reset), "no reset\n");
	cs->vcn18 = devm_regulator_get(dev, "vcn18");
	if (IS_ERR(cs->vcn18))
		return dev_err_probe(dev, PTR_ERR(cs->vcn18), "no vcn18\n");
	cs->vcn28 = devm_regulator_get(dev, "vcn28");
	if (IS_ERR(cs->vcn28))
		return dev_err_probe(dev, PTR_ERR(cs->vcn28), "no vcn28\n");
	cs->vcn33 = devm_regulator_get(dev, "vcn33");
	if (IS_ERR(cs->vcn33))
		return dev_err_probe(dev, PTR_ERR(cs->vcn33), "no vcn33\n");

	cs->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(cs->pinctrl))
		return dev_err_probe(dev, PTR_ERR(cs->pinctrl), "no pins\n");
	cs->pins_on = pinctrl_lookup_state(cs->pinctrl, PINCTRL_STATE_DEFAULT);
	cs->pins_off = pinctrl_lookup_state(cs->pinctrl, PINCTRL_STATE_SLEEP);
	if (IS_ERR(cs->pins_on) || IS_ERR(cs->pins_off))
		return dev_err_probe(dev, -EINVAL, "pin states missing\n");

	ret = of_reserved_mem_region_to_resource(dev->of_node, 0,
						 &cs->mem_res);
	if (ret)
		return dev_err_probe(dev, ret, "no shared memory\n");
	if (!IS_ALIGNED(cs->mem_res.start, SZ_16M))
		return dev_err_probe(dev, -EINVAL, "bad shared memory %pr\n",
				     &cs->mem_res);
	/* The memory setup code has claimed the region already. */
	cs->mem = devm_ioremap_wc(dev, cs->mem_res.start,
				  resource_size(&cs->mem_res));
	if (!cs->mem)
		return -ENOMEM;

	/*
	 * The serdev core switched the power domain on before probe, with the
	 * chip's processor free to run. Hold it in reset and let the domain go
	 * off, so that every start is a cold one.
	 */
	ret = reset_control_assert(cs->reset);
	if (ret)
		return ret;
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	ret = pm_runtime_resume_and_get(dev);
	if (ret)
		return ret;
	pm_runtime_put_sync(dev);

	return pinctrl_select_state(cs->pinctrl, cs->pins_off);
}
