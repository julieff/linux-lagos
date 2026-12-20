/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Stand-in for the removed <linux/of_gpio.h>. The vendor code asks for global
 * GPIO numbers, which no longer exist. The pins it looks up belong to the
 * external combo chips; this SoC's connectivity block has none, and the
 * board's device tree does not describe them, so "not found" is the right
 * answer.
 */
#ifndef _GLUE_OF_GPIO_H
#define _GLUE_OF_GPIO_H
#include <linux/errno.h>
#include <linux/of.h>
#include <linux/gpio/consumer.h>

static inline int of_get_named_gpio(const struct device_node *np,
				    const char *name, int index)
{
	return -ENOENT;
}

static inline int of_get_gpio(const struct device_node *np, int index)
{
	return -ENOENT;
}
#endif
