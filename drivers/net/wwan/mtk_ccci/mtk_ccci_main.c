// SPDX-License-Identifier: GPL-2.0-only
/* Driver for the modem built into MediaTek's MT6768. */

#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/random.h>
#include <linux/reboot.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/suspend.h>
#include <linux/unaligned.h>

#include "mtk_ccci.h"
#include "mtk_ccci_hs.h"

static unsigned int last_step = STEP_ANSWER;
module_param(last_step, uint, 0600);
MODULE_PARM_DESC(last_step, "Stop a start after this step, 1 to 7 (default: 7, all)");

static unsigned int hs1_timeout_ms = 5000;	/* it takes about 70 */
module_param(hs1_timeout_ms, uint, 0600);
MODULE_PARM_DESC(hs1_timeout_ms, "How long the modem may take to send its first message");

/* A crash report: a version, then the file name and line of a failed check */
#define REPORT_MAGIC		0xab00
#define REPORT_FILE		0x70
#define REPORT_FILE_LEN		128
#define REPORT_LINE		0x170

#define CRASH_REPORT_MS		500

static const char * const state_names[MTK_CCCI_STATES] = {
	[MTK_CCCI_OFF] = "off",
	[MTK_CCCI_STARTING] = "starting",
	[MTK_CCCI_HANDSHAKE1] = "handshake1",
	[MTK_CCCI_READY] = "ready",
	[MTK_CCCI_PARTIAL] = "partial",
	[MTK_CCCI_FAILED] = "failed",
};

static enum mtk_ccci_state get_state(struct mtk_ccci *cc)
{
	guard(spinlock_irqsave)(&cc->irq_lock);
	return cc->state;
}

static void set_state(struct mtk_ccci *cc, enum mtk_ccci_state state)
{
	scoped_guard(spinlock_irqsave, &cc->irq_lock)
		cc->state = state;
	wake_up_interruptible(&cc->wait);
}

static void stop_modem(struct mtk_ccci *cc, enum mtk_ccci_state state)
{
	/* First the state, so that a message on the way is not taken for new. */
	set_state(cc, state);
	mtk_ccci_at_stop(cc);
	mtk_ccci_net_stop(cc);
	mtk_ccci_power_off(cc);
}

/* A number that the bootloader has left, or @other */
static u32 tag_word(struct mtk_ccci *cc, const char *name, unsigned int index, u32 other)
{
	const void *data;
	size_t len;

	if (mtk_ccci_tag_get(&cc->tags, name, 4 * index + 4, &data, &len))
		return other;
	return get_unaligned_le32(data + 4 * index);
}

static int answer_modem(struct mtk_ccci *cc)
{
	struct mtk_ccci_hs_info info = {
		.nc_addr = mtk_ccci_nc_modem_addr(cc->area[MTK_CCCI_NC].phys, 0),
		.nc_size = cc->area[MTK_CCCI_NC].size,
		/* The bootloader has decided where the modem sees the cached area. */
		.c_addr = MTK_CCCI_MODEM_SHARED +
			  tag_word(cc, "md1_smem_cahce_offset", 0, SZ_128M),
		.c_size = cc->area[MTK_CCCI_C].size,
		.udc_data = MTK_CCCI_NC_DFD + tag_word(cc, "smem_dfd_size", 0, 0),
		.udc_data_size = tag_word(cc, "udc_layout", 0, 0),
		.udc_table_size = tag_word(cc, "udc_layout", 1, 0),
		.random = get_random_u32(),
		.seconds = ktime_get_real_seconds(),
	};
	u32 msg[MTK_CCCI_QUERY_LEN / 4];
	int ret;

	if (info.udc_data > info.nc_size || info.udc_data_size > info.nc_size - info.udc_data ||
	    info.udc_table_size > info.c_size) {
		dev_err(cc->dev, "the bootloader's sizes do not fit\n");
		return -EINVAL;
	}
	dev_dbg(cc->dev, "cached 0x%x+0x%x, udc 0x%x+0x%x, table 0x%x\n", info.c_addr,
		info.c_size, info.udc_data, info.udc_data_size, info.udc_table_size);
	ret = mtk_ccci_hs_answer(cc->hs1, &info,
				 cc->area[MTK_CCCI_NC].virt + MTK_CCCI_NC_RUNTIME,
				 MTK_CCCI_RUNTIME_SIZE);
	if (ret < 0)
		return ret;
	mtk_ccci_hs_query(&info, msg);
	/* The list has to be in memory before the modem hears of it. */
	wmb();
	cc->answered = ktime_get();
	mtk_ccci_ccif_send_query(cc, msg, sizeof(msg));
	return 0;
}

/* The report of a failed check has the name of a source file and a line. */
static void show_crash(struct mtk_ccci *cc)
{
	const void *report = cc->area[MTK_CCCI_NC].virt + MTK_CCCI_NC_DBG;
	char file[REPORT_FILE_LEN];

	if (get_unaligned_le32(report) >> 16 != REPORT_MAGIC) {
		dev_err(cc->dev, "the modem has crashed, without a report\n");
		return;
	}
	memcpy(file, report + REPORT_FILE, sizeof(file));
	dev_err(cc->dev, "the modem has crashed: %*pE:%u\n",
		(int)strnlen(file, sizeof(file)), file, get_unaligned_le32(report + REPORT_LINE));
}

static void trace_message(struct mtk_ccci *cc, const struct mtk_ccci_hdr *hdr, size_t len)
{
	u16 channel = le16_to_cpu(hdr->channel);
	struct mtk_ccci_trace *trace;

	guard(spinlock_irqsave)(&cc->irq_lock);
	if (channel < MTK_CCCI_MSG_CHANNELS)
		cc->msgs[channel]++;
	else
		cc->rejected++;
	if (cc->traces >= MTK_CCCI_TRACES)
		return;
	trace = &cc->trace[cc->traces++];
	trace->channel = channel;
	trace->seq = le16_to_cpu(hdr->seq);
	trace->len = len;
	trace->kind = 0;
	trace->ms = ktime_ms_delta(ktime_get(), cc->answered);
	if (channel == CH_CONTROL_RX || channel == CH_SYSTEM_RX)
		trace->kind = le32_to_cpu(hdr->len);
	else if ((channel == CH_FILES_RX || channel == CH_RPC_RX) && len >= sizeof(*hdr) + 4)
		trace->kind = get_unaligned_le32(hdr + 1);
}

/* The modem names what it asks for: no more than board wiring. */
static void answer_rpc(struct mtk_ccci *cc, const void *msg, size_t len)
{
	int ret, size, tries;
	u8 reply[128];

	if (len > sizeof(struct mtk_ccci_hdr) + 12 &&
	    get_unaligned_le32(msg + sizeof(struct mtk_ccci_hdr)) == MTK_CCCI_RPC_PROPERTY)
		dev_dbg(cc->dev, "property %*pE\n", (int)min(len - 28, 64), msg + 28);
	size = mtk_ccci_rpc_answer(&cc->board, msg, len, reply, sizeof(reply));
	ret = size;
	for (tries = 0; size > 0 && tries < 100; tries++) {
		ret = mtk_ccci_send(cc, CH_RPC_TX, reply, size);
		if (ret != -EAGAIN)
			break;
		usleep_range(500, 1000);
	}
	if (ret < 0)
		dev_err_ratelimited(cc->dev, "cannot answer a question of the modem: %d\n", ret);
}

/* A message from a ring, in the order of arrival. The length is at least that
 * of a header.
 */
void mtk_ccci_receive(struct mtk_ccci *cc, const void *msg, size_t len)
{
	const struct mtk_ccci_hdr *hdr = msg;

	trace_message(cc, msg, len);
	if (le16_to_cpu(hdr->channel) == CH_RPC_RX) {
		answer_rpc(cc, msg, len);
		return;
	}
	if (le16_to_cpu(hdr->channel) == CH_AT_RX) {
		mtk_ccci_at_receive(cc, msg, len);
		return;
	}
	if (le16_to_cpu(hdr->channel) == CH_FILES_RX) {
		mtk_ccci_files_receive(cc, msg, len);
		return;
	}
	if (!mtk_ccci_is_hs2(msg, len))
		return;
	/* Until now the modem had the highest core voltage. */
	mtk_ccci_power_settle(cc);
	scoped_guard(spinlock_irqsave, &cc->irq_lock)
		if (cc->state == MTK_CCCI_HANDSHAKE1)
			cc->state = MTK_CCCI_READY;
	mtk_ccci_at_start(cc);
	mtk_ccci_net_start(cc);
}

/* The modem has crashed. Switch it off; whoever wants it back starts it again. */
static void crash_work(struct work_struct *work)
{
	struct mtk_ccci *cc = container_of(work, struct mtk_ccci, crash_work);

	/* It needs a moment to write its report. */
	msleep(CRASH_REPORT_MS);
	guard(mutex)(&cc->lock);
	if (get_state(cc) != MTK_CCCI_FAILED || !cc->on)
		return;
	show_crash(cc);
	stop_modem(cc, MTK_CCCI_FAILED);
}

/* A new kernel would find the modem running in memory that it thinks is free. */
static int reboot_event(struct notifier_block *nb, unsigned long action, void *data)
{
	struct mtk_ccci *cc = container_of(nb, struct mtk_ccci, reboot_nb);

	WRITE_ONCE(cc->going_down, true);
	mtk_ccci_stop(cc);
	return NOTIFY_DONE;
}

static int start_modem(struct mtk_ccci *cc, enum mtk_ccci_step last)
{
	ktime_t begin = ktime_get();
	int ret;

	if (READ_ONCE(cc->going_down))
		return -ESHUTDOWN;
	if (cc->on && get_state(cc) != MTK_CCCI_FAILED)
		return -EBUSY;
	mtk_ccci_at_stop(cc);
	mtk_ccci_net_stop(cc);
	mtk_ccci_power_off(cc);
	if (cc->domain_on)
		return -EIO;

	memset(cc->boot_status, 0, sizeof(cc->boot_status));
	cc->rchnum = 0;
	scoped_guard(spinlock_irqsave, &cc->irq_lock) {
		memset(cc->irqs, 0, sizeof(cc->irqs));
		memset(cc->hs1, 0, sizeof(cc->hs1));
		memset(cc->msgs, 0, sizeof(cc->msgs));
		cc->traces = 0;
		cc->rejected = 0;
		cc->wdt_count = 0;
		reinit_completion(&cc->started);
		cc->state = MTK_CCCI_STARTING;
	}

	ret = mtk_ccci_power_on(cc, last);
	if (ret) {
		set_state(cc, MTK_CCCI_FAILED);
		return ret;
	}
	if (last < STEP_BOOT) {
		set_state(cc, MTK_CCCI_PARTIAL);
		return 0;
	}

	if (!wait_for_completion_timeout(&cc->started, msecs_to_jiffies(hs1_timeout_ms)))
		ret = -ETIMEDOUT;
	else if (get_state(cc) == MTK_CCCI_FAILED)
		ret = -EIO;
	cc->start_ms = ktime_ms_delta(ktime_get(), begin);
	cc->boot_status[0] = readl(cc->boot);
	cc->boot_status[1] = readl(cc->boot + 4);
	cc->rchnum = mtk_ccci_ccif_pending(cc);
	if (ret) {
		dev_err(cc->dev, "the modem does not start: %d, status 0x%08x 0x%08x\n", ret,
			cc->boot_status[0], cc->boot_status[1]);
		stop_modem(cc, MTK_CCCI_FAILED);
		return ret;
	}
	dev_info(cc->dev, "the modem runs, after %u ms\n", cc->start_ms);
	if (last < STEP_ANSWER) {
		mtk_ccci_power_settle(cc);
		return 0;
	}

	cc->step = STEP_ANSWER;
	ret = answer_modem(cc);
	if (ret) {
		dev_err(cc->dev, "cannot answer the modem: %d\n", ret);
		stop_modem(cc, MTK_CCCI_FAILED);
	}
	return ret;
}

/* The program that answers for files has come or gone. */
int mtk_ccci_start(struct mtk_ccci *cc)
{
	int ret;

	flush_work(&cc->crash_work);
	ret = mutex_lock_interruptible(&cc->lock);
	if (ret)
		return ret;
	ret = start_modem(cc, STEP_ANSWER);
	mutex_unlock(&cc->lock);
	return ret;
}

void mtk_ccci_stop(struct mtk_ccci *cc)
{
	/* After a crash, let the modem write its report first. */
	flush_work(&cc->crash_work);
	guard(mutex)(&cc->lock);
	stop_modem(cc, MTK_CCCI_OFF);
}

static int power_show(struct seq_file *s, void *unused)
{
	seq_printf(s, "%s\n", state_names[get_state(s->private)]);
	return 0;
}

static int power_open(struct inode *inode, struct file *file)
{
	return single_open(file, power_show, inode->i_private);
}

static ssize_t power_write(struct file *file, const char __user *buf, size_t len, loff_t *pos)
{
	struct mtk_ccci *cc = ((struct seq_file *)file->private_data)->private;
	bool on;
	int ret;

	ret = kstrtobool_from_user(buf, len, &on);
	if (ret)
		return ret;
	flush_work(&cc->crash_work);
	ret = mutex_lock_interruptible(&cc->lock);
	if (ret)
		return ret;
	if (on)
		ret = start_modem(cc, clamp_t(unsigned int, last_step, STEP_MAILBOX,
					      STEP_ANSWER));
	else
		stop_modem(cc, MTK_CCCI_OFF);
	mutex_unlock(&cc->lock);
	return ret ?: len;
}

static const struct file_operations power_fops = {
	.owner = THIS_MODULE,
	.open = power_open,
	.read = seq_read,
	.write = power_write,
	.llseek = seq_lseek,
	.release = single_release,
};

static int status_show(struct seq_file *s, void *unused)
{
	struct mtk_ccci *cc = s->private;
	int i;

	seq_printf(s, "state: %s\n", state_names[get_state(cc)]);
	seq_printf(s, "last step: %d\n", cc->step);
	seq_printf(s, "start time: %u ms\n", cc->start_ms);
	seq_printf(s, "boot status: 0x%08x 0x%08x\n", cc->boot_status[0], cc->boot_status[1]);
	seq_printf(s, "pending channels: 0x%08x\n", cc->rchnum);
	mtk_ccci_net_show(cc, s);
	guard(spinlock_irqsave)(&cc->irq_lock);
	for (i = 0; i < MTK_CCCI_CHANNELS; i++)
		if (cc->irqs[i])
			seq_printf(s, "channel %d: %u\n", i, cc->irqs[i]);
	seq_printf(s, "rejected messages: %u\n", cc->rejected);
	seq_printf(s, "watchdog: %u\n", cc->wdt_count);
	/* One byte each: the low half is the support mask, the high one the version. */
	seq_printf(s, "features: %*phN\n", 64, cc->hs1 + 20);
	seq_printf(s, "damaged queues: 0x%lx\n", cc->broken);
	for (i = 0; i < MTK_CCCI_MSG_CHANNELS; i++)
		if (cc->msgs[i])
			seq_printf(s, "messages on %d: %u\n", i, cc->msgs[i]);
	for (i = 0; i < cc->traces; i++)
		seq_printf(s, "message: %u ms channel %u seq 0x%04x length %u kind 0x%x\n",
			   cc->trace[i].ms, cc->trace[i].channel, cc->trace[i].seq,
			   cc->trace[i].len, cc->trace[i].kind);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(status);

/* What the modem's firmware image says about itself, in the tag "md1_chk" */
struct md_check_header {
	char magic[12];
	__le32 version;
	__le32 product;
	__le32 image_type;
	char platform[16];
	char build_time[64];
	char build_ver[64];
	u8 system_id;
	u8 attributes;
	u8 reserved[2];
	__le32 mem_size;
	__le32 image_size;
	__le32 reserved_info;
	__le32 size;
} __packed;

struct smem_layout {
	__le64 base;
	__le32 nc_offset;
	__le32 nc_size;
} __packed;

struct cache_info {
	__le64 base;
	__le32 modem_offset;
	__le32 size;
	__le32 count;
} __packed;

/* The strings come from outside: stop at their end, escape what is not text. */
static void show_string(struct seq_file *s, const char *key, const char *str, size_t size)
{
	seq_printf(s, "%s: %*pE\n", key, (int)strnlen(str, size), str);
}

static void show_values(struct seq_file *s, const struct mtk_ccci_tags *tags)
{
	const struct md_check_header *hdr;
	const struct smem_layout *smem;
	const struct cache_info *cache;
	const void *data;
	size_t len;

	if (!mtk_ccci_tag_get(tags, "hdr_count", sizeof(u32), &data, &len))
		seq_printf(s, "hdr_count: %u\n", get_unaligned_le32(data));

	if (!mtk_ccci_tag_get(tags, "md1_chk", sizeof(*hdr), &data, &len)) {
		hdr = data;
		if (memcmp(hdr->magic, "CHECK_HEADER", sizeof(hdr->magic))) {
			seq_puts(s, "md1_chk: not an image header\n");
		} else {
			seq_printf(s, "header version: %u\n", le32_to_cpu(hdr->version));
			show_string(s, "platform", hdr->platform, sizeof(hdr->platform));
			show_string(s, "build_time", hdr->build_time, sizeof(hdr->build_time));
			show_string(s, "build_ver", hdr->build_ver, sizeof(hdr->build_ver));
			seq_printf(s, "mem_size: 0x%x\n", le32_to_cpu(hdr->mem_size));
			seq_printf(s, "image_size: 0x%x\n", le32_to_cpu(hdr->image_size));
		}
	}

	if (!mtk_ccci_tag_get(tags, "smem_layout", sizeof(*smem), &data, &len)) {
		smem = data;
		seq_printf(s, "smem_layout: 0x%llx+0x%x size 0x%x\n", le64_to_cpu(smem->base),
			   le32_to_cpu(smem->nc_offset), le32_to_cpu(smem->nc_size));
	}

	if (!mtk_ccci_tag_get(tags, "md1_bank4_cache_info", sizeof(*cache), &data, &len)) {
		cache = data;
		seq_printf(s, "cache_info: 0x%llx modem offset 0x%x size 0x%x count %u\n",
			   le64_to_cpu(cache->base), le32_to_cpu(cache->modem_offset),
			   le32_to_cpu(cache->size), le32_to_cpu(cache->count));
	}
}

static int layout_show(struct seq_file *s, void *unused)
{
	static const char * const names[MTK_CCCI_AREAS] = {
		[MTK_CCCI_TAGS] = "tags",
		[MTK_CCCI_IMAGE] = "image",
		[MTK_CCCI_NC] = "nc",
		[MTK_CCCI_C] = "c",
	};
	struct mtk_ccci *cc = s->private;
	const char *name;
	size_t len;
	int i;

	for (i = 0; i < MTK_CCCI_AREAS; i++)
		seq_printf(s, "area %s: %pa+0x%zx\n", names[i], &cc->area[i].phys,
			   cc->area[i].size);
	seq_printf(s, "nc modem address: 0x%08x\n",
		   mtk_ccci_nc_modem_addr(cc->area[MTK_CCCI_NC].phys, 0));
	seq_printf(s, "tag format: %d\ntag count: %d\n", cc->tags.version, cc->tags.count);
	for (i = 0; (name = mtk_ccci_tag_name(&cc->tags, i, &len)); i++)
		seq_printf(s, "tag %s: %zu bytes\n", name, len);
	show_values(s, &cc->tags);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(layout);

/* What the modem has left where it reports a crash. For the start of the
 * uncached area this is all that it writes there itself.
 */
static int report_show(struct seq_file *s, void *unused)
{
	struct mtk_ccci *cc = s->private;

	seq_hex_dump(s, "", DUMP_PREFIX_OFFSET, 16, 4, cc->area[MTK_CCCI_NC].virt,
		     MTK_CCCI_NC_DBG + MTK_CCCI_NC_DBG_SIZE, true);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(report);

static int crash_set(void *data, u64 val)
{
	return mtk_ccci_ccif_crash(data, val == 2);
}
DEFINE_DEBUGFS_ATTRIBUTE(crash_fops, NULL, crash_set, "%llu\n");

/* The modem drives these pins, so they are only read here, never requested. */
static void read_board(struct mtk_ccci *cc)
{
	static const char * const groups[] = { "fdd-band-gpios", "sim1-gpios", "sim2-gpios" };
	struct device_node *np = cc->dev->of_node;
	struct of_phandle_args args;
	int i;

	for (i = 0; i < MTK_CCCI_PINS; i++) {
		cc->board.pins[i] = -1;
		if (of_parse_phandle_with_args(np, groups[i / 4], "#gpio-cells", i % 4, &args))
			continue;
		if (args.args_count)
			cc->board.pins[i] = args.args[0];
		of_node_put(args.np);
	}
	cc->board.adc = -1;
	if (!of_parse_phandle_with_args(np, "io-channels", "#io-channel-cells", 0, &args)) {
		if (args.args_count)
			cc->board.adc = args.args[0];
		of_node_put(args.np);
	}
}

static int mtk_ccci_probe(struct platform_device *pdev)
{
	struct mtk_ccci *cc;
	int ret;

	cc = devm_kzalloc(&pdev->dev, sizeof(*cc), GFP_KERNEL);
	if (!cc)
		return -ENOMEM;
	cc->dev = &pdev->dev;
	mutex_init(&cc->lock);
	spin_lock_init(&cc->irq_lock);
	init_completion(&cc->started);
	init_waitqueue_head(&cc->wait);
	mutex_init(&cc->at_lock);
	INIT_WORK(&cc->crash_work, crash_work);
	platform_set_drvdata(pdev, cc);
	read_board(cc);

	ret = mtk_ccci_shm_init(cc);
	if (ret)
		return ret;
	ret = mtk_ccci_power_init(cc);
	if (ret)
		return ret;
	ret = mtk_ccci_ccif_init(cc);
	if (ret)
		return ret;
	ret = mtk_ccci_net_init(cc);
	if (ret)
		return ret;

	cc->reboot_nb.notifier_call = reboot_event;
	ret = devm_register_reboot_notifier(cc->dev, &cc->reboot_nb);
	if (ret)
		return ret;
	ret = devm_device_init_wakeup(cc->dev);
	if (ret)
		return ret;
	ret = mtk_ccci_files_init(cc);
	if (ret)
		return dev_err_probe(cc->dev, ret, "cannot make the file device\n");

	cc->debugfs = debugfs_create_dir("mtk_ccci", NULL);
	debugfs_create_file("layout", 0400, cc->debugfs, cc, &layout_fops);
	debugfs_create_file("power", 0600, cc->debugfs, cc, &power_fops);
	debugfs_create_file("crash", 0200, cc->debugfs, cc, &crash_fops);
	debugfs_create_file("report", 0400, cc->debugfs, cc, &report_fops);
	debugfs_create_file("status", 0400, cc->debugfs, cc, &status_fops);
	return 0;
}

static void mtk_ccci_remove(struct platform_device *pdev)
{
	struct mtk_ccci *cc = platform_get_drvdata(pdev);

	mtk_ccci_files_exit(cc);
	debugfs_remove_recursive(cc->debugfs);
	mtk_ccci_stop(cc);
	cancel_work_sync(&cc->crash_work);
}

/* How long the phone stays awake for a message, so that a program can take it.
 * The modem waits for some answers, and crashes if they do not come.
 */
#define AWAKE_MS		500

/* The modem wants something. Ends a sleep, also one that has only begun. */
void mtk_ccci_wake(struct mtk_ccci *cc)
{
	pm_wakeup_dev_event(cc->dev, AWAKE_MS, true);
}

static void set_wakes(struct mtk_ccci *cc, bool on)
{
	const int irqs[] = {
		cc->ccif_irq[0], cc->ccif_irq[1], cc->wdt_irq, mtk_ccci_net_irq(cc),
	};
	int i;

	if (cc->wakes == on)
		return;
	for (i = 0; i < ARRAY_SIZE(irqs); i++)
		irq_set_irq_wake(irqs[i], on);
	cc->wakes = on;
}

/*
 * In suspend-to-idle all clocks stay on, and the modem goes on by itself. In
 * deeper states, and while it starts or crashes, it needs the host.
 */
static int mtk_ccci_suspend(struct device *dev)
{
	struct mtk_ccci *cc = dev_get_drvdata(dev);
	int ret = 0;

	if (!mutex_trylock(&cc->lock))
		return -EBUSY;
	if (cc->on) {
		if (get_state(cc) != MTK_CCCI_READY ||
		    pm_suspend_target_state != PM_SUSPEND_TO_IDLE)
			ret = -EBUSY;
		else
			set_wakes(cc, device_may_wakeup(dev));
	}
	mutex_unlock(&cc->lock);
	return ret;
}

static int mtk_ccci_resume(struct device *dev)
{
	struct mtk_ccci *cc = dev_get_drvdata(dev);

	guard(mutex)(&cc->lock);
	set_wakes(cc, false);
	if (cc->on)
		mtk_ccci_ccif_resume(cc);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(mtk_ccci_pm_ops, mtk_ccci_suspend, mtk_ccci_resume);

static const struct of_device_id mtk_ccci_of_match[] = {
	{ .compatible = "mediatek,mt6768-ccci" },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_ccci_of_match);

static struct platform_driver mtk_ccci_driver = {
	.probe = mtk_ccci_probe,
	.remove = mtk_ccci_remove,
	.driver = {
		.name = "mtk_ccci",
		.of_match_table = mtk_ccci_of_match,
		/* The file device and its users would outlive the driver. */
		.suppress_bind_attrs = true,
		.pm = pm_sleep_ptr(&mtk_ccci_pm_ops),
	},
};
module_platform_driver(mtk_ccci_driver);

MODULE_DESCRIPTION("MediaTek MT6768 built-in modem");
MODULE_LICENSE("GPL");
