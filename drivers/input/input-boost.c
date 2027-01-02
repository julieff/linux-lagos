// SPDX-License-Identifier: GPL-2.0
/*
 * Run the CPUs and the GPU at full speed while a touchscreen is used
 *
 * The governors raise the clocks only after load has built up, which costs
 * the first frames after every touch. This asks for the highest frequencies
 * with the first event and lets go hold_ms after the last one. The requests
 * are minimums: limits set by thermal management still win.
 */

#include <linux/cpufreq.h>
#include <linux/input.h>
#include <linux/jiffies.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

static unsigned int hold_ms = 500;
module_param(hold_ms, uint, 0644);
MODULE_PARM_DESC(hold_ms, "Time to keep the speed after the last touch event, 0 for no boost");

struct boost_policy {
	struct list_head list;
	struct cpufreq_policy *policy;
	struct freq_qos_request req;
};

static LIST_HEAD(boost_policies);
/* Protects boost_policies and the requests in it. */
static DEFINE_MUTEX(boost_lock);

static struct dev_pm_qos_request boost_gpu;
static bool boost_has_gpu;

static unsigned long boost_last;
static bool boost_on;

static void boost_set(bool on)
{
	struct boost_policy *bp;

	mutex_lock(&boost_lock);
	list_for_each_entry(bp, &boost_policies, list)
		freq_qos_update_request(&bp->req, on ? bp->policy->cpuinfo.max_freq :
						  FREQ_QOS_MIN_DEFAULT_VALUE);
	mutex_unlock(&boost_lock);

	if (boost_has_gpu)
		dev_pm_qos_update_request(&boost_gpu, on ? S32_MAX :
					  PM_QOS_MIN_FREQUENCY_DEFAULT_VALUE);
}

static void boost_work_fn(struct work_struct *work)
{
	unsigned long end = READ_ONCE(boost_last) + msecs_to_jiffies(READ_ONCE(hold_ms));

	if (time_before(jiffies, end)) {
		if (!boost_on) {
			WRITE_ONCE(boost_on, true);
			boost_set(true);
		}
		queue_delayed_work(system_highpri_wq, to_delayed_work(work),
				   max(1L, (long)(end - jiffies)));
	} else if (boost_on) {
		/* From here on, an event queues the work again. */
		WRITE_ONCE(boost_on, false);
		boost_set(false);
	}
}
static DECLARE_DELAYED_WORK(boost_work, boost_work_fn);

static void boost_event(struct input_handle *handle, unsigned int type,
			unsigned int code, int value)
{
	if (!READ_ONCE(hold_ms) || (type != EV_ABS && type != EV_KEY))
		return;

	WRITE_ONCE(boost_last, jiffies);
	if (!READ_ONCE(boost_on))
		mod_delayed_work(system_highpri_wq, &boost_work, 0);
}

static int boost_connect(struct input_handler *handler, struct input_dev *dev,
			 const struct input_device_id *id)
{
	struct input_handle *handle;
	int ret;

	handle = kzalloc_obj(*handle);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "input-boost";

	ret = input_register_handle(handle);
	if (ret)
		goto err_free;

	ret = input_open_device(handle);
	if (ret)
		goto err_unregister;

	return 0;

err_unregister:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return ret;
}

static void boost_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id boost_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_PROPBIT | INPUT_DEVICE_ID_MATCH_EVBIT |
			 INPUT_DEVICE_ID_MATCH_KEYBIT,
		.propbit = { BIT_MASK(INPUT_PROP_DIRECT) },
		.evbit = { BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS) },
		.keybit = { [BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH) },
	},
	{ }
};

static struct input_handler boost_handler = {
	.event = boost_event,
	.connect = boost_connect,
	.disconnect = boost_disconnect,
	.name = "input-boost",
	.id_table = boost_ids,
};

static int boost_policy_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct cpufreq_policy *policy = data;
	struct boost_policy *bp, *tmp;

	if (event == CPUFREQ_CREATE_POLICY) {
		bp = kzalloc_obj(*bp);
		if (!bp)
			return NOTIFY_DONE;

		bp->policy = policy;
		if (freq_qos_add_request(&policy->constraints, &bp->req, FREQ_QOS_MIN,
					 FREQ_QOS_MIN_DEFAULT_VALUE) < 0) {
			kfree(bp);
			return NOTIFY_DONE;
		}
		mutex_lock(&boost_lock);
		list_add_tail(&bp->list, &boost_policies);
		mutex_unlock(&boost_lock);
	} else if (event == CPUFREQ_REMOVE_POLICY) {
		mutex_lock(&boost_lock);
		list_for_each_entry_safe(bp, tmp, &boost_policies, list) {
			if (bp->policy != policy)
				continue;
			list_del(&bp->list);
			freq_qos_remove_request(&bp->req);
			kfree(bp);
		}
		mutex_unlock(&boost_lock);
	}

	return NOTIFY_OK;
}

static struct notifier_block boost_policy_nb = {
	.notifier_call = boost_policy_event,
};

static void __init boost_find_gpu(void)
{
	static const struct of_device_id gpus[] = {
		{ .compatible = "arm,mali-bifrost" },
		{ }
	};
	struct platform_device *pdev;
	struct device_node *np;

	np = of_find_matching_node(NULL, gpus);
	if (!np)
		return;

	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return;

	/* The request stays for good, and the reference to the device with it. */
	if (dev_pm_qos_add_request(&pdev->dev, &boost_gpu, DEV_PM_QOS_MIN_FREQUENCY,
				   PM_QOS_MIN_FREQUENCY_DEFAULT_VALUE) < 0)
		put_device(&pdev->dev);
	else
		boost_has_gpu = true;
}

static int __init boost_init(void)
{
	int ret;

	ret = cpufreq_register_notifier(&boost_policy_nb, CPUFREQ_POLICY_NOTIFIER);
	if (ret)
		return ret;

	boost_find_gpu();

	ret = input_register_handler(&boost_handler);
	if (ret) {
		if (boost_has_gpu)
			dev_pm_qos_remove_request(&boost_gpu);
		cpufreq_unregister_notifier(&boost_policy_nb, CPUFREQ_POLICY_NOTIFIER);
	}

	return ret;
}
/* Before the cpufreq drivers: policies are only announced when they appear. */
subsys_initcall_sync(boost_init);
