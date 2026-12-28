// SPDX-License-Identifier: GPL-2.0
/* Kirin 960 (HI3660) integration for the Bifrost Job Manager. */

#include <linux/clk.h>
#include <linux/hisi/hisi_drmdriver.h>
#include <linux/io.h>
#include <linux/pm_opp.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>

#include <mali_kbase.h>
#include <mali_kbase_config.h>
#include <mali_kbase_hwaccess_pm.h>
#include <hw_access/mali_kbase_hw_access.h>
#include "mali_kbase_config_platform.h"
#include "mali_kbase_hisilicon.h"

#define HI3660_PMCTRL 0xfff31000
#define G3DHPMBYPASS 0x264
#define G3DAUTOCLKDIVBYPASS 0x268
#define VS_CTRL_2 0x46c

static struct kbase_platform_config hisi_config;

struct kbase_platform_config *kbase_get_platform_config(void)
{
	return &hisi_config;
}

static int hisi_platform_init(struct kbase_device *kbdev)
{
	struct device *dev = kbdev->dev;
	struct hisi_gpu *gpu;
	int err;

	gpu = devm_kzalloc(dev, sizeof(*gpu), GFP_KERNEL);
	if (!gpu)
		return -ENOMEM;

	/* The G3D regulator controls the power island and its gates. The
	 * unnamed clock is the frequency vote, not a separate shader gate.
	 */
	kbdev->clocks[0] = devm_clk_get(dev, NULL);
	if (IS_ERR(kbdev->clocks[0]))
		return PTR_ERR(kbdev->clocks[0]);
	kbdev->nr_clocks = 1;
	/* Reject a missing supply rather than accessing an unpowered GPU
	 * through the regulator core's dummy fallback.
	 */
	kbdev->regulators[0] = devm_regulator_get_optional(dev, "gpu");
	if (IS_ERR(kbdev->regulators[0]))
		return PTR_ERR(kbdev->regulators[0]);
	kbdev->nr_regulators = 1;

	if (IS_ENABLED(CONFIG_MALI_REAL_HW)) {
		gpu->pmctrl = devm_ioremap(dev, HI3660_PMCTRL, SZ_4K);
		if (!gpu->pmctrl)
			return -ENOMEM;
	}

	err = dev_pm_opp_of_add_table(dev);
	if (err == -EPROBE_DEFER)
		return err;
	gpu->opp_table = !err;
	kbdev->platform_context = gpu;
	return 0;
}

static void hisi_set_secure_master(struct hisi_gpu *gpu, bool secure)
{
	if (gpu->secure_master == secure)
		return;
	if (IS_ENABLED(CONFIG_MALI_REAL_HW))
		configure_master_security(secure, MASTER_G3D_ID);
	gpu->secure_master = secure;
}

static int hisi_protected_enable(struct protected_mode_device *pdev)
{
	struct kbase_device *kbdev = pdev->data;
	int err;

	lockdep_assert_held(&kbdev->hwaccess_lock);
	if (IS_ENABLED(CONFIG_MALI_REAL_HW) && !IS_ENABLED(CONFIG_DRMDRIVER))
		return -EOPNOTSUPP;

	err = kbase_pm_protected_mode_enable(kbdev);
	if (!err)
		hisi_set_secure_master(kbdev->platform_context, true);
	return err;
}

static int hisi_protected_disable(struct protected_mode_device *pdev)
{
	struct kbase_device *kbdev = pdev->data;
	unsigned long flags;

	/* JM clears protected_mode before calling the reset path. Keep the
	 * G3D master's state separately and switch it back before reset.
	 */
	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	hisi_set_secure_master(kbdev->platform_context, false);
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);
	return kbase_pm_protected_mode_disable(kbdev);
}

const struct protected_mode_ops hisi_protected_ops = {
	.protected_mode_enable = hisi_protected_enable,
	.protected_mode_disable = hisi_protected_disable,
};

static void hisi_platform_term(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;

	hisi_set_secure_master(gpu, false);
	if (gpu->opp_table)
		dev_pm_opp_of_remove_table(kbdev->dev);
	kbdev->platform_context = NULL;
}

#ifdef CONFIG_MALI_REAL_HW
static void hisi_configure_power(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	void __iomem *pmctrl = gpu->pmctrl;
	u32 value;

	/* HI0004: the first power-up precedes kbase register LUT setup.
	 * Use the G71 register offsets directly, as for the initial ID read.
	 */
	if (kbase_reg_get_gpu_id(kbdev) != GPU_ID2_MAKE(6, 0, 10, 0, 0, 0, 2))
		return;
	writel(0x2968a819, kbdev->reg + 0x050); /* PWR_KEY */
	writel(0xc4b00960, kbdev->reg + 0x058); /* PWR_OVERRIDE1 */

	/* HI0006: let PMCTRL lower the shader clock during core transitions
	 * and reduce the L2 clock when idle. Preserve unrelated PMCTRL bits.
	 */
	value = readl(pmctrl + G3DHPMBYPASS);
	writel(value & ~0x000f000f, pmctrl + G3DHPMBYPASS);
	value = readl(pmctrl + G3DAUTOCLKDIVBYPASS);
	writel(value & ~BIT(0), pmctrl + G3DAUTOCLKDIVBYPASS);
	value = readl(pmctrl + VS_CTRL_2);
	writel(value | BIT(26), pmctrl + VS_CTRL_2);
}
#endif

static int hisi_runtime_on(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	int err;

	if (gpu->powered) {
		hisi_gpu_devfreq_resume(kbdev);
		return 0;
	}
	err = regulator_enable(kbdev->regulators[0]);
	if (err)
		return err;
#ifdef CONFIG_MALI_REAL_HW
	hisi_configure_power(kbdev);
#endif
	gpu->powered = true;
	gpu->state_lost = true;
	hisi_gpu_devfreq_resume(kbdev);
	return 0;
}

static void hisi_runtime_off(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;

	if (!gpu->powered)
		return;
	hisi_gpu_devfreq_suspend(kbdev);
	if (regulator_disable(kbdev->regulators[0])) {
		dev_err(kbdev->dev, "Failed to disable the GPU regulator\n");
		return;
	}
	gpu->powered = false;
}

static int hisi_runtime_init(struct kbase_device *kbdev)
{
	struct device *dev = kbdev->dev;

	/* The first register-access request takes the first regulator vote. */
	pm_runtime_set_suspended(dev);
	pm_suspend_ignore_children(dev, true);
	pm_runtime_set_autosuspend_delay(dev, AUTO_SUSPEND_DELAY);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_enable(dev);
	return 0;
}

static void hisi_runtime_term(struct kbase_device *kbdev)
{
	pm_runtime_disable(kbdev->dev);
	pm_runtime_dont_use_autosuspend(kbdev->dev);
	hisi_runtime_off(kbdev);
	pm_runtime_set_suspended(kbdev->dev);
}

static int hisi_power_on(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct device *dev = kbdev->dev;
	int ret;

	/* Use kbase's normal clock-on path after system resume so that it
	 * restores the GPU registers, address spaces and interrupts too.
	 */
	if (gpu->suspended) {
		gpu->suspended = false;
		ret = pm_runtime_force_resume(dev);
		if (ret)
			dev_err(dev, "GPU resume failed: %d\n", ret);
	}
	ret = pm_runtime_get_sync(dev);
	if (ret < 0) {
		/* Clear the failed resume before dropping the reference: a
		 * later request must be able to retry the regulator vote.
		 */
		if (pm_runtime_status_suspended(dev))
			pm_runtime_set_suspended(dev);
		pm_runtime_put_noidle(dev);
		dev_err_ratelimited(dev, "GPU runtime resume failed: %d\n", ret);
		return ret;
	}

	/* The PM core may have resumed the device before kbase got here.
	 * Only a real regulator cycle invalidates the saved GPU state.
	 */
	ret = gpu->state_lost;
	gpu->state_lost = false;
	return ret;
}

static void hisi_power_off(struct kbase_device *kbdev)
{
	pm_runtime_mark_last_busy(kbdev->dev);
	pm_runtime_put_autosuspend(kbdev->dev);
}

static void hisi_suspend(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;

	/* Flush a pending autosuspend even if the GPU just became idle. */
	gpu->suspended = !pm_runtime_force_suspend(kbdev->dev);
}

struct kbase_platform_funcs_conf hisi_platform_funcs = {
	.platform_init_func = hisi_platform_init,
	.platform_term_func = hisi_platform_term,
};

struct kbase_pm_callback_conf hisi_pm_callbacks = {
	.power_on_callback = hisi_power_on,
	.power_off_callback = hisi_power_off,
	.power_suspend_callback = hisi_suspend,
	.power_runtime_init_callback = hisi_runtime_init,
	.power_runtime_term_callback = hisi_runtime_term,
	.power_runtime_on_callback = hisi_runtime_on,
	.power_runtime_off_callback = hisi_runtime_off,
};
