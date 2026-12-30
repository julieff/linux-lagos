// SPDX-License-Identifier: GPL-2.0-only
/*
 * The modem keeps its settings and calibration in files that it asks for by
 * message. A program answers them through /dev/mtk_ccci_files: the modem runs
 * as long as it is open.
 */

#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/poll.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "mtk_ccci.h"

/* Header, operation and count, and at most one part of a longer reply */
#define FILES_MSG_MIN		24
#define FILES_MSG_MAX		3476
/* More than this waits in the ring. The modem has 5 requests at a time. */
#define FILES_BACKLOG		16

#define FULL_RETRY_MS		2
#define FULL_LIMIT_MS		2000

/* Called by the reader of the rings. */
bool mtk_ccci_files_ready(struct mtk_ccci *cc)
{
	return skb_queue_len_lockless(&cc->files_rx) < FILES_BACKLOG;
}

void mtk_ccci_files_receive(struct mtk_ccci *cc, const void *msg, size_t len)
{
	struct sk_buff *skb;

	if (!test_bit(0, &cc->files_open))
		return;
	skb = alloc_skb(len, GFP_KERNEL);
	if (!skb) {
		dev_err(cc->dev, "no memory for a file request\n");
		return;
	}
	skb_put_data(skb, msg, len);
	skb_queue_tail(&cc->files_rx, skb);
	wake_up_interruptible(&cc->wait);
}

static bool modem_runs(struct mtk_ccci *cc)
{
	enum mtk_ccci_state state = READ_ONCE(cc->state);

	return state == MTK_CCCI_HANDSHAKE1 || state == MTK_CCCI_READY;
}

static int files_open(struct inode *inode, struct file *file)
{
	struct mtk_ccci *cc = container_of(file->private_data, struct mtk_ccci, files);
	int ret;

	if (test_and_set_bit(0, &cc->files_open))
		return -EBUSY;
	skb_queue_purge(&cc->files_rx);
	ret = mtk_ccci_start(cc);
	if (ret) {
		clear_bit(0, &cc->files_open);
		return ret;
	}
	file->private_data = cc;
	return stream_open(inode, file);
}

static int files_release(struct inode *inode, struct file *file)
{
	struct mtk_ccci *cc = file->private_data;

	mtk_ccci_stop(cc);
	skb_queue_purge(&cc->files_rx);
	clear_bit(0, &cc->files_open);
	return 0;
}

/* One whole message at a time; the end of the file once the modem is off */
static ssize_t files_read(struct file *file, char __user *buf, size_t size, loff_t *pos)
{
	struct mtk_ccci *cc = file->private_data;
	struct sk_buff *skb;
	ssize_t ret;

	while (!(skb = skb_dequeue(&cc->files_rx))) {
		if (!modem_runs(cc))
			return 0;
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(cc->wait, !skb_queue_empty(&cc->files_rx) ||
					       !modem_runs(cc));
		if (ret)
			return ret;
	}
	ret = skb->len;
	if (skb->len > size)
		ret = -EMSGSIZE;
	else if (copy_to_user(buf, skb->data, skb->len))
		ret = -EFAULT;
	if (ret < 0)
		skb_queue_head(&cc->files_rx, skb);
	else
		kfree_skb(skb);
	/* There may be more in the ring. */
	mtk_ccci_kick(cc);
	return ret;
}

static ssize_t files_write(struct file *file, const char __user *buf, size_t len, loff_t *pos)
{
	struct mtk_ccci *cc = file->private_data;
	void *msg __free(kfree) = NULL;
	struct mtk_ccci_hdr *hdr;
	int ret, waited;

	if (len < FILES_MSG_MIN || len > FILES_MSG_MAX)
		return -EINVAL;
	msg = memdup_user(buf, len);
	if (IS_ERR(msg))
		return PTR_ERR(no_free_ptr(msg));
	hdr = msg;
	hdr->len = cpu_to_le32(len);

	/* The modem does not say when it has made room. */
	for (waited = 0; ; waited += FULL_RETRY_MS) {
		ret = mtk_ccci_send(cc, CH_FILES_TX, msg, len);
		if (ret != -EAGAIN || (file->f_flags & O_NONBLOCK) || waited >= FULL_LIMIT_MS)
			break;
		if (msleep_interruptible(FULL_RETRY_MS))
			return -EINTR;
	}
	return ret ?: len;
}

static __poll_t files_poll(struct file *file, poll_table *wait)
{
	struct mtk_ccci *cc = file->private_data;
	__poll_t mask = 0;

	poll_wait(file, &cc->wait, wait);
	if (!modem_runs(cc))
		mask |= EPOLLHUP | EPOLLIN | EPOLLRDNORM;
	else
		mask |= EPOLLOUT | EPOLLWRNORM;
	if (!skb_queue_empty(&cc->files_rx))
		mask |= EPOLLIN | EPOLLRDNORM;
	return mask;
}

static const struct file_operations files_fops = {
	.owner = THIS_MODULE,
	.open = files_open,
	.release = files_release,
	.read = files_read,
	.write = files_write,
	.poll = files_poll,
};

int mtk_ccci_files_init(struct mtk_ccci *cc)
{
	skb_queue_head_init(&cc->files_rx);
	cc->files.minor = MISC_DYNAMIC_MINOR;
	cc->files.name = "mtk_ccci_files";
	cc->files.fops = &files_fops;
	cc->files.parent = cc->dev;
	cc->files.mode = 0600;
	return misc_register(&cc->files);
}

void mtk_ccci_files_exit(struct mtk_ccci *cc)
{
	misc_deregister(&cc->files);
}
