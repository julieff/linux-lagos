// SPDX-License-Identifier: GPL-2.0-only
/*
 * Switching the modem on and off. The order and the values are those of
 * MediaTek's driver for this generation of modems.
 */

#include <linux/arm-smccc.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/reset.h>
#include <linux/soc/mediatek/mtk_sip_svc.h>

#include "mtk_ccci.h"

#define POLL_US			100
#define POLL_LIMIT_US		(2 * USEC_PER_SEC)

/* Requests to the secure firmware */
#define SMC_FLIGHT_MODE		7
#define SMC_MAILBOX_CLK_ON	14
#define SMC_MAILBOX_CLK_OFF	15

/* infracfg */
#define PERI2MD_RDY		0x228
#define MD2PERI_RDY		0x258
#define PERI2MD_SET		0x2a0
#define MD2PERI_SET		0x2a8
#define MD2PERI_CLR		0x2ac
#define PERI2MD_BIT		BIT(7)
#define MD2PERI_BIT		BIT(6)
#define AP2MD_DUMMY		0x370
#define AP2MD_DUMMY_BIT		BIT(0)
#define MD_SRCCLKENA		0xf0c
#define MD_SRCCLKENA_MASK	GENMASK(7, 0)
#define MD_SRCCLKENA_ON		0x21

/* apmixedsys */
#define AP_PLL_CON0		0x0
#define AP_PLL_CON0_MD		BIT(1)

/* core and rgu */
#define CORE_BOOT_SLAVE		0x24
#define RGU_WDT_MODE		0x100
#define RGU_WDT_OFF		0x55000030

#define VCORE_START_UV		800000
#define VMODEM_UV		750000

/* What a stop has to undo */
enum {
	ON_MAILBOX_SMC,
	ON_MAILBOX_CLKS,
	ON_MAILBOX,
	ON_DATA,
	ON_VCORE,
	ON_VMODEM,
	ON_MODEM_CLKS,
	ON_RADIO,
	ON_DOMAIN,
	ON_WDT_IRQ,
};

/*
 * Not all secure firmware knows these requests: that of the Moto G06 answers
 * SMCCC_RET_NOT_SUPPORTED to each, and the modem runs all the same.
 */
static void secure_call(struct mtk_ccci *cc, u32 request, u32 arg)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_KERNEL_CCCI_CONTROL, request, arg, 0, 0, 0, 0, 0, &res);
	if ((int)res.a0 == SMCCC_RET_NOT_SUPPORTED)
		dev_info_once(cc->dev, "the secure firmware has no modem requests\n");
	else if (res.a0)
		dev_info(cc->dev, "secure call %u(%u) returned 0x%lx\n", request, arg, res.a0);
}

/* Wait until (register & mask) == value. */
static int wait_reg(struct mtk_ccci *cc, void __iomem *reg, u32 mask, u32 value,
		    const char *name)
{
	u32 val;
	int ret;

	ret = readl_poll_timeout(reg, val, (val & mask) == value, POLL_US, POLL_LIMIT_US);
	if (ret)
		dev_err(cc->dev, "%s stays at 0x%08x\n", name, val);
	return ret;
}

static int wait_infra(struct mtk_ccci *cc, u32 reg, u32 mask, u32 value, const char *name)
{
	u32 val = 0;
	int ret;

	ret = regmap_read_poll_timeout(cc->infracfg, reg, val, (val & mask) == value,
				       POLL_US, POLL_LIMIT_US);
	if (ret)
		dev_err(cc->dev, "%s stays at 0x%08x\n", name, val);
	return ret;
}

static void set_bits(void __iomem *reg, u32 bits)
{
	writel(readl(reg) | bits, reg);
}

static int step_mailbox(struct mtk_ccci *cc)
{
	int ret;

	secure_call(cc, SMC_MAILBOX_CLK_ON, 0);
	__set_bit(ON_MAILBOX_SMC, &cc->on);
	ret = clk_bulk_prepare_enable(ARRAY_SIZE(cc->mailbox_clks), cc->mailbox_clks);
	if (ret)
		return ret;
	__set_bit(ON_MAILBOX_CLKS, &cc->on);
	ret = mtk_ccci_shm_prepare(cc);
	if (ret)
		return ret;
	ret = mtk_ccci_ccif_start(cc);
	if (ret)
		return ret;
	__set_bit(ON_MAILBOX, &cc->on);
	ret = mtk_ccci_dma_on(cc);
	if (ret)
		return ret;
	__set_bit(ON_DATA, &cc->on);
	return 0;
}

static int step_clocks(struct mtk_ccci *cc)
{
	int ret;

	ret = regulator_set_voltage(cc->vcore, VCORE_START_UV, INT_MAX);
	if (!ret)
		ret = regulator_enable(cc->vcore);
	if (ret)
		return ret;
	__set_bit(ON_VCORE, &cc->on);
	/* The running modem changes this voltage itself. The regulator core does
	 * not know, and ignores a request that is the same as the last one. So ask
	 * for something else first.
	 */
	ret = regulator_set_voltage(cc->vmodem, VMODEM_UV, VMODEM_UV + 1);
	if (!ret)
		ret = regulator_set_voltage(cc->vmodem, VMODEM_UV, VMODEM_UV);
	if (!ret)
		ret = regulator_enable(cc->vmodem);
	if (ret)
		return ret;
	__set_bit(ON_VMODEM, &cc->on);
	ret = clk_bulk_prepare_enable(ARRAY_SIZE(cc->modem_clks), cc->modem_clks);
	if (ret)
		return ret;
	__set_bit(ON_MODEM_CLKS, &cc->on);
	/* The clocks that the modem may ask for. Stays set, as in MediaTek's driver. */
	return regmap_update_bits(cc->infracfg, MD_SRCCLKENA, MD_SRCCLKENA_MASK,
				  MD_SRCCLKENA_ON);
}

static int step_domain(struct mtk_ccci *cc)
{
	int ret;

	secure_call(cc, SMC_FLIGHT_MODE, 0);
	__set_bit(ON_RADIO, &cc->on);
	ret = pm_runtime_resume_and_get(&cc->core_pdev->dev);
	/* The bootloader leaves the domain off, but its reset released. Switched
	 * on like that the modem is never reset, and its registers read as zero.
	 * Switching the domain off sets the reset.
	 */
	if (!ret && !cc->domain_cycled) {
		pm_runtime_put_sync_suspend(&cc->core_pdev->dev);
		cc->domain_cycled = true;
		ret = pm_runtime_resume_and_get(&cc->core_pdev->dev);
	}
	if (ret)
		return ret;
	__set_bit(ON_DOMAIN, &cc->on);
	return 0;
}

/* Until it runs its own code, the modem must not reach the host's side. */
static int step_isolate(struct mtk_ccci *cc)
{
	regmap_clear_bits(cc->infracfg, AP2MD_DUMMY, AP2MD_DUMMY_BIT);
	regmap_write(cc->infracfg, MD2PERI_SET, MD2PERI_BIT);
	return wait_infra(cc, MD2PERI_RDY, MD2PERI_BIT, MD2PERI_BIT, "md2peri");
}

static int step_pll(struct mtk_ccci *cc)
{
	static const struct { u16 reg; u32 value; } setup[] = {
		{ 0x04, 0x02020E93 },
		{ 0x60, 0x801713B1 },
		{ 0x58, 0x80171400 },
		{ 0x50, 0x80229E00 },
		{ 0x48, 0x80204E00 },
		{ 0x40, 0x80213C00 },
	};
	void __iomem *pll = cc->pll;
	int i, ret;
	u32 val;

	ret = readl_poll_timeout(pll, val, val, POLL_US, POLL_LIMIT_US);
	if (ret) {
		dev_err(cc->dev, "the modem's PLLs do not answer\n");
		return ret;
	}
	regmap_set_bits(cc->apmixed, AP_PLL_CON0, AP_PLL_CON0_MD);
	usleep_range(100, 200);

	for (i = 0; i < ARRAY_SIZE(setup); i++)
		writel(setup[i].value, pll + setup[i].reg);
	ret = wait_reg(cc, pll + 0xc00, BIT(14), 0, "pll 0xc00");
	if (ret)
		return ret;
	writel(readl(pll + 0x64) & ~BIT(7), pll + 0x64);
	writel(0x04C43100, pll + 0x104);

	/* This one may need to be told more than once. */
	for (i = 0; i < 20; i++) {
		writel(0x00100010, pll + 0x10);
		ret = readl_poll_timeout(pll + 0x10, val, val == 0x00100010, POLL_US, 100000);
		if (!ret)
			break;
	}
	if (ret) {
		dev_err(cc->dev, "pll 0x10 stays at 0x%08x\n", val);
		return ret;
	}

	ret = wait_reg(cc, cc->clksw + 0x84, BIT(15), BIT(15), "clksw 0x84");
	if (ret)
		return ret;
	set_bits(cc->clksw + 0x24, 0x3);
	set_bits(cc->clksw + 0x24, 0x58103FC);
	set_bits(cc->clksw + 0x28, 0x10);
	writel(1, cc->clksw + 0x20);
	writel(0xFFFF, pll + 0x314);
	writel(0xFFFF, pll + 0x318);
	writel(0x62930000, pll + 0xf00);

	/* The modem's code switches its watchdog on again. */
	writel(RGU_WDT_OFF, cc->rgu + RGU_WDT_MODE);
	return 0;
}

static int step_boot(struct mtk_ccci *cc)
{
	int ret;

	writel(1, cc->core + CORE_BOOT_SLAVE);
	/* The write has to arrive before the way to the modem is closed. */
	mb();

	regmap_write(cc->infracfg, PERI2MD_SET, PERI2MD_BIT);
	ret = wait_infra(cc, PERI2MD_RDY, PERI2MD_BIT, PERI2MD_BIT, "peri2md");
	if (ret)
		return ret;
	/* From here on, the modem's registers must not be touched. */
	regmap_write(cc->infracfg, MD2PERI_CLR, MD2PERI_BIT);
	ret = wait_infra(cc, MD2PERI_RDY, MD2PERI_BIT, 0, "md2peri");
	if (ret)
		return ret;
	regmap_set_bits(cc->infracfg, AP2MD_DUMMY, AP2MD_DUMMY_BIT);

	set_bit(ON_WDT_IRQ, &cc->on);
	enable_irq(cc->wdt_irq);
	return 0;
}

/* The highest core voltage is only needed while the modem starts. */
void mtk_ccci_power_settle(struct mtk_ccci *cc)
{
	regulator_set_voltage(cc->vcore, 0, INT_MAX);
}

int mtk_ccci_power_on(struct mtk_ccci *cc, enum mtk_ccci_step last)
{
	static const struct {
		const char *name;
		int (*run)(struct mtk_ccci *cc);
	} steps[STEPS] = {
		[STEP_MAILBOX] = { "mailbox", step_mailbox },
		[STEP_CLOCKS] = { "clocks", step_clocks },
		[STEP_DOMAIN] = { "domain", step_domain },
		[STEP_ISOLATE] = { "isolate", step_isolate },
		[STEP_PLL] = { "pll", step_pll },
		[STEP_BOOT] = { "boot", step_boot },
	};
	enum mtk_ccci_step step;
	int ret;

	for (step = STEP_MAILBOX; step <= min(last, STEP_BOOT); step++) {
		/* If the phone resets, the last of these lines says where. */
		dev_info(cc->dev, "start: %s\n", steps[step].name);
		cc->step = step;
		ret = steps[step].run(cc);
		if (ret) {
			dev_err(cc->dev, "start: %s failed: %d\n", steps[step].name, ret);
			mtk_ccci_power_off(cc);
			return ret;
		}
	}
	return 0;
}

void mtk_ccci_power_off(struct mtk_ccci *cc)
{
	if (test_and_clear_bit(ON_WDT_IRQ, &cc->on))
		disable_irq(cc->wdt_irq);
	else
		synchronize_irq(cc->wdt_irq);
	if (__test_and_clear_bit(ON_MAILBOX, &cc->on))
		mtk_ccci_ccif_stop(cc);
	if (__test_and_clear_bit(ON_DOMAIN, &cc->on))
		pm_runtime_put_sync_suspend(&cc->core_pdev->dev);
	/* The runtime PM core does not say so. */
	if (cc->domain_on)
		dev_err(cc->dev, "the modem's power does not go off\n");
	if (__test_and_clear_bit(ON_DATA, &cc->on))
		mtk_ccci_dma_off(cc);
	if (__test_and_clear_bit(ON_RADIO, &cc->on))
		secure_call(cc, SMC_FLIGHT_MODE, 1);
	if (__test_and_clear_bit(ON_MODEM_CLKS, &cc->on))
		clk_bulk_disable_unprepare(ARRAY_SIZE(cc->modem_clks), cc->modem_clks);
	if (__test_and_clear_bit(ON_VMODEM, &cc->on))
		regulator_disable(cc->vmodem);
	if (__test_and_clear_bit(ON_VCORE, &cc->on))
		regulator_disable(cc->vcore);
	mtk_ccci_power_settle(cc);
	if (__test_and_clear_bit(ON_MAILBOX_CLKS, &cc->on))
		clk_bulk_disable_unprepare(ARRAY_SIZE(cc->mailbox_clks), cc->mailbox_clks);
	if (__test_and_clear_bit(ON_MAILBOX_SMC, &cc->on))
		secure_call(cc, SMC_MAILBOX_CLK_OFF, 0);
}

/* The modem's own watchdog has bitten: it hangs or has crashed. */
static irqreturn_t wdt_irq(int irq, void *data)
{
	struct mtk_ccci *cc = data;

	if (test_and_clear_bit(ON_WDT_IRQ, &cc->on))
		disable_irq_nosync(irq);

	guard(spinlock)(&cc->irq_lock);
	cc->wdt_count++;
	mtk_ccci_wake(cc);
	if (cc->state == MTK_CCCI_STARTING)
		complete(&cc->started);
	if (cc->state == MTK_CCCI_STARTING || cc->state == MTK_CCCI_HANDSHAKE1 ||
	    cc->state == MTK_CCCI_READY)
		cc->state = MTK_CCCI_FAILED;
	wake_up_interruptible(&cc->wait);
	schedule_work(&cc->crash_work);
	return IRQ_HANDLED;
}

static int domain_event(struct notifier_block *nb, unsigned long action, void *data)
{
	struct mtk_ccci *cc = container_of(nb, struct mtk_ccci, domain_nb);

	if (action == GENPD_NOTIFY_ON)
		cc->domain_on = true;
	else if (action == GENPD_NOTIFY_OFF)
		cc->domain_on = false;
	return NOTIFY_OK;
}

static void detach_core(void *data)
{
	struct platform_device *core = data;

	dev_pm_genpd_remove_notifier(&core->dev);
	pm_runtime_disable(&core->dev);
	pm_genpd_remove_device(&core->dev);
	of_platform_device_destroy(&core->dev, NULL);
}

/*
 * The power domain belongs to a device without a driver. It is attached here
 * and not by the bus, which would switch it on at once.
 */
static int attach_core(struct mtk_ccci *cc)
{
	struct device_node *np __free(device_node) =
		of_get_child_by_name(cc->dev->of_node, "modem-core");
	struct of_phandle_args args;
	int ret;

	if (!np)
		return dev_err_probe(cc->dev, -EINVAL, "no modem-core node\n");
	ret = of_parse_phandle_with_args(np, "power-domains", "#power-domain-cells", 0, &args);
	if (ret)
		return dev_err_probe(cc->dev, ret, "no power domain\n");

	cc->core_pdev = of_platform_device_create(np, NULL, cc->dev);
	if (!cc->core_pdev) {
		of_node_put(args.np);
		return -ENODEV;
	}
	ret = of_genpd_add_device(&args, &cc->core_pdev->dev);
	of_node_put(args.np);
	if (ret) {
		of_platform_device_destroy(&cc->core_pdev->dev, NULL);
		return dev_err_probe(cc->dev, ret, "cannot attach the power domain\n");
	}
	/*
	 * A resume switches the domains of all devices on, used or not. Keep the
	 * PM core away: the modem stays on or off during a sleep, as it was.
	 */
	dev_pm_syscore_device(&cc->core_pdev->dev, true);
	cc->domain_nb.notifier_call = domain_event;
	ret = dev_pm_genpd_add_notifier(&cc->core_pdev->dev, &cc->domain_nb);
	if (ret) {
		pm_genpd_remove_device(&cc->core_pdev->dev);
		of_platform_device_destroy(&cc->core_pdev->dev, NULL);
		return dev_err_probe(cc->dev, ret, "cannot watch the power domain\n");
	}
	pm_runtime_enable(&cc->core_pdev->dev);
	return devm_add_action_or_reset(cc->dev, detach_core, cc->core_pdev);
}

int mtk_ccci_power_init(struct mtk_ccci *cc)
{
	static const char * const mailbox_clks[] = {
		"ccif-ap", "ccif-md", "ccif1-ap", "ccif1-md", "ccif2-ap", "ccif2-md",
	};
	struct platform_device *pdev = to_platform_device(cc->dev);
	const struct { const char *name; void __iomem **base; } regs[] = {
		{ "ccif-ap", &cc->ap },
		{ "ccif-md", &cc->md },
		{ "boot-status", &cc->boot },
		{ "core", &cc->core },
		{ "rgu", &cc->rgu },
		{ "pll", &cc->pll },
		{ "clksw", &cc->clksw },
	};
	struct device *dev = cc->dev;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		*regs[i].base = devm_platform_ioremap_resource_byname(pdev, regs[i].name);
		if (IS_ERR(*regs[i].base))
			return dev_err_probe(dev, PTR_ERR(*regs[i].base), "cannot map %s\n",
					     regs[i].name);
	}

	cc->infracfg = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,infracfg");
	if (IS_ERR(cc->infracfg))
		return dev_err_probe(dev, PTR_ERR(cc->infracfg), "no infracfg\n");
	cc->apmixed = syscon_regmap_lookup_by_phandle(dev->of_node, "mediatek,apmixedsys");
	if (IS_ERR(cc->apmixed))
		return dev_err_probe(dev, PTR_ERR(cc->apmixed), "no apmixedsys\n");
	cc->mailbox_reset = devm_reset_control_get_exclusive(dev, "ccif");
	if (IS_ERR(cc->mailbox_reset))
		return dev_err_probe(dev, PTR_ERR(cc->mailbox_reset), "no reset\n");
	cc->vcore = devm_regulator_get(dev, "vcore");
	if (IS_ERR(cc->vcore))
		return dev_err_probe(dev, PTR_ERR(cc->vcore), "no vcore\n");
	cc->vmodem = devm_regulator_get(dev, "vmodem");
	if (IS_ERR(cc->vmodem))
		return dev_err_probe(dev, PTR_ERR(cc->vmodem), "no vmodem\n");

	for (i = 0; i < ARRAY_SIZE(mailbox_clks); i++)
		cc->mailbox_clks[i].id = mailbox_clks[i];
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(cc->mailbox_clks), cc->mailbox_clks);
	if (ret)
		return ret;
	cc->modem_clks[0].id = "md-32k";
	cc->modem_clks[1].id = "md-26m";
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(cc->modem_clks), cc->modem_clks);
	if (ret)
		return ret;

	cc->wdt_irq = platform_get_irq_byname(pdev, "wdt");
	if (cc->wdt_irq < 0)
		return cc->wdt_irq;
	ret = devm_request_irq(dev, cc->wdt_irq, wdt_irq, IRQF_NO_AUTOEN, "modem-wdt", cc);
	if (ret)
		return dev_err_probe(dev, ret, "cannot get the watchdog interrupt\n");

	return attach_core(cc);
}
