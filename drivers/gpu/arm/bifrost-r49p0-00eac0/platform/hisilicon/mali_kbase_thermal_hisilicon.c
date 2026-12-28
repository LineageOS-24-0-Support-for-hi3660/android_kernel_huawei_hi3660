// SPDX-License-Identifier: GPL-2.0
/* HI3660 G3D power model for the Huawei IPA thermal governor. */

#include <linux/devfreq_cooling.h>
#include <linux/of.h>

#include <mali_kbase.h>
#include "mali_kbase_hisilicon.h"

/* Linux 4.9 doesn't pass a device to the power callbacks. The single
 * gpufreq instance owns these SoC-wide coefficients until unregistration.
 */
static s32 capacitance[5];
static u32 dynamic_capacitance;

static void hisi_read_capacitances(void)
{
	struct device_node *np = of_find_node_by_name(NULL, "capacitances");
	const char *prop = "hisilicon,gpu_temp_scale_capacitance";
	const char *value;
	int i;

	dynamic_capacitance = 3600;
	capacitance[4] = 0;
	if (!np)
		return;

	of_property_read_u32(np, "hisilicon,gpu_dyn_capacitance",
			     &dynamic_capacitance);
	/* Only a complete polynomial enables the static term. */
	for (i = 0; i < ARRAY_SIZE(capacitance); i++) {
		if (of_property_read_string_index(np, prop, i, &value) ||
		    kstrtos32(value, 10, &capacitance[i]))
			break;
	}
	of_node_put(np);
}

static unsigned long hisi_static_power(unsigned long mv)
{
	s64 temp = clamp(get_soc_temp() / 1000, 0, 145);
	s64 scale;
	u64 power;

	/* Temperature coefficients may be negative. The last entry scales
	 * V^3; keep Huawei's fixed-point shifts and return milliwatts.
	 */
	scale = ((capacitance[3] * temp + capacitance[2]) * temp +
		 capacitance[1]) * temp + capacitance[0];
	if (scale <= 0 || capacitance[4] <= 0)
		return 0;
	power = (((u64)mv * mv * mv >> 10) * capacitance[4]) >> 20;
	return div_u64(power * scale, 1000000);
}

static unsigned long hisi_dynamic_power(unsigned long hz, unsigned long mv)
{
	u64 mv2 = div_u64((u64)mv * mv, 1000);

	/* Round V^2 before applying the frequency, as on the stock kernel. */
	return div_u64(dynamic_capacitance * mv2 * (hz / 1000000), 1000000);
}

static struct devfreq_cooling_power hisi_power_ops = {
	.get_static_power = hisi_static_power,
	.get_dynamic_power = hisi_dynamic_power,
};

int hisi_gpu_cooling_init(struct kbase_device *kbdev)
{
	struct hisi_gpu *gpu = kbdev->platform_context;
	struct thermal_cooling_device *cooling;
	struct device *dev = kbdev->dev;

	hisi_read_capacitances();
	cooling = of_devfreq_cooling_register_power(dev->of_node, gpu->devfreq,
						    &hisi_power_ops);
	if (IS_ERR(cooling)) {
		dev_err(dev, "Failed to register GPU cooling: %ld\n",
			PTR_ERR(cooling));
		return PTR_ERR(cooling);
	}
	gpu->cooling = cooling;
	return 0;
}
