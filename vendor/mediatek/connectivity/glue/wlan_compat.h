/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kernel API names the MediaTek Wi-Fi driver (written for Android's 5.15) uses
 * that have been renamed or removed by 7.4. Force-included into the Wi-Fi core.
 */
#ifndef LAGOS_WLAN_COMPAT_H
#define LAGOS_WLAN_COMPAT_H

#include <linux/string.h>
#include <linux/timer.h>
#include <net/gro.h>

#define del_timer_sync(t) timer_delete_sync(t)
#define del_timer(t) timer_delete(t)
#define from_timer(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)

/* strncpy is gone: copy and always end the string (the driver never relies on
 * the lack of a terminator). */
#define strncpy(dst, src, n) strscpy_pad(dst, src, n)

#endif
