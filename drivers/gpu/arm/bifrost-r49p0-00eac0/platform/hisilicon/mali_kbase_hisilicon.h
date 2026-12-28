/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MALI_KBASE_HISILICON_H_
#define _MALI_KBASE_HISILICON_H_

#include <linux/devfreq.h>
#include <linux/hisi/hisi_devfreq.h>

struct hisi_gpu {
	void __iomem *pmctrl;
	bool powered;
	bool state_lost;
	bool suspended;
	bool opp_table;
	bool secure_master;
	struct devfreq_dev_profile profile;
	struct devfreq *devfreq;
	struct thermal_cooling_device *cooling;
	struct hisi_devfreq_data data;
	struct kbasep_pm_metrics last;
	int ipa_actor;
};

int hisi_gpu_cooling_init(struct kbase_device *kbdev);
void hisi_gpu_devfreq_init(struct kbase_device *kbdev);
void hisi_gpu_devfreq_term(struct kbase_device *kbdev);
void hisi_gpu_devfreq_suspend(struct kbase_device *kbdev);
void hisi_gpu_devfreq_resume(struct kbase_device *kbdev);
#ifdef CONFIG_REPORT_VSYNC
void mali_kbase_pm_report_vsync(int buffer_updated);
#endif

#endif
