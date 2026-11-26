/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-2.0
*/

/* mister_audio_de25: /dev/MrAudio on the DE25-Nano, into the core's ALSA player. */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>

#define DRIVER_DESC     "MiSTer Audio (DE25: LW-bridge descriptor)"
#define DRIVER_NAME     "MrAudio"

#define BUFFER_LEN      (512*1024)      /* upstream's: about 2.7 s of audio */

#define ALSA_REG_PA     0x20010400UL    /* the LW bridge (0x2000_0000) + the ALSA block (0x1_0400) */
#define ALSA_REG_SIZE   0x20
#define REG_ADDR        0x00
#define REG_LEN         0x04
#define REG_WPTR        0x08
#define REG_STATUS      0x0C
#define REG_ID          0x10
#define ALSA_ID         0x414C5341u     /* 'ALSA' */

static struct platform_device *g_pdev;
static char *MrBuffer;
static dma_addr_t MrBufferAddr;
static unsigned int MrBufferPtr;        /* the write pointer, bytes */
static int MrBufferWriteCount;
static int MrBufferMaxWriteLen;
static void __iomem *g_regs;
static DEFINE_MUTEX(g_lock);

struct mra_status {
	size_t len;
	char   msg[96];
};

static int alsa_present(void)
{
	return readl(g_regs + REG_ID) == ALSA_ID;
}

static int device_open(struct inode *inode, struct file *file)
{
	struct mra_status *st;
	int rptr = -1, comp = 0, len = 0, present;

	st = kzalloc(sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;

	mutex_lock(&g_lock);
	present = alsa_present();
	if (present) {
		unsigned int w = readl(g_regs + REG_STATUS) >> 8;   /* upstream: rptr >>= 8 */
		comp = w & 7;
		rptr = w & ~7u;
		len = (MrBufferPtr < (unsigned int)rptr) ? (MrBufferPtr + BUFFER_LEN - rptr) : (MrBufferPtr - rptr);
	}
	st->len = scnprintf(st->msg, sizeof(st->msg), "rptr: %6d, wptr: %6d, len: %6d, comp: %1d\n",
			    rptr, MrBufferPtr, len, comp);
	mutex_unlock(&g_lock);

	if (!present && (file->f_mode & FMODE_WRITE)) {
		kfree(st);
		return -ENODEV;     /* no player in this core: nothing would ever read the buffer */
	}
	file->private_data = st;
	return 0;
}

static int device_release(struct inode *inode, struct file *file)
{
	kfree(file->private_data);
	return 0;
}

static ssize_t device_read(struct file *file, char __user *buffer, size_t length, loff_t *offset)
{
	struct mra_status *st = file->private_data;

	return simple_read_from_buffer(buffer, length, offset, st->msg, st->len);
}

static ssize_t device_write(struct file *file, const char __user *userBuf, size_t userBufLen, loff_t *off)
{
	size_t count;

	userBufLen &= ~(size_t)3;       /* whole 32-bit words (2 x 16-bit samples), as upstream */
	if (!userBufLen || userBufLen > BUFFER_LEN)
		return -EFAULT;

	mutex_lock(&g_lock);
	MrBufferWriteCount++;
	if (userBufLen > MrBufferMaxWriteLen)
		MrBufferMaxWriteLen = userBufLen;

	for (count = userBufLen; count; ) {
		size_t c = min_t(size_t, count, BUFFER_LEN - MrBufferPtr);

		if (copy_from_user(MrBuffer + MrBufferPtr, userBuf, c)) {
			mutex_unlock(&g_lock);
			return -EFAULT;
		}
		userBuf += c;
		count -= c;
		MrBufferPtr += c;
		if (MrBufferPtr >= BUFFER_LEN)
			MrBufferPtr = 0;
	}

	/* The samples are in memory before the descriptor moves: writel() orders the stores before it. */
	writel((u32)MrBufferAddr, g_regs + REG_ADDR);
	writel(BUFFER_LEN, g_regs + REG_LEN);
	writel(MrBufferPtr, g_regs + REG_WPTR);
	mutex_unlock(&g_lock);
	return userBufLen;
}

static const struct file_operations fops = {
	.owner   = THIS_MODULE,
	.open    = device_open,
	.read    = device_read,
	.write   = device_write,
	.release = device_release,
	.llseek  = default_llseek,
};

static struct miscdevice mra_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = DRIVER_NAME,
	.fops  = &fops,
	.mode  = 0666,
};

static int __init mra_init(void)
{
	int ret;

	g_pdev = platform_device_register_simple("mister-audio-de25", -1, NULL, 0);
	if (IS_ERR(g_pdev))
		return PTR_ERR(g_pdev);

	ret = dma_coerce_mask_and_coherent(&g_pdev->dev, DMA_BIT_MASK(32));
	if (ret) {
		pr_info("MrAudio ERROR:--> no 32-bit DMA mask (%d)\n", ret);
		goto err_pdev;
	}
	MrBuffer = dma_alloc_coherent(&g_pdev->dev, BUFFER_LEN, &MrBufferAddr, GFP_KERNEL);
	if (!MrBuffer) {
		pr_info("MrAudio ERROR:--> dma_alloc_coherent(0x%X)\n", BUFFER_LEN);
		ret = -ENOMEM;
		goto err_pdev;
	}
	memset(MrBuffer, 0, BUFFER_LEN);
	pr_info("MrAudio: CMA addr = 0x%X\n", (u32)MrBufferAddr);

	g_regs = ioremap(ALSA_REG_PA, ALSA_REG_SIZE);
	if (!g_regs) {
		ret = -ENOMEM;
		goto err_buf;
	}

	ret = misc_register(&mra_dev);
	if (ret)
		goto err_map;

	pr_info("MrAudio Audio buffer '/dev/%s' created (DE25: descriptor at 0x%lX).\n", DRIVER_NAME, ALSA_REG_PA);
	return 0;

err_map:
	iounmap(g_regs);
err_buf:
	dma_free_coherent(&g_pdev->dev, BUFFER_LEN, MrBuffer, MrBufferAddr);
err_pdev:
	platform_device_unregister(g_pdev);
	return ret;
}

static void __exit mra_exit(void)
{
	misc_deregister(&mra_dev);
	iounmap(g_regs);
	dma_free_coherent(&g_pdev->dev, BUFFER_LEN, MrBuffer, MrBufferAddr);
	platform_device_unregister(g_pdev);
}

module_init(mra_init);
module_exit(mra_exit);

MODULE_DESCRIPTION(DRIVER_DESC);
MODULE_AUTHOR("Sorgelig; DE25 transport: Ruben Aparicio (@raparici)");
MODULE_LICENSE("GPL");
