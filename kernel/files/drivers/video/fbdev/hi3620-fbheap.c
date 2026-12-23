// SPDX-License-Identifier: GPL-2.0-only
/*
 * hws10101u: CMA-backed dma-buf heap for the display scanout buffers.
 *
 * The compositor's client target is currently an etnaviv GEM object (shmem,
 * scattered pages).  EDC can only scan physically contiguous memory, so every
 * frame is copied into the bootloader's framebuffer at 0x38300000 by a CPU
 * loop that reads an uncached 9.2 MB buffer, swaps R/B and writes 9.2 MB to
 * WC memory: ~170 ms per frame, which is all of the UI latency.
 *
 * This driver allocates physically contiguous buffers from the CMA area and
 * exports them as dma-bufs, so the GPU can render into memory that EDC is
 * able to scan.  gralloc hands those dma-bufs out for HW_FB allocations and
 * fb_post then only reprograms the channel's scan address (see the
 * HWS_EDC_SET_SCANOUT ioctl in hi3620-edc-fb.c) instead of copying anything.
 *
 * The framebuffer region at 0x38300000 is reserved with no-map, so its pages
 * have no struct pages and cannot be exported; that is why a separate CMA
 * allocation is needed rather than exporting the existing fb memory.
 */
#include <linux/dma-buf.h>
#include <linux/dma-contiguous.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/highmem.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include <asm/page.h>

/* CMA is 64 MiB; five 9.2 MB scanout buffers fit with room for churn. */
/* hws10101u v251: with HWC every layer may live here (CMA is 160 MiB). */
#define HWS_FBHEAP_MAX_BUFFERS	22
#define HWS_FBHEAP_ALIGN	SZ_4K

#define HWS_FBHEAP_IOC_MAGIC	'H'

/* out: fd = dma-buf fd, phys = physical address, index = slot number */
struct hws_fbheap_alloc {
	__u32 size;
	__s32 fd;
	__u32 phys;
	__u32 index;
};

#define HWS_FBHEAP_ALLOC	_IOWR(HWS_FBHEAP_IOC_MAGIC, 1, struct hws_fbheap_alloc)

struct hws_fbheap_obj {
	struct dma_buf *dmabuf;
	struct sg_table *sgt;
	struct page *pages;
	phys_addr_t phys;
	size_t size;
};

struct hws_fbheap {
	struct device *dev;
	struct miscdevice mdev;
	unsigned int count;
};

static struct hws_fbheap *hws_heap;

/*
 * hws10101u v349: live/peak CMA accounting.  The display went black once when
 * CmaFree dropped to ~2 MB: SurfaceFlinger kept presenting but new scanout
 * buffers could not be allocated ("no CMA memory for 4096 bytes").  These
 * counters are printed by the EDC periodic stats so the live footprint and the
 * transient peak are visible on the serial log without any userspace probe.
 */
static atomic_long_t hws_fbheap_live_bytes = ATOMIC_LONG_INIT(0);
static atomic_long_t hws_fbheap_peak_bytes = ATOMIC_LONG_INIT(0);
static atomic_t hws_fbheap_allocs = ATOMIC_INIT(0);
static atomic_t hws_fbheap_frees = ATOMIC_INIT(0);

void hws_fbheap_get_stats(unsigned long *live, unsigned long *peak,
			  unsigned int *allocs, unsigned int *frees)
{
	*live = (unsigned long)atomic_long_read(&hws_fbheap_live_bytes);
	*peak = (unsigned long)atomic_long_read(&hws_fbheap_peak_bytes);
	*allocs = (unsigned int)atomic_read(&hws_fbheap_allocs);
	*frees = (unsigned int)atomic_read(&hws_fbheap_frees);
}
EXPORT_SYMBOL_GPL(hws_fbheap_get_stats);


static int hws_fbheap_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct hws_fbheap_obj *obj = dmabuf->priv;
	unsigned long size = vma->vm_end - vma->vm_start;

	if (vma->vm_pgoff || size > obj->size)
		return -EINVAL;

	/* Normal cached DRAM: the caller may map it or not, we never rely on
	 * CPU access after the GPU has written the frame. */
	return remap_pfn_range(vma, vma->vm_start, PHYS_PFN(obj->phys), size,
			       vma->vm_page_prot);
}

static int hws_fbheap_attach(struct dma_buf *dmabuf, struct device *dev,
			     struct dma_buf_attachment *attach)
{
	struct hws_fbheap_obj *obj = dmabuf->priv;

	/* The allocation is contiguous, so one segment describes all of it. */
	return obj->sgt ? 0 : -ENOMEM;
}

static void hws_fbheap_detach(struct dma_buf *dmabuf,
			      struct dma_buf_attachment *attach)
{
}

static struct sg_table *hws_fbheap_map_dma_buf(
	struct dma_buf_attachment *attach, enum dma_data_direction dir)
{
	struct hws_fbheap_obj *obj = attach->dmabuf->priv;

	return obj->sgt;
}

static void hws_fbheap_unmap_dma_buf(struct dma_buf_attachment *attach,
				     struct sg_table *sgt,
				     enum dma_data_direction dir)
{
}

static void hws_fbheap_release(struct dma_buf *dmabuf)
{
	struct hws_fbheap_obj *obj = dmabuf->priv;
	struct hws_fbheap *heap = hws_heap;

	if (obj->sgt) {
		if (heap)
			dma_unmap_sgtable(heap->dev, obj->sgt,
					  DMA_BIDIRECTIONAL, 0);
		sg_free_table(obj->sgt);
		kfree(obj->sgt);
		obj->sgt = NULL;
	}
	if (obj->pages && heap)
		dma_free_contiguous(heap->dev, obj->pages, obj->size);
	if (heap && heap->count)
		heap->count--;
	atomic_long_sub((long)obj->size, &hws_fbheap_live_bytes);
	atomic_inc(&hws_fbheap_frees);
	kfree(obj);
}

static const struct dma_buf_ops hws_fbheap_buf_ops = {
	.attach = hws_fbheap_attach,
	.detach = hws_fbheap_detach,
	.map_dma_buf = hws_fbheap_map_dma_buf,
	.unmap_dma_buf = hws_fbheap_unmap_dma_buf,
	.mmap = hws_fbheap_mmap,
	.release = hws_fbheap_release,
};

static int hws_fbheap_alloc(struct hws_fbheap *heap,
			    struct hws_fbheap_alloc *req)
{
	struct hws_fbheap_obj *obj;
	struct dma_buf_export_info exp_info = {};
	size_t size = PAGE_ALIGN(req->size);
	int ret;

	if (!size || size > SZ_32M)
		return -EINVAL;
	if (heap->count >= HWS_FBHEAP_MAX_BUFFERS)
		return -ENOSPC;

	obj = kzalloc(sizeof(*obj), GFP_KERNEL);
	if (!obj)
		return -ENOMEM;

	/*
	 * dma_alloc_contiguous() returns the first struct page of a physically
	 * contiguous run, not a virtual address.  On this 32-bit SoC the block
	 * can live in HIGHMEM, where page_address() is NULL, so the zeroing has
	 * to go through kmap() page by page.
	 */
	obj->pages = dma_alloc_contiguous(heap->dev, size, GFP_KERNEL);
	if (!obj->pages) {
		dev_err(heap->dev, "no CMA memory for %zu bytes\n", size);
		ret = -ENOMEM;
		goto err_free_obj;
	}
	obj->phys = page_to_phys(obj->pages);
	obj->size = size;

	{
		unsigned int i;

		for (i = 0; i < size / PAGE_SIZE; i++) {
			void *p = kmap(obj->pages + i);

			if (!p)
				break;
			memset(p, 0, PAGE_SIZE);
			kunmap(obj->pages + i);
		}
	}

	obj->sgt = kmalloc(sizeof(*obj->sgt), GFP_KERNEL);
	if (!obj->sgt) {
		ret = -ENOMEM;
		goto err_free_cma;
	}
	if (sg_alloc_table(obj->sgt, 1, GFP_KERNEL)) {
		kfree(obj->sgt);
		obj->sgt = NULL;
		ret = -ENOMEM;
		goto err_free_cma;
	}
	sg_set_page(obj->sgt->sgl, obj->pages, size, 0);

	/*
	 * The importer (etnaviv's MMU) walks this table with sg_dma_address().
	 * Without dma_map_sgtable() that field stays 0 and the GPU would map its
	 * IOVA onto physical address 0 -- it then renders straight through the
	 * kernel's low memory and the machine hangs.  Map it now so the table
	 * carries the real addresses.
	 */
	ret = dma_map_sgtable(heap->dev, obj->sgt, DMA_BIDIRECTIONAL, 0);
	if (ret) {
		dev_err(heap->dev, "dma_map_sgtable failed: %d\n", ret);
		sg_free_table(obj->sgt);
		kfree(obj->sgt);
		obj->sgt = NULL;
		goto err_free_cma;
	}

	exp_info.ops = &hws_fbheap_buf_ops;
	exp_info.size = size;
	exp_info.flags = O_RDWR | O_CLOEXEC;
	exp_info.priv = obj;
	exp_info.exp_name = "hws-fbheap";

	obj->dmabuf = dma_buf_export(&exp_info);
	if (IS_ERR(obj->dmabuf)) {
		ret = PTR_ERR(obj->dmabuf);
		goto err_free_sgt;
	}

	ret = dma_buf_fd(obj->dmabuf, O_RDWR | O_CLOEXEC);
	if (ret < 0) {
		/* dma_buf_fd failed: the export reference is still ours */
		dma_buf_put(obj->dmabuf);
		goto err_free_sgt;
	}

	heap->count++;
	req->fd = ret;
	req->phys = (__u32)obj->phys;
	req->index = heap->count - 1;
	{
		long live = atomic_long_add_return((long)size,
						   &hws_fbheap_live_bytes);
		long peak = atomic_long_read(&hws_fbheap_peak_bytes);

		while (live > peak &&
		       atomic_long_cmpxchg(&hws_fbheap_peak_bytes, peak, live) != peak)
			peak = atomic_long_read(&hws_fbheap_peak_bytes);
		atomic_inc(&hws_fbheap_allocs);
	}
	dev_info(heap->dev, "allocated %zu bytes phys=%#x fd=%d\n", size,
		 req->phys, req->fd);
	return 0;

err_free_sgt:
	if (obj->sgt) {
		sg_free_table(obj->sgt);
		kfree(obj->sgt);
	}
err_free_cma:
	dma_free_contiguous(heap->dev, obj->pages, size);
err_free_obj:
	kfree(obj);
	return ret;
}

static long hws_fbheap_ioctl(struct file *file, unsigned int cmd,
			     unsigned long arg)
{
	struct hws_fbheap *heap = hws_heap;
	struct hws_fbheap_alloc req;
	int ret;

	if (!heap)
		return -ENODEV;

	switch (cmd) {
	case HWS_FBHEAP_ALLOC:
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		ret = hws_fbheap_alloc(heap, &req);
		if (ret)
			return ret;
		if (copy_to_user((void __user *)arg, &req, sizeof(req)))
			return -EFAULT;
		return 0;
	default:
		return -ENOTTY;
	}
}

static int hws_fbheap_open(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations hws_fbheap_fops = {
	.owner = THIS_MODULE,
	.open = hws_fbheap_open,
	.unlocked_ioctl = hws_fbheap_ioctl,
	.compat_ioctl = hws_fbheap_ioctl,
	.llseek = noop_llseek,
};

static int hws_fbheap_probe(struct platform_device *pdev)
{
	struct hws_fbheap *heap;
	int ret;

	heap = devm_kzalloc(&pdev->dev, sizeof(*heap), GFP_KERNEL);
	if (!heap)
		return -ENOMEM;

	heap->dev = &pdev->dev;
	heap->mdev.minor = MISC_DYNAMIC_MINOR;
	heap->mdev.name = "hwsfbheap";
	heap->mdev.fops = &hws_fbheap_fops;
	heap->mdev.parent = &pdev->dev;
	/* SurfaceFlinger/gralloc run as system, not root. */
	heap->mdev.mode = 0666;

	ret = misc_register(&heap->mdev);
	if (ret) {
		dev_err(&pdev->dev, "misc_register failed: %d\n", ret);
		return ret;
	}

	platform_set_drvdata(pdev, heap);
	hws_heap = heap;
	dev_info(&pdev->dev, "hws fbheap ready (/dev/hwsfbheap)\n");
	return 0;
}

static int hws_fbheap_remove(struct platform_device *pdev)
{
	struct hws_fbheap *heap = platform_get_drvdata(pdev);

	misc_deregister(&heap->mdev);
	if (hws_heap == heap)
		hws_heap = NULL;
	return 0;
}

static const struct of_device_id hws_fbheap_of_match[] = {
	{ .compatible = "hisilicon,hws-fbheap" },
	{ }
};
MODULE_DEVICE_TABLE(of, hws_fbheap_of_match);

static struct platform_driver hws_fbheap_driver = {
	.probe = hws_fbheap_probe,
	.remove = hws_fbheap_remove,
	.driver = {
		.name = "hwsfbheap",
		.of_match_table = hws_fbheap_of_match,
	},
};
builtin_platform_driver(hws_fbheap_driver);

MODULE_DESCRIPTION("hws10101u CMA dma-buf heap for EDC scanout");
MODULE_LICENSE("GPL v2");
