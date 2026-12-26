// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bluetooth of the connectivity chip built into MediaTek's MT6768
 *
 * The chip driver (mtk-consys) owns the serial link, which Bluetooth shares
 * with the other radios. This driver only passes HCI packets to and from it.
 */

#include <linux/auxiliary_bus.h>
#include <linux/module.h>
#include <linux/soc/mediatek/mtk-consys.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>
#include <net/bluetooth/hci_h4.h>

#include "btmtk.h"
#include "btmtkconsys.h"

struct btmtkconsys {
	struct hci_dev *hdev;
	struct mtk_consys *cs;

	struct work_struct tx_work;
	struct sk_buff_head txq;

	/* Only touched by bt_recv while Bluetooth is on */
	struct sk_buff *rx_skb;
	bool rx_complained;
};

static int btmtkconsys_recv_event(struct hci_dev *hdev, struct sk_buff *skb)
{
	btmtkconsys_fix_event(skb);
	return hci_recv_frame(hdev, skb);
}

static const struct h4_recv_pkt btmtkconsys_pkts[] = {
	{ H4_RECV_ACL,   .recv = hci_recv_frame },
	{ H4_RECV_SCO,   .recv = hci_recv_frame },
	{ H4_RECV_EVENT, .recv = btmtkconsys_recv_event },
	{ H4_RECV_ISO,   .recv = hci_recv_frame },
};

static void btmtkconsys_recv(void *priv, const u8 *data, size_t len)
{
	struct btmtkconsys *bt = priv;
	struct hci_dev *hdev = bt->hdev;

	hdev->stat.byte_rx += len;
	bt->rx_skb = h4_recv_skb(hdev, NULL, NULL, bt->rx_skb, data, len,
				 btmtkconsys_pkts,
				 ARRAY_SIZE(btmtkconsys_pkts));
	if (!IS_ERR(bt->rx_skb))
		return;

	hdev->stat.err_rx++;
	if (!bt->rx_complained)
		bt_dev_err(hdev, "cannot make sense of received data (%ld)",
			   PTR_ERR(bt->rx_skb));
	bt->rx_complained = true;
	bt->rx_skb = NULL;
}

static void btmtkconsys_tx_ready(void *priv)
{
	struct btmtkconsys *bt = priv;

	schedule_work(&bt->tx_work);
}

/*
 * Have the core close and open the device. Not while it is being opened: that
 * fails by itself, and the core would try again for ever.
 */
static void btmtkconsys_reset(struct hci_dev *hdev)
{
	if (test_bit(HCI_UP, &hdev->flags))
		hci_reset_dev(hdev);
}

static void btmtkconsys_failed(void *priv)
{
	struct btmtkconsys *bt = priv;

	btmtkconsys_reset(bt->hdev);
}

static const struct mtk_consys_ops btmtkconsys_ops = {
	.failed = btmtkconsys_failed,
	.bt_recv = btmtkconsys_recv,
	.bt_tx_ready = btmtkconsys_tx_ready,
};

static void btmtkconsys_tx_work(struct work_struct *work)
{
	struct btmtkconsys *bt = container_of(work, struct btmtkconsys,
					      tx_work);
	struct hci_dev_stats *stat = &bt->hdev->stat;
	struct sk_buff *skb;
	int ret;

	while ((skb = skb_dequeue(&bt->txq))) {
		ret = mtk_consys_bt_send(bt->cs, skb->data, skb->len);
		if (ret == -EAGAIN) {
			/* btmtkconsys_tx_ready() continues from here. */
			skb_queue_head(&bt->txq, skb);
			return;
		}
		if (ret)
			stat->err_tx++;
		else
			stat->byte_tx += skb->len;
		kfree_skb(skb);
	}
}

static int btmtkconsys_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	struct btmtkconsys *bt = hci_get_priv(hdev);

	switch (hci_skb_pkt_type(skb)) {
	case HCI_COMMAND_PKT:
		hdev->stat.cmd_tx++;
		break;
	case HCI_ACLDATA_PKT:
		hdev->stat.acl_tx++;
		break;
	case HCI_SCODATA_PKT:
		hdev->stat.sco_tx++;
		break;
	}

	*(u8 *)skb_push(skb, 1) = hci_skb_pkt_type(skb);
	skb_queue_tail(&bt->txq, skb);
	schedule_work(&bt->tx_work);
	return 0;
}

static int btmtkconsys_flush(struct hci_dev *hdev)
{
	struct btmtkconsys *bt = hci_get_priv(hdev);

	skb_queue_purge(&bt->txq);
	return 0;
}

/* Only with Bluetooth off, when no more data and no more calls come */
static void btmtkconsys_drop_all(struct btmtkconsys *bt)
{
	cancel_work_sync(&bt->tx_work);
	skb_queue_purge(&bt->txq);
	kfree_skb(bt->rx_skb);
	bt->rx_skb = NULL;
}

static int btmtkconsys_open(struct hci_dev *hdev)
{
	struct btmtkconsys *bt = hci_get_priv(hdev);
	int ret;

	bt->rx_complained = false;
	ret = mtk_consys_func_on(bt->cs, MTK_CONSYS_BT, &btmtkconsys_ops, bt);
	if (ret) {
		bt_dev_err(hdev, "cannot switch Bluetooth on (%d)", ret);
		btmtkconsys_drop_all(bt);
	}
	return ret;
}

static int btmtkconsys_close(struct hci_dev *hdev)
{
	struct btmtkconsys *bt = hci_get_priv(hdev);

	mtk_consys_func_off(bt->cs, MTK_CONSYS_BT);
	btmtkconsys_drop_all(bt);
	return 0;
}

/*
 * Runs on every opening, as the chip forgets its address. Once there is one,
 * writing it is an ordinary step that may fail: the core would otherwise take
 * the controller for one without an address again, and never retry.
 */
static int btmtkconsys_setup(struct hci_dev *hdev)
{
	if (!bacmp(&hdev->public_addr, BDADDR_ANY))
		return 0;

	hci_clear_quirk(hdev, HCI_QUIRK_INVALID_BDADDR);
	return btmtk_set_bdaddr(hdev, &hdev->public_addr);
}

static int btmtkconsys_probe(struct auxiliary_device *adev,
			     const struct auxiliary_device_id *id)
{
	struct btmtkconsys *bt;
	struct hci_dev *hdev;
	int ret;

	hdev = hci_alloc_dev_priv(sizeof(*bt));
	if (!hdev)
		return -ENOMEM;

	bt = hci_get_priv(hdev);
	bt->hdev = hdev;
	bt->cs = mtk_consys_from_aux(adev);
	INIT_WORK(&bt->tx_work, btmtkconsys_tx_work);
	skb_queue_head_init(&bt->txq);

	hdev->bus = HCI_UART;
	hdev->manufacturer = 70;
	hdev->open = btmtkconsys_open;
	hdev->close = btmtkconsys_close;
	hdev->flush = btmtkconsys_flush;
	hdev->send = btmtkconsys_send;
	hdev->reset = btmtkconsys_reset;
	hdev->setup = btmtkconsys_setup;
	hdev->set_bdaddr = btmtk_set_bdaddr;
	SET_HCIDEV_DEV(hdev, &adev->dev);

	/* All these chips have the same address, and forget one set earlier. */
	hci_set_quirk(hdev, HCI_QUIRK_INVALID_BDADDR);
	hci_set_quirk(hdev, HCI_QUIRK_NON_PERSISTENT_SETUP);

	ret = hci_register_dev(hdev);
	if (ret < 0) {
		hci_free_dev(hdev);
		return dev_err_probe(&adev->dev, ret,
				     "cannot register the controller\n");
	}
	auxiliary_set_drvdata(adev, bt);
	return 0;
}

static void btmtkconsys_remove(struct auxiliary_device *adev)
{
	struct btmtkconsys *bt = auxiliary_get_drvdata(adev);
	struct hci_dev *hdev = bt->hdev;

	hci_unregister_dev(hdev);
	hci_free_dev(hdev);
}

static const struct auxiliary_device_id btmtkconsys_ids[] = {
	{ .name = "mtk_consys.bt" },
	{}
};
MODULE_DEVICE_TABLE(auxiliary, btmtkconsys_ids);

static struct auxiliary_driver btmtkconsys_driver = {
	.probe = btmtkconsys_probe,
	.remove = btmtkconsys_remove,
	.id_table = btmtkconsys_ids,
};
module_auxiliary_driver(btmtkconsys_driver);

MODULE_DESCRIPTION("MediaTek MT6768 built-in Bluetooth");
MODULE_LICENSE("GPL");
