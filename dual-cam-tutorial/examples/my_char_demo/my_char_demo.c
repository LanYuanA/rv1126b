// SPDX-License-Identifier: GPL-2.0
/*
 * my_char_demo.c - Real Linux 6.1 Character Device Driver Lab for RV1126B
 *
 * Demonstrates complete VFS <-> cdev lifecycle:
 *   alloc_chrdev_region -> cdev_init/cdev_add -> class_create/device_create
 *   open -> write (copy_from_user) -> read (copy_to_user) -> unlocked_ioctl -> release
 *   and clean reverse teardown in module_exit.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/ioctl.h>

#define DEV_NAME      "my_char_demo"
#define BUF_CAPACITY  256
#define DEMO_IOC_MAGIC 'D'
#define DEMO_IOC_CLEAR _IO(DEMO_IOC_MAGIC, 0)
#define DEMO_IOC_GETLEN _IOR(DEMO_IOC_MAGIC, 1, int)

struct my_char_dev {
	dev_t devno;
	struct cdev cdev;
	struct class *cls;
	struct device *dev;
	struct mutex lock;
	char kbuf[BUF_CAPACITY];
	size_t data_len;
};

static struct my_char_dev g_demo;

static int demo_open(struct inode *inode, struct file *filp)
{
	struct my_char_dev *d = container_of(inode->i_cdev, struct my_char_dev, cdev);

	filp->private_data = d;
	pr_info("my_char_demo: open() by pid=%d (%s)\n", current->pid, current->comm);
	return 0;
}

static int demo_release(struct inode *inode, struct file *filp)
{
	pr_info("my_char_demo: release() by pid=%d\n", current->pid);
	return 0;
}

static ssize_t demo_read(struct file *filp, char __user *ubuf, size_t count, loff_t *ppos)
{
	struct my_char_dev *d = filp->private_data;
	ssize_t ret;

	if (mutex_lock_interruptible(&d->lock))
		return -ERESTARTSYS;

	if (*ppos >= d->data_len) {
		ret = 0; /* EOF so cat terminates cleanly */
		goto out;
	}
	if (count > d->data_len - *ppos)
		count = d->data_len - *ppos;

	if (copy_to_user(ubuf, d->kbuf + *ppos, count)) {
		ret = -EFAULT;
		goto out;
	}
	*ppos += count;
	ret = count;
	pr_info("my_char_demo: read() returned %zd bytes\n", ret);

out:
	mutex_unlock(&d->lock);
	return ret;
}

static ssize_t demo_write(struct file *filp, const char __user *ubuf, size_t count, loff_t *ppos)
{
	struct my_char_dev *d = filp->private_data;
	ssize_t ret;

	if (mutex_lock_interruptible(&d->lock))
		return -ERESTARTSYS;

	if (count > BUF_CAPACITY - 1)
		count = BUF_CAPACITY - 1;

	if (copy_from_user(d->kbuf, ubuf, count)) {
		ret = -EFAULT;
		goto out;
	}
	d->kbuf[count] = '\0';
	d->data_len = count;
	*ppos = 0;
	ret = count;
	pr_info("my_char_demo: write() stored %zd bytes\n", ret);

out:
	mutex_unlock(&d->lock);
	return ret;
}

static long demo_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct my_char_dev *d = filp->private_data;
	int len;

	switch (cmd) {
	case DEMO_IOC_CLEAR:
		mutex_lock(&d->lock);
		d->data_len = 0;
		d->kbuf[0] = '\0';
		mutex_unlock(&d->lock);
		pr_info("my_char_demo: ioctl CLEAR\n");
		return 0;
	case DEMO_IOC_GETLEN:
		mutex_lock(&d->lock);
		len = (int)d->data_len;
		mutex_unlock(&d->lock);
		if (copy_to_user((int __user *)arg, &len, sizeof(len)))
			return -EFAULT;
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations demo_fops = {
	.owner          = THIS_MODULE,
	.open           = demo_open,
	.release        = demo_release,
	.read           = demo_read,
	.write          = demo_write,
	.unlocked_ioctl = demo_ioctl,
};

static int __init my_char_demo_init(void)
{
	int ret;

	mutex_init(&g_demo.lock);

	ret = alloc_chrdev_region(&g_demo.devno, 0, 1, DEV_NAME);
	if (ret < 0)
		return ret;

	cdev_init(&g_demo.cdev, &demo_fops);
	g_demo.cdev.owner = THIS_MODULE;
	ret = cdev_add(&g_demo.cdev, g_demo.devno, 1);
	if (ret < 0)
		goto err_cdev;

	g_demo.cls = class_create(THIS_MODULE, DEV_NAME);
	if (IS_ERR(g_demo.cls)) {
		ret = PTR_ERR(g_demo.cls);
		goto err_class;
	}

	g_demo.dev = device_create(g_demo.cls, NULL, g_demo.devno, NULL, DEV_NAME);
	if (IS_ERR(g_demo.dev)) {
		ret = PTR_ERR(g_demo.dev);
		goto err_device;
	}

	pr_info("my_char_demo: loaded major=%d minor=%d (/dev/%s)\n",
		MAJOR(g_demo.devno), MINOR(g_demo.devno), DEV_NAME);
	return 0;

err_device:
	class_destroy(g_demo.cls);
err_class:
	cdev_del(&g_demo.cdev);
err_cdev:
	unregister_chrdev_region(g_demo.devno, 1);
	return ret;
}

static void __exit my_char_demo_exit(void)
{
	device_destroy(g_demo.cls, g_demo.devno);
	class_destroy(g_demo.cls);
	cdev_del(&g_demo.cdev);
	unregister_chrdev_region(g_demo.devno, 1);
	pr_info("my_char_demo: unloaded cleanly\n");
}

module_init(my_char_demo_init);
module_exit(my_char_demo_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("RV1126B Dual-Cam Guide");
MODULE_DESCRIPTION("Character device driver lab verified on RV1126B Linux 6.1");
