/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MALI_KBASE_HI3660_PLATFORM_H_
#define _MALI_KBASE_HI3660_PLATFORM_H_

extern struct kbase_platform_funcs_conf hisi_platform_funcs;
extern struct kbase_pm_callback_conf hisi_pm_callbacks;
extern const struct protected_mode_ops hisi_protected_ops;
extern struct kbase_clk_rate_trace_op_conf clk_rate_trace_ops;

#define PLATFORM_FUNCS (&hisi_platform_funcs)
#define POWER_MANAGEMENT_CALLBACKS (&hisi_pm_callbacks)
#define PLATFORM_PROTECTED_CALLBACKS (&hisi_protected_ops)
#define CLK_RATE_TRACE_OPS (&clk_rate_trace_ops)
#define AUTO_SUSPEND_DELAY 30
#define DEFAULT_PM_DVFS_PERIOD 20

#endif
