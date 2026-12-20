/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The legacy global-GPIO-number calls are gone from the kernel. The code that
 * still calls them drives pins of external combo chips, which are never
 * described on this board (see of_gpio.h), so these should not be reached.
 * They warn once if they are, instead of failing silently.
 */
#ifndef _GLUE_GPIO_LEGACY_H
#define _GLUE_GPIO_LEGACY_H
#include <linux/bug.h>
#include <linux/errno.h>

static inline int gpio_to_irq(unsigned int gpio)
{
	WARN_ONCE(1, "legacy GPIO call gpio_to_irq\n");
	return -ENOSYS;
}

static inline int gpio_direction_output(unsigned int gpio, int value)
{
	WARN_ONCE(1, "legacy GPIO call gpio_direction_output\n");
	return -ENOSYS;
}

static inline int gpio_direction_input(unsigned int gpio)
{
	WARN_ONCE(1, "legacy GPIO call gpio_direction_input\n");
	return -ENOSYS;
}

static inline int gpio_get_value(unsigned int gpio)
{
	WARN_ONCE(1, "legacy GPIO call gpio_get_value\n");
	return -ENOSYS;
}

static inline void gpio_set_value(unsigned int gpio, int value)
{
	WARN_ONCE(1, "legacy GPIO call gpio_set_value\n");
}

static inline int gpio_request(unsigned int gpio, const char *label)
{
	WARN_ONCE(1, "legacy GPIO call gpio_request\n");
	return -ENOSYS;
}

static inline void gpio_free(unsigned int gpio)
{
	WARN_ONCE(1, "legacy GPIO call gpio_free\n");
}

#endif
