// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6768 connectivity chip
 *
 * The SoC contains a block with its own processor that provides Bluetooth and
 * Wi-Fi. This driver owns its power and the serial link to it, starts its
 * firmware and switches the functions on and off for their drivers.
 *
 * Commands ("WMT") are 01 <op> <length, 2 bytes> <data>; the chip answers each
 * with an event, 02 <op> <length> <data>.
 */

#include <linux/auxiliary_bus.h>
#include <linux/bitops.h>
#include <linux/cleanup.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/seq_file.h>
#include <linux/serdev.h>
#include <linux/slab.h>
#include <linux/soc/mediatek/mtk-consys.h>
#include <linux/unaligned.h>

#include "mtk-consys.h"

#define PATCH_NAME		MTK_CONSYS_FW_DIR "soc1_0_patch_mcu_1a_1_hdr.bin"
#define PATCH_HDR_ADDR		0x18
#define PATCH_HDR_LEN		30	/* with the checksum after it */
#define PATCH_ADDR_MASK		0xffffff00
#define PATCH_DL_HDR_LEN	12

#define WMT_HDR_LEN		4UL
#define WMT_EVT			0x02
#define WMT_TIMEOUT_MS		2000
#define WMT_CALIBRATION_MS	10000
/* Kept free by other senders, so that a command never has to wait. */
#define WMT_RESERVED_FRAMES	1

MODULE_FIRMWARE(PATCH_NAME);

static DEFINE_MUTEX(consys_list_lock);
static LIST_HEAD(consys_list);

static const char * const consys_func_names[MTK_CONSYS_FUNCS] = {
	[MTK_CONSYS_BT] = "bt",
	[MTK_CONSYS_WIFI] = "wifi",
};

struct wmt_cmd {
	const char *name;
	const u8 *cmd;
	size_t cmd_len;
	const u8 *evt;			/* the answer */
	size_t evt_len;
	unsigned int delay_ms;		/* before the command */
	unsigned int timeout_ms;	/* 0: WMT_TIMEOUT_MS */
	bool evt_is_start;		/* the answer has more data than evt */
	bool may_refuse;		/* carry on after another answer */
};

#define BYTES(...)	(const u8[]){ __VA_ARGS__ }
#define CMD(...)	.cmd = BYTES(__VA_ARGS__), \
			.cmd_len = sizeof(BYTES(__VA_ARGS__))
#define EVT(...)	.evt = BYTES(__VA_ARGS__), \
			.evt_len = sizeof(BYTES(__VA_ARGS__))

/* After the patch, still in plain frames */
static const struct wmt_cmd wmt_plain_cmds[] = {
	{
		.name = "reset",
		CMD(0x01, 0x07, 0x01, 0x00, 0x04),
		EVT(0x02, 0x07, 0x01, 0x00, 0x00),
	}, {
		.name = "query link",
		CMD(0x01, 0x04, 0x01, 0x00, 0x04),
		EVT(0x02, 0x04, 0x06, 0x00, 0x00, 0x04, 0x11, 0x00, 0x00, 0x00),
	}, {
		.name = "enable full framing",
		CMD(0x01, 0x04, 0x05, 0x00, 0x03, 0xdb, 0x0e, 0x68, 0x01),
		EVT(0x02, 0x04, 0x02, 0x00, 0x00, 0x03),
	},
};

static const struct wmt_cmd wmt_query_stp = {
	.name = "query link",
	CMD(0x01, 0x04, 0x01, 0x00, 0x04),
	EVT(0x02, 0x04, 0x06, 0x00, 0x00, 0x04, 0xdb, 0x0e, 0x68, 0x01),
};

static const struct wmt_cmd wmt_init_cmds[] = {
	{
		.name = "set chip id",
		CMD(0x01, 0x02, 0x05, 0x00, 0x11, 0x68, 0x67, 0x00, 0x00),
		EVT(0x02, 0x02, 0x01, 0x00, 0x00),
		.may_refuse = true,
	}, {
		.name = "query radio",
		CMD(0x01, 0x02, 0x01, 0x00, 0x12),
		EVT(0x02, 0x02, 0x05, 0x00, 0x00),
		.evt_is_start = true,
	}, {
		.name = "LTE coexistence",
		CMD(0x01, 0x10, 0x02, 0x00, 0x15, 0x01),
		EVT(0x02, 0x10, 0x01, 0x00, 0x00),
		.delay_ms = 5,
		.may_refuse = true,
	}, {
		.name = "Bluetooth power reference",
		CMD(0x01, 0x02, 0x04, 0x00, 0x10, 0x03, 0xc0, 0x0e),
		EVT(0x02, 0x02, 0x01, 0x00, 0x00),
		.may_refuse = true,
	}, {
		.name = "calibration",
		CMD(0x01, 0x14, 0x01, 0x00, 0x01),
		EVT(0x02, 0x14, 0x02, 0x00, 0x00, 0x01),
		.evt_is_start = true,	/* the results follow */
		.timeout_ms = WMT_CALIBRATION_MS,
	},
};

static const struct wmt_cmd wmt_coex_cmds[] = {
	{
		.name = "coexistence 0x1e",
		CMD(0x01, 0x10, 0x04, 0x00, 0x1e, 0x00, 0x00, 0x00),
		EVT(0x02, 0x10, 0x01, 0x00, 0x00),
		.may_refuse = true,
	}, {
		.name = "coexistence 0x1f",
		CMD(0x01, 0x10, 0x04, 0x00, 0x1f, 0x00, 0x00, 0x00),
		EVT(0x02, 0x10, 0x01, 0x00, 0x00),
		.may_refuse = true,
	}, {
		.name = "coexistence 0x20",
		CMD(0x01, 0x10, 0x04, 0x00, 0x20, 0x00, 0x00, 0x00),
		EVT(0x02, 0x10, 0x01, 0x00, 0x00),
		.may_refuse = true,
	},
};

/* The link: bytes out */

static void consys_tx_work(struct work_struct *work)
{
	struct mtk_consys *cs = container_of(work, struct mtk_consys, tx_work);
	unsigned int len;
	int sent;
	u8 *data;

	/* If the port is full, its write_wakeup() continues this. */
	while ((len = kfifo_out_linear_ptr(&cs->tx_fifo, &data,
					   MTK_CONSYS_TX_FIFO_SIZE))) {
		sent = serdev_device_write_buf(cs->serdev, data, len);
		if (sent <= 0)
			break;
		kfifo_skip_count(&cs->tx_fifo, sent);
	}
}

static void consys_stp_xmit(void *priv, const u8 *data, size_t len)
{
	struct mtk_consys *cs = priv;

	/* Never queue half a frame. A lost one is sent again later. */
	if (kfifo_avail(&cs->tx_fifo) < len) {
		dev_warn_ratelimited(cs->dev, "send buffer full\n");
		return;
	}
	kfifo_in(&cs->tx_fifo, data, len);
	schedule_work(&cs->tx_work);
}

static void consys_write_wakeup(struct serdev_device *serdev)
{
	struct mtk_consys *cs = serdev_device_get_drvdata(serdev);

	serdev_device_write_wakeup(serdev);
	schedule_work(&cs->tx_work);
}

/* Only while no frames are on their way */
static int consys_write_raw(struct mtk_consys *cs, const u8 *data, size_t len)
{
	ssize_t sent = serdev_device_write(cs->serdev, data, len,
					   msecs_to_jiffies(WMT_TIMEOUT_MS));

	if (sent < 0)
		return sent;
	return sent == len ? 0 : -ETIMEDOUT;
}

/* The link: bytes in */

static void consys_rx_event(struct mtk_consys *cs, const u8 *data, size_t len)
{
	if (!cs->evt_wanted) {
		dev_dbg(cs->dev, "unexpected event, %zu bytes\n", len);
		return;
	}
	if (cs->evt_len < sizeof(cs->evt))
		memcpy(cs->evt + cs->evt_len, data,
		       min(len, sizeof(cs->evt) - cs->evt_len));
	cs->evt_len += len;

	if (cs->evt_len >= WMT_HDR_LEN &&
	    cs->evt_len >= WMT_HDR_LEN + get_unaligned_le16(cs->evt + 2)) {
		/* The chip also reports things nobody asked for. */
		if (cs->evt[0] != WMT_EVT || cs->evt[1] != cs->evt_op) {
			dev_dbg(cs->dev, "ignored event %#x\n", cs->evt[1]);
			cs->evt_len = 0;
			return;
		}
		cs->evt_wanted = false;
		complete(&cs->evt_done);
	}
}

static void consys_stp_recv(void *priv, u8 type, const u8 *data, size_t len)
{
	struct mtk_consys *cs = priv;

	const struct mtk_consys_client *bt = &cs->clients[MTK_CONSYS_BT];

	if (type == MTK_STP_WMT)
		consys_rx_event(cs, data, len);
	else if (type == MTK_STP_BT && bt->ops && bt->ops->bt_recv)
		bt->ops->bt_recv(bt->priv, data, len);
	else
		dev_dbg(cs->dev, "dropped %zu bytes of type %u\n", len, type);
}

static const struct mtk_stp_ops consys_stp_ops = {
	.xmit = consys_stp_xmit,
	.recv = consys_stp_recv,
};

/* Give the chip time to acknowledge what it has not yet. */
static void consys_update_ack_timer(struct mtk_consys *cs)
{
	lockdep_assert_held(&cs->link_lock);

	if (mtk_stp_pending(&cs->stp))
		mod_delayed_work(system_percpu_wq, &cs->ack_work,
				 msecs_to_jiffies(MTK_STP_TIMEOUT_MS));
	else
		cancel_delayed_work(&cs->ack_work);
}

/* Tell each user once. */
static void consys_notify_failed(struct mtk_consys *cs)
{
	struct mtk_consys_client *c;

	lockdep_assert_held(&cs->link_lock);

	for (c = cs->clients; c < cs->clients + MTK_CONSYS_FUNCS; c++) {
		if (!c->on)
			continue;
		c->on = false;
		if (c->ops && c->ops->failed)
			c->ops->failed(c->priv);
	}
}

static void consys_link_fail(struct mtk_consys *cs)
{
	cs->link_failed = true;
	complete(&cs->evt_done);
	consys_notify_failed(cs);
}

static void consys_ack_work(struct work_struct *work)
{
	struct mtk_consys *cs = container_of(work, struct mtk_consys,
					     ack_work.work);

	guard(mutex)(&cs->link_lock);
	if (!cs->link_open)
		return;
	if (mtk_stp_timeout(&cs->stp)) {
		dev_err(cs->dev, "the chip does not acknowledge\n");
		consys_link_fail(cs);
		return;
	}
	if (mtk_stp_pending(&cs->stp))
		cs->resends++;
	consys_update_ack_timer(cs);
}

static size_t consys_receive_buf(struct serdev_device *serdev, const u8 *data,
				 size_t count)
{
	struct mtk_consys *cs = serdev_device_get_drvdata(serdev);
	const struct mtk_consys_client *bt = &cs->clients[MTK_CONSYS_BT];
	u8 acked;

	guard(mutex)(&cs->link_lock);
	if (!cs->link_open || READ_ONCE(cs->mute))
		return count;

	acked = cs->stp.tx_acked;
	mtk_stp_rx(&cs->stp, data, count);
	if (cs->stp.tx_acked != acked)
		consys_update_ack_timer(cs);
	if (cs->bt_blocked && mtk_stp_room(&cs->stp) > WMT_RESERVED_FRAMES) {
		cs->bt_blocked = false;
		if (bt->on && bt->ops && bt->ops->bt_tx_ready)
			bt->ops->bt_tx_ready(bt->priv);
	}
	return count;
}

static const struct serdev_device_ops consys_serdev_ops = {
	.receive_buf = consys_receive_buf,
	.write_wakeup = consys_write_wakeup,
};

/* The port's RTS drives the line that wakes the chip's processor. */
static int consys_wake(struct mtk_consys *cs)
{
	int ret;

	guard(mutex)(&cs->wake_lock);
	scoped_guard(mutex, &cs->link_lock)
		if (!cs->link_open)
			return -ENODEV;
	ret = serdev_device_set_rts(cs->serdev, true);
	if (ret)
		return ret;
	usleep_range(128, 160);
	return serdev_device_set_rts(cs->serdev, false);
}

/* Commands */

static int consys_wmt_send(struct mtk_consys *cs, const struct wmt_cmd *c)
{
	bool wake;
	int ret;

	scoped_guard(mutex, &cs->link_lock) {
		/* The ROM does not sleep, and neither does a busy chip. */
		wake = !cs->stp.plain && !mtk_stp_pending(&cs->stp);
		cs->evt_len = 0;
		cs->evt_op = c->cmd[1];
		cs->evt_wanted = true;
		reinit_completion(&cs->evt_done);
		if (cs->link_failed)
			return -ETIMEDOUT;
	}

	if (wake) {
		ret = consys_wake(cs);
		if (ret)
			return ret;
	}
	guard(mutex)(&cs->link_lock);
	ret = mtk_stp_send(&cs->stp, MTK_STP_WMT, c->cmd, c->cmd_len);
	if (!ret)
		consys_update_ack_timer(cs);
	return ret;
}

static bool consys_evt_ok(const struct mtk_consys *cs, const struct wmt_cmd *c)
{
	if (!c->evt_is_start)
		return cs->evt_len == c->evt_len &&
		       !memcmp(cs->evt, c->evt, c->evt_len);

	/* Everything but the length has to match. */
	return cs->evt_len >= c->evt_len && !memcmp(cs->evt, c->evt, 2) &&
	       !memcmp(cs->evt + WMT_HDR_LEN, c->evt + WMT_HDR_LEN,
		       c->evt_len - WMT_HDR_LEN);
}

/*
 * Returns -ETIMEDOUT if the chip is silent, -EPROTO for an answer other than
 * the expected one.
 */
static int consys_wmt(struct mtk_consys *cs, const struct wmt_cmd *c)
{
	unsigned int timeout = c->timeout_ms ?: WMT_TIMEOUT_MS;
	bool done;
	int ret;

	lockdep_assert_held(&cs->lock);

	if (c->delay_ms)
		msleep(c->delay_ms);
	ret = consys_wmt_send(cs, c);
	if (ret) {
		dev_err(cs->dev, "cannot send \"%s\": %d\n", c->name, ret);
		return ret;
	}
	done = wait_for_completion_timeout(&cs->evt_done,
					   msecs_to_jiffies(timeout));

	guard(mutex)(&cs->link_lock);
	cs->evt_wanted = false;
	if (!done || cs->link_failed) {
		dev_err(cs->dev, "no answer to \"%s\"\n", c->name);
		return -ETIMEDOUT;
	}
	if (!consys_evt_ok(cs, c)) {
		/* No more than the status: calibration data is private. */
		dev_warn(cs->dev, "unexpected answer to \"%s\": %*ph\n",
			 c->name, (int)min(cs->evt_len, WMT_HDR_LEN + 1),
			 cs->evt);
		return c->may_refuse ? 0 : -EPROTO;
	}
	return 0;
}

static int consys_wmt_list(struct mtk_consys *cs, const struct wmt_cmd *cmds,
			   size_t count)
{
	int ret = 0;

	while (count-- && !ret)
		ret = consys_wmt(cs, cmds++);
	return ret;
}

static int consys_wmt_func(struct mtk_consys *cs, enum mtk_consys_func func,
			   bool on)
{
	const u8 cmd[] = { 0x01, 0x06, 0x02, 0x00, func, on };
	const struct wmt_cmd c = {
		.name = on ? "function on" : "function off",
		.cmd = cmd,
		.cmd_len = sizeof(cmd),
		EVT(0x02, 0x06, 0x01, 0x00, 0x00),
	};

	return consys_wmt(cs, &c);
}

/* Start and stop */

static int consys_send_patch(struct mtk_consys *cs, const u8 *data, size_t len,
			     u32 addr)
{
	u8 cmd[] = {
		0x01, 0x01, 0x11, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,		/* address */
		0x00, 0x00, 0x00, 0x00,		/* length */
		0x00, 0x00, 0x00, 0x00,
		0x2f, 0x02, 0x02, 0x00,
	};
	const struct wmt_cmd c = {
		.name = "patch download",
		.cmd = cmd,
		.cmd_len = sizeof(cmd),
		EVT(0x02, 0x01, 0x01, 0x00, 0x00),
	};
	u8 hdr[PATCH_DL_HDR_LEN] = {};
	int ret;

	put_unaligned_le32(addr, cmd + 5);
	put_unaligned_le32(len, cmd + 9);
	ret = consys_wmt(cs, &c);
	if (ret)
		return ret;

	/* No frames around these, and no reply. The next command shows whether they arrived. */
	put_unaligned_le32(len + sizeof(hdr), hdr);
	ret = consys_write_raw(cs, hdr, sizeof(hdr));
	if (!ret)
		ret = consys_write_raw(cs, data, len);
	if (ret)
		dev_err(cs->dev, "cannot send the patch: %d\n", ret);
	return ret;
}

static int consys_load_patch(struct mtk_consys *cs)
{
	const struct firmware *fw;
	int ret;

	ret = request_firmware(&fw, PATCH_NAME, cs->dev);
	if (ret) {
		dev_err(cs->dev, "cannot load %s: %d\n", PATCH_NAME, ret);
		return ret;
	}
	if (fw->size <= PATCH_HDR_LEN) {
		dev_err(cs->dev, "%s is too short (%zu bytes)\n", PATCH_NAME,
			fw->size);
		ret = -EINVAL;
	} else {
		ret = consys_send_patch(cs, fw->data + PATCH_HDR_LEN,
					fw->size - PATCH_HDR_LEN,
					get_unaligned_le32(fw->data +
							   PATCH_HDR_ADDR) &
					PATCH_ADDR_MASK);
	}
	release_firmware(fw);
	return ret;
}

static int consys_open_link(struct mtk_consys *cs)
{
	int ret;

	kfifo_reset(&cs->tx_fifo);
	ret = serdev_device_open(cs->serdev);
	if (ret) {
		dev_err(cs->dev, "cannot open the serial port: %d\n", ret);
		return ret;
	}
	serdev_device_set_flow_control(cs->serdev, false);
	serdev_device_set_rts(cs->serdev, false);
	enable_work(&cs->tx_work);

	guard(mutex)(&cs->link_lock);
	cs->link_failed = false;
	cs->bt_blocked = false;
	mtk_stp_reset_plain(&cs->stp);
	cs->link_open = true;
	return 0;
}

static void consys_close_link(struct mtk_consys *cs)
{
	scoped_guard(mutex, &cs->link_lock) {
		if (!cs->link_open)
			return;
		cs->link_open = false;
	}
	cancel_delayed_work_sync(&cs->ack_work);
	disable_work_sync(&cs->tx_work);
	guard(mutex)(&cs->wake_lock);
	serdev_device_close(cs->serdev);
}

static void consys_stop(struct mtk_consys *cs)
{
	lockdep_assert_held(&cs->lock);

	cs->ready = false;
	cs->funcs = 0;
	scoped_guard(mutex, &cs->link_lock)
		consys_notify_failed(cs);
	consys_close_link(cs);
	/* Without power a register access would hang the system. */
	if (cs->clients[MTK_CONSYS_WIFI].ops)
		cs->off_pending = true;
	else
		mtk_consys_hw_off(cs);
}

static int consys_boot_firmware(struct mtk_consys *cs)
{
	int ret;

	ret = consys_load_patch(cs);
	if (ret)
		return ret;
	ret = consys_wmt_list(cs, wmt_plain_cmds,
			      ARRAY_SIZE(wmt_plain_cmds));
	if (ret)
		return ret;

	scoped_guard(mutex, &cs->link_lock)
		mtk_stp_reset(&cs->stp);
	usleep_range(10000, 12000);

	ret = consys_wmt(cs, &wmt_query_stp);
	if (ret)
		return ret;
	ret = consys_wmt_list(cs, wmt_init_cmds, ARRAY_SIZE(wmt_init_cmds));
	if (ret)
		return ret;
	mtk_consys_hw_calibrated(cs);
	return consys_wmt_list(cs, wmt_coex_cmds, ARRAY_SIZE(wmt_coex_cmds));
}

static int consys_start(struct mtk_consys *cs)
{
	int ret;

	lockdep_assert_held(&cs->lock);

	cs->starts++;
	/*
	 * Setting up the port may send stray bytes: do it while the chip is
	 * not listening yet.
	 */
	ret = consys_open_link(cs);
	if (ret)
		return ret;
	ret = mtk_consys_hw_on(cs);
	if (!ret)
		ret = consys_boot_firmware(cs);
	if (ret) {
		consys_stop(cs);
		return ret;
	}
	cs->ready = true;
	return 0;
}

/* For the Bluetooth and Wi-Fi drivers */

static void consys_set_client(struct mtk_consys *cs, enum mtk_consys_func func,
			      const struct mtk_consys_ops *ops, void *priv)
{
	guard(mutex)(&cs->link_lock);
	cs->clients[func] = (struct mtk_consys_client){ ops, priv };
}

static bool consys_link_failed(struct mtk_consys *cs)
{
	guard(mutex)(&cs->link_lock);
	return cs->link_failed;
}

/* From here on the user hears of failures through its ops. */
static int consys_client_on(struct mtk_consys *cs, enum mtk_consys_func func)
{
	guard(mutex)(&cs->link_lock);
	if (cs->link_failed)
		return -ETIMEDOUT;
	cs->clients[func].on = true;
	return 0;
}

/*
 * After a failure the chip can start again when the Wi-Fi driver has let go of
 * it, too.
 */
static int consys_lock_for_start(struct mtk_consys *cs)
{
	unsigned long end = jiffies + 10 * HZ;

	for (;;) {
		mutex_lock(&cs->lock);
		if (cs->ready && consys_link_failed(cs))
			consys_stop(cs);
		if (!cs->off_pending)
			return 0;
		mutex_unlock(&cs->lock);

		if (time_after(jiffies, end))
			return -EBUSY;
		wait_event_timeout(cs->off_wait, !READ_ONCE(cs->off_pending),
				   HZ);
	}
}

static int consys_func_on_locked(struct mtk_consys *cs,
				 enum mtk_consys_func func,
				 const struct mtk_consys_ops *ops, void *priv)
{
	const struct mtk_consys_client *c = &cs->clients[func];
	int ret;

	lockdep_assert_held(&cs->lock);

	if (cs->funcs & BIT(func))
		return c->ops == ops && c->priv == priv ? 0 : -EBUSY;
	if (!cs->ready) {
		ret = consys_start(cs);
		if (ret)
			return ret;
	}

	consys_set_client(cs, func, ops, priv);
	ret = consys_wmt_func(cs, func, true);
	if (!ret)
		ret = consys_client_on(cs, func);
	if (!ret) {
		cs->funcs |= BIT(func);
		return 0;
	}
	consys_set_client(cs, func, NULL, NULL);
	if (ret != -EPROTO || !cs->funcs)
		consys_stop(cs);
	return ret;
}

int mtk_consys_func_on(struct mtk_consys *cs, enum mtk_consys_func func,
		       const struct mtk_consys_ops *ops, void *priv)
{
	bool was_ready;
	int ret;

	ret = consys_lock_for_start(cs);
	if (ret)
		return ret;
	was_ready = cs->ready;
	ret = consys_func_on_locked(cs, func, ops, priv);
	if (ret && was_ready && !cs->ready) {
		/*
		 * The chip was running for the other function, but in no state
		 * to start this one, and has been stopped: start it afresh.
		 */
		mutex_unlock(&cs->lock);
		ret = consys_lock_for_start(cs);
		if (ret)
			return ret;
		ret = consys_func_on_locked(cs, func, ops, priv);
	}
	mutex_unlock(&cs->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_consys_func_on);

void mtk_consys_func_off(struct mtk_consys *cs, enum mtk_consys_func func)
{
	int ret;

	guard(mutex)(&cs->lock);
	consys_set_client(cs, func, NULL, NULL);
	if (func == MTK_CONSYS_WIFI && cs->off_pending) {
		mtk_consys_hw_off(cs);
		cs->off_pending = false;
		wake_up_all(&cs->off_wait);
	}
	/* Off already if the chip failed in the meantime */
	if (!(cs->funcs & BIT(func)))
		return;

	ret = consys_wmt_func(cs, func, false);
	cs->funcs &= ~BIT(func);
	if (!cs->funcs || (ret && ret != -EPROTO))
		consys_stop(cs);
}
EXPORT_SYMBOL_GPL(mtk_consys_func_off);

int mtk_consys_bt_send(struct mtk_consys *cs, const u8 *data, size_t len)
{
	const struct mtk_consys_client *bt = &cs->clients[MTK_CONSYS_BT];
	bool wake;
	int ret;

	scoped_guard(mutex, &cs->link_lock)
		wake = bt->on && !mtk_stp_pending(&cs->stp);
	if (wake) {
		ret = consys_wake(cs);
		if (ret)
			return ret;
	}

	guard(mutex)(&cs->link_lock);
	if (!bt->on)
		return -ENODEV;
	if (mtk_stp_room(&cs->stp) <= WMT_RESERVED_FRAMES) {
		cs->bt_blocked = true;
		return -EAGAIN;
	}
	ret = mtk_stp_send(&cs->stp, MTK_STP_BT, data, len);
	if (!ret)
		consys_update_ack_timer(cs);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_consys_bt_send);

struct mtk_consys *mtk_consys_from_aux(struct auxiliary_device *adev)
{
	return dev_get_platdata(&adev->dev);
}
EXPORT_SYMBOL_GPL(mtk_consys_from_aux);

phys_addr_t mtk_consys_mem(struct mtk_consys *cs, size_t *size)
{
	*size = resource_size(&cs->mem_res);
	return cs->mem_res.start;
}
EXPORT_SYMBOL_GPL(mtk_consys_mem);

struct mtk_consys *devm_mtk_consys_get(struct device *dev)
{
	struct device_node *np __free(device_node) =
		of_parse_phandle(dev->of_node, "mediatek,connectivity", 0);
	struct mtk_consys *cs;

	if (!np)
		return ERR_PTR(-ENODEV);

	guard(mutex)(&consys_list_lock);
	list_for_each_entry(cs, &consys_list, list) {
		if (cs->dev->of_node != np)
			continue;
		/* Unbinds @dev before the chip, and suspends it first. */
		if (!device_link_add(dev, cs->dev, DL_FLAG_AUTOREMOVE_CONSUMER))
			return ERR_PTR(-EINVAL);
		return cs;
	}
	return ERR_PTR(-EPROBE_DEFER);
}
EXPORT_SYMBOL_GPL(devm_mtk_consys_get);

/* debugfs */

static int consys_state_show(struct seq_file *s, void *unused)
{
	struct mtk_consys *cs = s->private;
	unsigned int func;

	guard(mutex)(&cs->lock);
	seq_printf(s, "state: %s\n", cs->ready ? "ready" : "off");
	seq_printf(s, "version: %#x\n", cs->version);
	seq_printf(s, "starts: %u\n", cs->starts);
	seq_printf(s, "resends: %u\n", READ_ONCE(cs->resends));
	seq_puts(s, "users:");
	for_each_set_bit(func, &cs->funcs, ARRAY_SIZE(consys_func_names))
		seq_printf(s, " %s", consys_func_names[func]);
	seq_putc(s, '\n');
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(consys_state);

static int consys_query_set(void *data, u64 unused)
{
	struct mtk_consys *cs = data;
	int ret;

	guard(mutex)(&cs->lock);
	if (!cs->ready)
		return -ENODEV;
	ret = consys_wmt(cs, &wmt_query_stp);
	if (ret && ret != -EPROTO)
		consys_stop(cs);
	return ret;
}
DEFINE_DEBUGFS_ATTRIBUTE(consys_query_fops, NULL, consys_query_set, "%llu\n");

/* Pretend that the chip stopped acknowledging. */
static int consys_fail_set(void *data, u64 unused)
{
	struct mtk_consys *cs = data;

	guard(mutex)(&cs->link_lock);
	if (!cs->link_open)
		return -ENODEV;
	consys_link_fail(cs);
	return 0;
}
DEFINE_DEBUGFS_ATTRIBUTE(consys_fail_fops, NULL, consys_fail_set, "%llu\n");

static ssize_t consys_func_write(struct file *file, const char __user *ubuf,
				 size_t count, bool on)
{
	struct mtk_consys *cs = file->private_data;
	unsigned int func;
	char name[8] = {};
	ssize_t len;
	int ret = 0;

	len = simple_write_to_buffer(name, sizeof(name) - 1, &(loff_t){ 0 },
				     ubuf, count);
	if (len < 0)
		return len;
	for (func = 0; func < ARRAY_SIZE(consys_func_names); func++)
		if (consys_func_names[func] &&
		    sysfs_streq(name, consys_func_names[func]))
			break;
	if (func == ARRAY_SIZE(consys_func_names))
		return -EINVAL;

	if (on)
		ret = mtk_consys_func_on(cs, func, NULL, NULL);
	else
		mtk_consys_func_off(cs, func);
	return ret ?: count;
}

static ssize_t consys_func_on_write(struct file *file, const char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	return consys_func_write(file, ubuf, count, true);
}

static ssize_t consys_func_off_write(struct file *file, const char __user *ubuf,
				     size_t count, loff_t *ppos)
{
	return consys_func_write(file, ubuf, count, false);
}

static const struct file_operations consys_func_on_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = consys_func_on_write,
};

static const struct file_operations consys_func_off_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = consys_func_off_write,
};

static void consys_debugfs_create(struct mtk_consys *cs)
{
	struct dentry *dir = debugfs_create_dir("mtk-consys", NULL);

	debugfs_create_file("state", 0400, dir, cs, &consys_state_fops);
	debugfs_create_file("func-on", 0200, dir, cs, &consys_func_on_fops);
	debugfs_create_file("func-off", 0200, dir, cs, &consys_func_off_fops);
	debugfs_create_file_unsafe("query", 0200, dir, cs, &consys_query_fops);
	debugfs_create_file_unsafe("fail", 0200, dir, cs, &consys_fail_fops);
	debugfs_create_bool("mute", 0600, dir, &cs->mute);
	cs->debugfs = dir;
}

/* Driver */

static void consys_free_fifo(void *fifo)
{
	kfifo_free((struct kfifo *)fifo);
}

static void consys_bt_release(struct device *dev)
{
	kfree(to_auxiliary_dev(dev));
}

/*
 * Not with auxiliary_device_create(): that hands on the chip's device tree
 * node, and with it the power domain, which would then never be switched off.
 */
static struct auxiliary_device *consys_create_bt(struct mtk_consys *cs)
{
	struct auxiliary_device *adev = kzalloc_obj(*adev);

	if (!adev)
		return NULL;
	adev->name = "bt";
	adev->dev.parent = cs->dev;
	adev->dev.platform_data = cs;
	adev->dev.release = consys_bt_release;
	if (auxiliary_device_init(adev)) {
		kfree(adev);
		return NULL;
	}
	if (auxiliary_device_add(adev)) {
		auxiliary_device_uninit(adev);
		return NULL;
	}
	return adev;
}

static void consys_unregister(struct mtk_consys *cs)
{
	/* Waits for writers: none may start the chip afterwards. */
	debugfs_remove_recursive(cs->debugfs);
	scoped_guard(mutex, &consys_list_lock)
		list_del(&cs->list);
}

static int mtk_consys_probe(struct serdev_device *serdev)
{
	struct device *dev = &serdev->dev;
	struct mtk_consys *cs;
	int ret;

	cs = devm_kzalloc(dev, sizeof(*cs), GFP_KERNEL);
	if (!cs)
		return -ENOMEM;
	cs->dev = dev;
	cs->serdev = serdev;
	ret = devm_mutex_init(dev, &cs->lock);
	if (ret)
		return ret;
	ret = devm_mutex_init(dev, &cs->wake_lock);
	if (ret)
		return ret;
	ret = devm_mutex_init(dev, &cs->link_lock);
	if (ret)
		return ret;
	init_waitqueue_head(&cs->off_wait);
	init_completion(&cs->evt_done);
	INIT_DELAYED_WORK(&cs->ack_work, consys_ack_work);
	/* Runs only while the serial port is open */
	INIT_WORK(&cs->tx_work, consys_tx_work);
	disable_work(&cs->tx_work);
	mtk_stp_init(&cs->stp, &consys_stp_ops, cs);

	ret = kfifo_alloc(&cs->tx_fifo, MTK_CONSYS_TX_FIFO_SIZE, GFP_KERNEL);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, consys_free_fifo, &cs->tx_fifo);
	if (ret)
		return ret;

	serdev_device_set_drvdata(serdev, cs);
	serdev_device_set_client_ops(serdev, &consys_serdev_ops);

	ret = mtk_consys_hw_probe(cs);
	if (ret)
		return ret;

	scoped_guard(mutex, &consys_list_lock)
		list_add(&cs->list, &consys_list);
	consys_debugfs_create(cs);

	/* For the Bluetooth driver, which has no hardware of its own */
	cs->bt_adev = consys_create_bt(cs);
	if (!cs->bt_adev) {
		consys_unregister(cs);
		return -ENODEV;
	}
	return 0;
}

static void mtk_consys_remove(struct serdev_device *serdev)
{
	struct mtk_consys *cs = serdev_device_get_drvdata(serdev);

	auxiliary_device_destroy(cs->bt_adev);
	consys_unregister(cs);
	guard(mutex)(&cs->lock);
	consys_stop(cs);
}

static int mtk_consys_suspend(struct device *dev)
{
	struct mtk_consys *cs = dev_get_drvdata(dev);

	guard(mutex)(&cs->lock);
	if (!cs->ready)
		return 0;
	cancel_delayed_work_sync(&cs->ack_work);
	/* Keeps the power domain on: the firmware would be lost. */
	device_set_awake_path(dev);
	return 0;
}

static int mtk_consys_resume(struct device *dev)
{
	struct mtk_consys *cs = dev_get_drvdata(dev);

	guard(mutex)(&cs->link_lock);
	if (cs->link_open)
		consys_update_ack_timer(cs);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(mtk_consys_pm_ops, mtk_consys_suspend,
				mtk_consys_resume);

static const struct of_device_id mtk_consys_of_match[] = {
	{ .compatible = "mediatek,mt6768-connectivity" },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_consys_of_match);

static struct serdev_device_driver mtk_consys_driver = {
	.probe = mtk_consys_probe,
	.remove = mtk_consys_remove,
	.driver = {
		.name = "mtk-consys",
		.of_match_table = mtk_consys_of_match,
		.pm = pm_sleep_ptr(&mtk_consys_pm_ops),
	},
};
module_serdev_device_driver(mtk_consys_driver);

MODULE_DESCRIPTION("MediaTek MT6768 connectivity chip");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("MTK_CONSYS");
