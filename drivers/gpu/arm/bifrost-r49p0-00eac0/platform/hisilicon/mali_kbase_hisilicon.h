/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MALI_KBASE_HISILICON_H_
#define _MALI_KBASE_HISILICON_H_

struct hisi_gpu {
	void __iomem *pmctrl;
	bool powered;
	bool state_lost;
	bool suspended;
	bool opp_table;
	bool secure_master;
};

#endif
