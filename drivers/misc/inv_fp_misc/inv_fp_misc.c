// SPDX-License-Identifier: GPL-2.0
/*
 * GEM TDK/InvenSense interrupt and navigation interface.
 *
 * The driver exposes one character device for polling and gesture
 * injection. The time of the last interrupt can also be read from
 * the device's last_irq_time attribute.
 *
 * The probe order and the failure handling follow the factory
 * image, so the event queue is set up late and some resources
 * are not released when the probe fails.
 */

#define pr_fmt(fmt) "inv_fp: " fmt
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "inv_fp_misc.h"

#define INV_NAME "inv_fp_misc"
#define INV_ENABLE_IRQ 10
#define INV_DISABLE_IRQ 11
#define INV_SEND_GESTURE 20

/**
 * inv_fp_last_irq_time_show - Read the last enabled interrupt timestamp
 * @dev: Character device with the sensor as driver data
 * @attr: Read-only last_irq_time attribute
 * @buf: Output buffer supplied by sysfs
 *
 * Return: Number of bytes written, including the newline.
 */
static ssize_t inv_fp_last_irq_time_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	struct inv_fp_data *fp = dev_get_drvdata(dev);

	return scnprintf(buf, PAGE_SIZE, "%llu\n", READ_ONCE(fp->last_irq_time));
}
static DEVICE_ATTR(last_irq_time, 0444, inv_fp_last_irq_time_show, NULL);
static struct attribute *inv_fp_attributes[] = {
	&dev_attr_last_irq_time.attr,
	NULL,
};
static struct attribute_group inv_fp_group = {
	.attrs = inv_fp_attributes,
};

/**
 * inv_fp_open - Associate an open file with the sensor
 * @inode: Inode for the embedded character device
 * @file: New file whose private data is used by poll and ioctl
 *
 * Return: Result from nonseekable_open().
 */
static int inv_fp_open(struct inode *inode, struct file *file)
{
	file->private_data = container_of(inode->i_cdev, struct inv_fp_data, cdev);
	return nonseekable_open(inode, file);
}

/**
 * inv_fp_poll - Register a waiter and consume the pending event
 * @file: Open fingerprint device
 * @wait: Caller's poll table
 *
 * The pending flag belongs to the device and is shared by all opens.
 * Repeated interrupts can therefore produce one readiness notification.
 *
 * Return: Readable event mask when pending, otherwise zero.
 */
static unsigned int inv_fp_poll(struct file *file, poll_table *wait)
{
	struct inv_fp_data *fp = file->private_data;

	poll_wait(file, &fp->wait, wait);
	if (READ_ONCE(fp->pending)) {
		WRITE_ONCE(fp->pending, false);
		return POLLIN | POLLRDNORM;
	}
	return 0;
}

/**
 * inv_fp_ioctl - Control event delivery or forward a navigation key
 * @file: Open fingerprint device
 * @cmd: Vendor command number
 * @arg: User pointer to an unsigned key code for INV_SEND_GESTURE
 *
 * Enabling delivery clears any pending notification. Both controls
 * change the software gate checked by the interrupt handler.
 *
 * Return: Zero on success, -ENOSPC on a gesture error, or
 * -ENOIOCTLCMD for unsupported commands.
 */
static long inv_fp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct inv_fp_data *fp = file->private_data;
#ifdef CONFIG_INV_GESTURE
	unsigned int key;
	int ret;
#endif

	switch (cmd) {
	case INV_ENABLE_IRQ:
		WRITE_ONCE(fp->enabled, true);
		WRITE_ONCE(fp->pending, false);
		break;
	case INV_DISABLE_IRQ:
		WRITE_ONCE(fp->enabled, false);
		break;
#ifdef CONFIG_INV_GESTURE
	case INV_SEND_GESTURE:
		ret = copy_from_user(&key, (void __user *)arg, sizeof(key));
		if (ret) {
			printk("Fail to copy FP key data to Kernel Area\n");
			return -ENOSPC;
		}
		if (inv_coarse_navi_send_keyevent(fp, key)) {
			printk("Fail to send coarse navigation key\n");
			return -ENOSPC;
		}
		break;
#endif
	default:
		return -ENOIOCTLCMD;
	}
	return 0;
}

static const struct file_operations inv_fp_fops = {
	.owner = THIS_MODULE,
	.open = inv_fp_open,
	.poll = inv_fp_poll,
	.unlocked_ioctl = inv_fp_ioctl,
	.llseek = no_llseek,
};

/**
 * inv_irq_handler - Timestamp a rising edge and wake waiting readers
 * @irq: GPIO interrupt number
 * @arg: Sensor instance registered with the interrupt
 *
 * Return: IRQ_HANDLED even when event delivery is disabled.
 */
static irqreturn_t inv_irq_handler(int irq, void *arg)
{
	struct inv_fp_data *fp = arg;
	struct timespec ts;

	if (READ_ONCE(fp->enabled)) {
		get_monotonic_boottime(&ts);
		pm_wakeup_event(fp->dev, 700);
		WRITE_ONCE(fp->last_irq_time, timespec_to_ns(&ts));
		WRITE_ONCE(fp->pending, true);
		wake_up_interruptible(&fp->wait);
	}
	pr_debug("isr enable=%d\n", READ_ONCE(fp->enabled));
	return IRQ_HANDLED;
}

static int inv_fp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct inv_fp_data *fp;
	struct device_node *np = dev->of_node;
	int gpio, ret;

	if (!np)
		return -ENODEV;
	pr_info("TDK/Invensense fingerprint driver\n");
	fp = kzalloc(sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;
	platform_set_drvdata(pdev, fp);

	gpio = of_get_named_gpio(np, "fp-gpio", 0);
	ret = devm_gpio_request_one(dev, gpio, GPIOF_IN, "DMP");
	if (ret) {
		pr_err("%s: gpio_request failed with error %d\n", __func__, ret);
		goto free_fp;
	}
	fp->irq = gpio_to_irq(gpio);
	if (fp->irq < 0) {
		pr_err("%s: gpio_to_irq failed with error %d\n", __func__, fp->irq);
		gpio_free(gpio);
		goto free_fp;
	}
	ret = devm_request_threaded_irq(dev, fp->irq, inv_irq_handler,
			NULL, IRQF_TRIGGER_RISING, "inv_fp_irq", fp);
	if (ret) {
		pr_err("%s: request_threaded_irq failed with error %d\n", __func__, ret);
		goto free_fp;
	}

	fp->class = class_create(THIS_MODULE, "Invensense_fingerprint");
	if (IS_ERR(fp->class)) {
		ret = PTR_ERR(fp->class);
		goto free_fp;
	}
	ret = alloc_chrdev_region(&fp->devt, 0, 1, INV_NAME);
	if (ret < 0)
		goto destroy_class;
	fp->avdd = devm_regulator_get(dev, "avdd");
	if (IS_ERR(fp->avdd)) {
		ret = PTR_ERR(fp->avdd);
		dev_err(dev, "Unable to get the AVDD regulator (%d)\n", ret);
		goto destroy_class;
	}
	ret = regulator_set_load(fp->avdd, 6000);
	if (ret) {
		dev_err(dev, "Unable to set load for 3.3V, %d\n", ret);
		goto destroy_class;
	}
	ret = regulator_enable(fp->avdd);
	if (ret) {
		dev_err(dev, "Failed to enable vdd: %d\n", ret);
		goto destroy_class;
	}
	fp->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(fp->vdd)) {
		ret = PTR_ERR(fp->vdd);
		dev_err(dev, "Unable to get the VDD regulator (%d)\n", ret);
		goto destroy_class;
	}
	ret = regulator_enable(fp->vdd);
	if (ret) {
		dev_err(dev, "Failed to enable vdd: %d\n", ret);
		goto destroy_class;
	}
	fp->node = device_create(fp->class, NULL, fp->devt, NULL, "%s", INV_NAME);
	if (IS_ERR(fp->node)) {
		ret = PTR_ERR(fp->node);
		goto destroy_device;
	}
	cdev_init(&fp->cdev, &inv_fp_fops);
	fp->cdev.owner = THIS_MODULE;
	ret = cdev_add(&fp->cdev, fp->devt, 1);
	if (ret)
		goto del_cdev;
	dev_set_drvdata(fp->node, fp);
	ret = sysfs_create_group(&fp->node->kobj, &inv_fp_group);
	if (ret < 0) {
		pr_err("add_sysfs_interfaces failed.\n");
		goto del_cdev;
	}
	WRITE_ONCE(fp->pending, false);
	WRITE_ONCE(fp->enabled, false);
	init_waitqueue_head(&fp->wait);
	fp->dev = dev;
#ifdef CONFIG_INV_GESTURE
	inv_coarse_navi_probe(fp);
#endif
	device_init_wakeup(dev, true);
	printk("TDK/Invensense fingerprint driver successfully initialized\n");
	return 0;

del_cdev:
	cdev_del(&fp->cdev);
destroy_device:
	device_destroy(fp->class, fp->devt);
destroy_class:
	class_destroy(fp->class);
free_fp:
	kfree(fp);
	return ret;
}

static int inv_fp_suspend(struct device *dev)
{
	struct inv_fp_data *fp = dev_get_drvdata(dev);

	enable_irq_wake(fp->irq);
	return 0;
}

static int inv_fp_resume(struct device *dev)
{
	struct inv_fp_data *fp = dev_get_drvdata(dev);

	disable_irq_wake(fp->irq);
	return 0;
}

static const struct dev_pm_ops inv_fp_pmops = {
	.suspend = inv_fp_suspend,
	.resume = inv_fp_resume,
};
static const struct of_device_id inv_fp_of_ids[] = {
	{ .compatible = "invn,fingerprint_misc" },
	{ }
};
MODULE_DEVICE_TABLE(of, inv_fp_of_ids);

static const struct platform_device_id inv_fp_pd_ids[] = {
	{ "invn_fp", 0 },
	{ }
};
MODULE_DEVICE_TABLE(platform, inv_fp_pd_ids);

static struct platform_driver inv_fp_misc_driver = {
	.id_table = inv_fp_pd_ids,
	.probe = inv_fp_probe,
	.driver = {
		.name = "TDK/Invensense fingerprint",
		.of_match_table = inv_fp_of_ids,
		.pm = &inv_fp_pmops,
	},
};
module_platform_driver(inv_fp_misc_driver);
MODULE_LICENSE("GPL v2");
