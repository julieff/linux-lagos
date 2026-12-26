/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __BTMTKCONSYS_H
#define __BTMTKCONSYS_H

#include <linux/skbuff.h>
#include <linux/unaligned.h>

#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci.h>

/*
 * The controller claims Connectionless Slave Broadcast and Synchronization
 * Train, but rejects the commands that belong to them. Clear both bits in the
 * answer to Read Local Extended Features.
 */
static inline void btmtkconsys_fix_event(struct sk_buff *skb)
{
	const size_t cc = HCI_EVENT_HDR_SIZE;
	const size_t rp = cc + sizeof(struct hci_ev_cmd_complete);
	struct hci_rp_read_local_ext_features *features;

	if (skb->len < rp + sizeof(*features) ||
	    skb->data[0] != HCI_EV_CMD_COMPLETE ||
	    get_unaligned_le16(skb->data + cc + 1) !=
	    HCI_OP_READ_LOCAL_EXT_FEATURES)
		return;

	features = (void *)(skb->data + rp);
	if (!features->status && features->page == 2)
		features->features[0] &= ~0x05;
}

#endif
