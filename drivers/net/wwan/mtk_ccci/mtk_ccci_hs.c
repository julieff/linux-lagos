// SPDX-License-Identifier: GPL-2.0-only
/*
 * The handshake: the modem lists what it knows about, the driver answers with
 * what it has, and the modem says that it is ready. Touches no hardware.
 */

#include <linux/array_size.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include <linux/wordpart.h>

#include "mtk_ccci_hs.h"
#include "mtk_ccci_layout.h"
#include "mtk_ccci_ring.h"

#define FEATURES		64

/* A feature's byte: the low half says how much it is wanted, the high half is
 * its version. The driver knows version 0 of each.
 */
#define SUPPORT_NO		1
#define SUPPORT_REQUIRED	2
#define SUPPORT_OPTIONAL	3
#define SUPPORT_OR_OLDER	4

/* An entry of the list: the feature, its byte, two bytes of zero, length, data */
#define ENTRY_LEN		8
#define ENTRY_DATA_MAX		16

#define ATTR_PHONE		BIT(1)	/* and not a development board */
#define CCCI_SEQ_CHECK		BIT(0)
#define CCCI_STATUS_POLL	BIT(1)
#define DBG_REPORT_SIZE		SZ_64K
/* What Motorola lets the modem use: GSM, WCDMA, and LTE of both kinds */
#define RADIO_GSM		BIT(0)
#define RADIO_WCDMA		BIT(3)
#define RADIO_LTE_TDD		BIT(4)
#define RADIO_LTE_FDD		BIT(5)
#define DATA_MTU		3568

/* The message */
#define CHANNEL_CONTROL_TX	1
#define QUERY_ID		0x5555FFFF
#define QUERY_MARKER		0x43434349
#define QUERY_FEATURES		20
#define QUERY_KIND		84
#define QUERY_KIND_TWO_AREAS	2	/* uncached and cached shared memory */
#define QUERY_TAIL		(MTK_CCCI_QUERY_LEN - 4)

/*
 * Returns the length of the data for a feature, or -1 if we do not have it.
 * The numbers are those of MediaTek's MD_CCCI_RUNTIME_FEATURE_ID. Features with
 * nothing but zeros say that a known default applies.
 */
static int feature_data(int id, const struct mtk_ccci_hs_info *info, __le32 *data)
{
	switch (id) {
	case 0:		/* boot information: channel, mode, attributes */
		data[2] = cpu_to_le32(ATTR_PHONE);
		return 16;
	case 1:		/* where to leave a crash report */
		data[0] = cpu_to_le32(info->nc_addr);
		data[1] = cpu_to_le32(DBG_REPORT_SIZE);
		return 8;
	case 2:		/* the rings */
		data[0] = cpu_to_le32(info->nc_addr + MTK_CCCI_NC_RINGS);
		data[1] = cpu_to_le32(MTK_CCCI_NC_RINGS_SIZE);
		return 8;
	case 5:		/* moved DMA addresses: none */
	case 6:		/* no crystal for 32 kHz: the default */
	case 8:		/* clock shared with GPS: the default */
	case 12:	/* CDMA2000: no */
	case 19:	/* how a crash after a power loss is told apart */
		return 16;
	case 7:		/* a random number */
		data[0] = cpu_to_le32(info->random);
		return 16;
	case 9:		/* network operator: none in particular; radio */
		data[1] = cpu_to_le32(RADIO_GSM | RADIO_WCDMA | RADIO_LTE_TDD | RADIO_LTE_FDD);
		return 16;
	case 10:	/* how messages are checked */
		data[0] = cpu_to_le32(CCCI_SEQ_CHECK | CCCI_STATUS_POLL);
		return 16;
	case 11:	/* the time, UTC */
		data[0] = cpu_to_le32(lower_32_bits(info->seconds));
		data[1] = cpu_to_le32(upper_32_bits(info->seconds));
		return 16;
	/* 15, buffers for logs: the modem insists on a program that reads them. */
	case 16:	/* memory for logs, LTE with Wi-Fi, connectivity: none */
	case 25:
	case 30:
		return 8;
	case 17:	/* direct tethering */
		data[0] = cpu_to_le32(info->nc_addr + MTK_CCCI_NC_NETD);
		data[1] = cpu_to_le32(SZ_4K);
		return 8;
	case 18:	/* and the same over USB */
		data[0] = cpu_to_le32(info->nc_addr + MTK_CCCI_NC_USB);
		data[1] = cpu_to_le32(SZ_4K);
		return 8;
	case 20:	/* the longest data packet */
		data[0] = cpu_to_le32(DATA_MTU);
		return 4;
	case 26:	/* sound of calls */
		data[0] = cpu_to_le32(info->nc_addr + MTK_CCCI_NC_AUDIO);
		data[1] = cpu_to_le32(MTK_CCCI_NC_AUDIO_SIZE);
		return 8;
	case 27:	/* the longer form of our message */
		return 0;
	case 28:	/* the rings for after a crash */
		data[0] = cpu_to_le32(info->nc_addr + MTK_CCCI_NC_EXP_RINGS);
		data[1] = cpu_to_le32(MTK_CCCI_NC_EXP_RINGS_SIZE);
		return 8;
	case 34:	/* compression of sent data: data, table */
		if (!info->udc_data_size || !info->udc_table_size)
			return -1;
		data[0] = cpu_to_le32(info->nc_addr + info->udc_data);
		data[1] = cpu_to_le32(info->udc_data_size);
		data[2] = cpu_to_le32(info->c_addr + info->c_size - info->udc_table_size);
		data[3] = cpu_to_le32(info->udc_table_size);
		return 16;
	default:
		return -1;
	}
}

/*
 * Write our answer to each feature of handshake 1 into @list. Returns its
 * length, or -EOPNOTSUPP if the modem requires something that we do not have.
 */
int mtk_ccci_hs_answer(const void *hs1, const struct mtk_ccci_hs_info *info,
		       void *list, size_t size)
{
	const u8 *wanted = hs1 + QUERY_FEATURES;
	__le32 data[ENTRY_DATA_MAX / 4];
	size_t off = 0;
	int id, len;
	u8 support;

	for (id = 0; id < FEATURES; id++) {
		memset(data, 0, sizeof(data));
		len = feature_data(id, info, data);
		support = wanted[id];
		switch (wanted[id] & 0xf) {
		case SUPPORT_REQUIRED:
			if (len < 0 || wanted[id] >> 4)
				return -EOPNOTSUPP;
			break;
		case SUPPORT_OPTIONAL:
			support = len >= 0 && !(wanted[id] >> 4) ? SUPPORT_REQUIRED : SUPPORT_NO;
			break;
		case SUPPORT_OR_OLDER:
			support = len >= 0 ? SUPPORT_REQUIRED : SUPPORT_NO;
			break;
		}
		if (support != SUPPORT_REQUIRED)
			len = 0;

		if (off + ENTRY_LEN + len > size)
			return -ENOSPC;
		put_unaligned_le32(id | support << 8, list + off);
		put_unaligned_le32(len, list + off + 4);
		memcpy(list + off + ENTRY_LEN, data, len);
		off += ENTRY_LEN + len;
	}
	return off;
}

/* The message that tells the modem where the list is. */
void mtk_ccci_hs_query(const struct mtk_ccci_hs_info *info, void *msg)
{
	const u32 kind[] = {
		QUERY_KIND_TWO_AREAS,
		info->nc_addr + MTK_CCCI_NC_RUNTIME, MTK_CCCI_RUNTIME_SIZE,
		info->nc_addr + MTK_CCCI_NC_RUNTIME + MTK_CCCI_RUNTIME_SIZE,
		MTK_CCCI_RUNTIME_SIZE,
		info->nc_addr, info->nc_size,
		info->c_addr, info->c_size,
	};
	struct mtk_ccci_hdr *hdr = msg;
	int i;

	memset(msg, 0, MTK_CCCI_QUERY_LEN);
	hdr->len = cpu_to_le32(MTK_CCCI_QUERY_LEN);
	hdr->channel = cpu_to_le16(CHANNEL_CONTROL_TX);
	hdr->extra = cpu_to_le32(QUERY_ID);
	put_unaligned_le32(QUERY_MARKER, msg + MTK_CCCI_HDR_LEN);
	/* What we want to know from the modem: nothing. MediaTek's driver marks
	 * feature 1 like this to say that the sizes cover all shared memory.
	 */
	*(u8 *)(msg + QUERY_FEATURES + 1) = 1 << 4;
	for (i = 0; i < ARRAY_SIZE(kind); i++)
		put_unaligned_le32(kind[i], msg + QUERY_KIND + 4 * i);
	put_unaligned_le32(QUERY_MARKER, msg + QUERY_TAIL);
}

/* The modem has started completely. */
bool mtk_ccci_is_hs2(const void *msg, size_t len)
{
	const struct mtk_ccci_hdr *hdr = msg;

	return len >= MTK_CCCI_HDR_LEN && !hdr->len && !hdr->channel &&
	       hdr->extra != cpu_to_le32(QUERY_ID);
}
