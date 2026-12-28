// SPDX-License-Identifier: GPL-2.0
/* Kirin 960 G3D clock voting and Job Manager load sampling. */

#include <linux/clk.h>
#include <linux/devfreq_cooling.h>
#include <linux/pm_opp.h>
#include <linux/pm_runtime.h>
#include <linux/thermal.h>
#include <trace/events/power.h>

#include <mali_kbase.h>
#include <backend/gpu/mali_kbase_pm_internal.h>
#include "mali_kbase_hisilicon.h"

#ifdef CONFIG_REPORT_VSYNC
/* DSS reports a system-wide signal from IRQ context, even without a GPU. */
static bool vsync_hit;

void mali_kbase_pm_report_vsync(int buffer_updated)
{
	WRITE_ONCE(vsync_hit, buffer_updated != 0);
}
EXPORT_SYMBOL(mali_kbase_pm_report_vsync);
#endif

static int hisi_get_freq(struct device *dev, unsigned long *freq)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);

	*freq = clk_get_rate(kbdev->clocks[0]);
	return 0;
}

static int hisi_select_opp(struct device *dev, unsigned long *rate, u32 flags)
{
	struct dev_pm_opp *opp;

	rcu_read_lock();
	opp = devfreq_recommended_opp(dev, rate, flags);
	rcu_read_unlock();
	return PTR_ERR_OR_ZERO(opp);
}

static int hisi_target(struct device *dev, unsigned long *freq, u32 flags)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct devfreq *df = gpu->devfreq;
	struct clk *clk = kbdev->clocks[0];
	unsigned long rate = *freq;
	unsigned long limit;
	int err;

	/* Sysfs and thermal limits can also trigger an update while idle. */
	if (df && df->stop_polling)
		return hisi_get_freq(dev, freq);

	err = hisi_select_opp(dev, &rate, flags);
	if (err)
		return err;

	/* mali_ondemand clamps its request before the core sets rounding
	 * flags. A maximum between two OPPs is still an upper bound.
	 */
	limit = df && df->max_freq ? min(df->max_freq, rate) : rate;
#ifdef CONFIG_HISI_IPA_THERMAL
	limit = ipa_freq_limit(gpu->ipa_actor, limit);
#endif
	if (limit != rate) {
		flags = limit < rate ? DEVFREQ_FLAG_LEAST_UPPER_BOUND : 0;
		rate = limit;
		err = hisi_select_opp(dev, &rate, flags);
		if (err)
			return err;
	}

	/* LPM3 handles voltage and clock sequencing for this vote. */
	if (rate != clk_get_rate(clk)) {
		err = clk_set_rate(clk, rate);
		if (err)
			return err;
		rate = clk_get_rate(clk);
		trace_clock_set_rate("clk-g3d", rate, raw_smp_processor_id());
	}
	*freq = rate;
	return 0;
}

static int hisi_get_status(struct device *dev, struct devfreq_dev_status *stat)
{
	struct kbase_device *kbdev = dev_get_drvdata(dev);
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct kbasep_pm_metrics diff;
	u64 period, busy;

	kbase_pm_get_dvfs_metrics(kbdev, &gpu->last, &diff);
	period = (u64)diff.time_busy + diff.time_idle;
	stat->busy_time = div64_u64(100ULL * diff.time_busy, period ?: 1);
	stat->total_time = 100;
#ifdef CONFIG_REPORT_VSYNC
	gpu->data.vsync_hit = READ_ONCE(vsync_hit);
#endif

	/* CL and GL slots can overlap. Boost if either compute group
	 * accounts for at least one percent of the combined slot time.
	 */
	busy = (u64)diff.busy_gl + diff.busy_cl[0] + diff.busy_cl[1];
	gpu->data.cl_boost = busy &&
		100ULL * max(diff.busy_cl[0], diff.busy_cl[1]) >= busy;
	stat->private_data = &gpu->data;
	return hisi_get_freq(dev, &stat->current_frequency);
}

void hisi_gpu_devfreq_suspend(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct devfreq *df = gpu->devfreq;

	if (!df)
		return;
	devfreq_suspend_device(df);
	mutex_lock(&df->lock);
	df->last_status.busy_time = 0;
	df->last_status.total_time = 100;
	mutex_unlock(&df->lock);
}

void hisi_gpu_devfreq_resume(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct kbasep_pm_metrics discard;
	struct devfreq *df = gpu->devfreq;

	if (!df)
		return;
	/* Don't dilute the first sample with time spent powered off. */
	mutex_lock(&df->lock);
	kbase_pm_get_dvfs_metrics(kbdev, &gpu->last, &discard);
	mutex_unlock(&df->lock);
	devfreq_resume_device(df);
#ifdef CONFIG_ARCH_HISI
	/* Limits may have changed with the regulator off. Apply them now,
	 * even if the governor's polling interval is zero.
	 */
	devfreq_apply_limits(df);
#endif
}

void hisi_gpu_devfreq_init(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct device *dev = kbdev->dev;
	struct devfreq_dev_profile *profile = &gpu->profile;
	struct kbasep_pm_metrics discard;
	struct devfreq *df;
	struct dev_pm_opp *opp;
	unsigned long max_freq = ULONG_MAX;

	profile->initial_freq = clk_get_rate(kbdev->clocks[0]);
	rcu_read_lock();
	opp = dev_pm_opp_find_freq_floor(dev, &max_freq);
	rcu_read_unlock();
	if (IS_ERR(opp)) {
		dev_warn(dev, "No GPU OPPs, keeping the boot clock\n");
		kbdev->gpu_props.gpu_freq_khz_max =
			profile->initial_freq / 1000;
		return;
	}
	kbdev->gpu_props.gpu_freq_khz_max = max_freq / 1000;

#ifdef CONFIG_HISI_IPA_THERMAL
	gpu->ipa_actor = ipa_get_actor_id("gpu");
	if (gpu->ipa_actor < 0) {
		dev_warn(dev, "No GPU thermal actor, keeping the boot clock\n");
		return;
	}
#endif
	profile->polling_ms = kbdev->pm.dvfs_period;
	profile->get_cur_freq = hisi_get_freq;
	profile->get_dev_status = hisi_get_status;
	profile->target = hisi_target;
	kbase_pm_get_dvfs_metrics(kbdev, &gpu->last, &discard);
	df = devfreq_add_device_named(dev, profile, GPU_DEFAULT_GOVERNOR,
				      NULL, "gpufreq");
	if (IS_ERR(df)) {
		dev_err(dev, "Failed to register gpufreq: %ld\n", PTR_ERR(df));
		return;
	}
	mutex_lock(&df->lock);
	gpu->devfreq = df;
	hisi_get_status(dev, &df->last_status);
	mutex_unlock(&df->lock);

	/* Don't start scaling without a way for IPA to throttle the GPU. */
	if (hisi_gpu_cooling_init(kbdev)) {
		devfreq_remove_device(df);
		gpu->devfreq = NULL;
	}
}

void hisi_gpu_devfreq_term(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;

	if (!gpu->devfreq)
		return;
	/* Drain runtime callbacks before freeing their monitor. */
	pm_runtime_get_noresume(kbdev->dev);
	pm_runtime_barrier(kbdev->dev);
	hisi_gpu_devfreq_suspend(kbdev);
	devfreq_cooling_unregister(gpu->cooling);
	gpu->cooling = NULL;
	devfreq_remove_device(gpu->devfreq);
	gpu->devfreq = NULL;
	pm_runtime_put_noidle(kbdev->dev);
}
