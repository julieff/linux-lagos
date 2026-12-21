/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Stand-in for MediaTek's AEE (Android exception engine) header. Mainline has
 * no such service, so reports are dropped; the driver also logs them itself.
 */
#ifndef LAGOS_AEE_H
#define LAGOS_AEE_H

#define aee_kernel_exception(...) do { } while (0)
#define aee_kernel_warning(...) do { } while (0)
#define aee_kernel_reminding(...) do { } while (0)

#endif
