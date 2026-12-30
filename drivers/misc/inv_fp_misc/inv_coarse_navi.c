// SPDX-License-Identifier: GPL-2.0
/* GEM coarse navigation events from the fingerprint service. */
#include "inv_fp_misc.h"

noinline int inv_coarse_navi_probe(struct inv_fp_data *fp)
{
	struct input_dev *input;
	int ret;

	printk("%s: Invensense inv_coarse_navi_probe\n", __func__);
	input = devm_input_allocate_device(fp->dev);
	if (!input)
		return -ENOMEM;
	input->name = "inv_coarsenavi";
	input->dev.parent = fp->dev;
	input_set_capability(input, EV_KEY, KEY_UP);
	input_set_capability(input, EV_KEY, KEY_RIGHT);
	input_set_capability(input, EV_KEY, KEY_DOWN);
	input_set_capability(input, EV_KEY, KEY_LEFT);
	input_set_capability(input, EV_KEY, KEY_SELECT);
	input_set_capability(input, EV_KEY, KEY_OK);
	input_set_capability(input, EV_KEY, KEY_ENTER);
	input_set_capability(input, EV_KEY, KEY_MUTE);
	input_set_capability(input, EV_KEY, KEY_RIGHTALT);
	ret = input_register_device(input);
	if (!ret)
		fp->input = input;
	return ret;
}

int inv_coarse_navi_send_keytest(struct inv_fp_data *fp, int code)
{
	input_report_key(fp->input, code, 1);
	input_report_key(fp->input, code, 0);
	input_sync(fp->input);
	return 0;
}

int inv_coarse_navi_send_keyevent(struct inv_fp_data *fp, int gesture)
{
	unsigned int key;

	switch (gesture) {
	case 1: key = KEY_UP; break;
	case 2: key = KEY_RIGHT; break;
	case 3: key = KEY_DOWN; break;
	case 4: key = KEY_LEFT; break;
	case 5: key = KEY_SELECT; break;
	case 7: key = KEY_MUTE; break;
	case 8: key = KEY_RIGHTALT; break;
	default: key = KEY_RESERVED; break;
	}

	printk("[INVN] Send CN key event : %d\n", key);
	input_report_key(fp->input, key, 1);
	input_sync(fp->input);
	input_report_key(fp->input, key, 0);
	input_sync(fp->input);
	return 0;
}
