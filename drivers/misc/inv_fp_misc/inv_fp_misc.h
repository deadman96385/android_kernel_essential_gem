/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _INV_FP_MISC_H
#define _INV_FP_MISC_H

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/input.h>
#include <linux/wait.h>

struct inv_fp_data {
	dev_t devt;
	struct class *class;
	struct device *node;
	struct regulator *vdd;
	struct regulator *avdd;
	wait_queue_head_t wait;
	struct cdev cdev;
	bool pending;
	bool enabled;
	int irq;
	u64 last_irq_time;
	struct input_dev *input;
	struct device *dev;
};

int inv_coarse_navi_probe(struct inv_fp_data *fp);
int inv_coarse_navi_send_keyevent(struct inv_fp_data *fp, int gesture);
int inv_coarse_navi_send_keytest(struct inv_fp_data *fp, int code);
#endif
