// SPDX-License-Identifier: GPL-2.0-only
/*
 * hws10101u: Hi3620 EDC framebuffer with page flipping.
 *
 * The bootloader leaves the display controller scanning the 36 MiB region at
 * 0x38300000 (four 1920x1200x4 buffers). simple-framebuffer only exposes that
 * memory: it programs nothing and cannot flip, so every frame has to be
 * memcpy'd into one fixed buffer, and the EDC colour order stays whatever the
 * bootloader left behind.
 *
 * This driver owns the same memory but also:
 *   - reads and reports the EDC0 channel-2 state at probe (scan address,
 *     pixel format, colour-order bit) instead of assuming anything;
 *   - programs channel 2 explicitly when asked to, including the bgr bit, so
 *     Android's native RGBA_8888 layout can be scanned directly;
 *   - implements fb_pan_display() over the four buffers: zero-copy page flip;
 *   - counts flips and prints the rate every 5 s. That number is the whole
 *     point of the exercise: it is how many frames actually reach the panel,
 *     which nothing in userspace can tell us today.
 *
 * Register layout and the channel-2 sequence follow the vendor 3.0.8 driver
 * (drivers/video/k3/edc_reg.c and edc_overlay.c: edc_fb_pan_display()).
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/fb.h>
#include <linux/highmem.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>

#include <asm/pgtable.h>

/* hi3620-fbheap.c: live/peak CMA accounting (hws10101u v349). */
void hws_fbheap_get_stats(unsigned long *live, unsigned long *peak,
			  unsigned int *allocs, unsigned int *frees);

/* hws10101u v275: one-shot EDC register scan (see hws_edc_scan_regs). */
static int scan_regs;
module_param(scan_regs, int, 0644);
MODULE_PARM_DESC(scan_regs, "scan EDC registers once for live counters");

/*
 * hws10101u v353: checksum the buffer the panel is scanning.  The composer
 * reported the client target on CH2 with a valid physical address, yet the
 * screen stayed black; this probe says whether that buffer actually contains
 * pixels (sum != 0) or is all zeroes.
 */
static int scan_probe;
module_param(scan_probe, int, 0644);
MODULE_PARM_DESC(scan_probe, "checksum the scanned buffer every stats period");
struct hws_edc_fb;
static void hws_edc_scan_regs(struct hws_edc_fb *fb);

#define EDC0_BASE_DEFAULT	0xfa202000

/* EDC0 register offsets (vendor edc_reg.h) */
/*
 * hws10101u v251: overlay channel for the HWC.
 *
 * Vendor edc_reg.h: CH1 lives at 0x04..0x18, CH2 at 0x24..0x38.  CH1 is the
 * bottom plane and CH2 the top one (hwc_hal.c put the GPU result on CH1 and
 * the top layer on CH2).  CH1_CTL has the same pix_fmt (16-18) and bgr (19)
 * layout, but its enable bit is 24 and it also carries y_flip (12),
 * tile_fmt (13-14) and tile_en (15).
 */
#define EDC_CH1L_ADDR		0x004
#define EDC_CH1_STRIDE		0x00c
#define EDC_CH1_XY		0x010
#define EDC_CH1_SIZE		0x014
#define EDC_CH1_CTL		0x018
#define CH1_EN			BIT(24)

#define EDC_CH2L_ADDR		0x024
#define EDC_CH2_STRIDE		0x02c
#define EDC_CH2_XY		0x030
#define EDC_CH2_SIZE		0x034
#define EDC_CH2_CTL		0x038
#define EDC_DISP_SIZE		0x090
#define EDC_DISP_CTL		0x094
/* EDC_CH2_CTL: secu_line 0-11, pix_fmt 16-18, bgr 19, colorkey 20, en 21 */
#define CH2_PIX_FMT_SHIFT	16
#define CH2_PIX_FMT_MASK	(0x7 << CH2_PIX_FMT_SHIFT)
#define CH2_BGR			BIT(19)
#define CH2_COLORK_EN		BIT(20)
#define CH2_EN			BIT(21)
/*
 * EDC_CH12_OVLY (vendor edc_reg.h 0x044): how CH1 and CH2 are combined.
 *
 * Bit layout from the vendor union (edc_reg.c):
 *   ch12_mskc3_en:0 ch12_mskc2_en:1 ch12_mskc1_en:2 ch12_mskc0_en:3
 *   ch12_blend_mskc_src:4 ch2_alp_sel:5-6 ch1_alp_sel:7-8
 *   ch12_pix_alp_src:9 ch12_alp_mode:10 ch12_blend_en:11 ch2_top:12
 *
 * hws10101u v366: the previous defines were off by one (BLEND_EN=BIT(10),
 * CH2_TOP=BIT(11)), so every CH2 update actually enabled blending and left
 * ch2_top untouched - which is what produced the garbage bands once two
 * planes were live.
 */
#define EDC_CH12_OVLY		0x044
#define CH12_ALP_MODE		BIT(10)	/* 0 = global alpha, 1 = pixel alpha */
#define CH12_BLEND_EN		BIT(11)
#define CH12_CH2_TOP		BIT(12)
#define CH12_PIX_ALP_SRC		BIT(9)	/* 0 = CH1, 1 = CH2 */
#define CH12_CH2_ALP_SEL_SHIFT	5
#define CH12_CH2_ALP_SEL_COEFF3	(0x3 << CH12_CH2_ALP_SEL_SHIFT)

/* EDC_DISP_CTL: cfg_ok_sel 0, cfg_ok 1, frm_fmt 3-5, pix_fmt 6-7, ... */
#define DISP_CFG_OK		BIT(1)
#define DISP_PIX_FMT_SHIFT	6
#define DISP_PIX_FMT_MASK	(0x3 << DISP_PIX_FMT_SHIFT)
#define DISP_EDC_EN		BIT(10)

/* EDC_ARGB_8888 (vendor k3_edc.h) */
#define EDC_ARGB_8888		3
/* EDC_OUT_RGB_888 */
#define EDC_OUT_RGB_888		2

/*
 * hws10101u: point channel 2 at an arbitrary physical address.  Used by
 * gralloc's fb_post when the client target is a contiguous CMA dma-buf
 * (/dev/hwsfbheap), so no frame is ever copied: the compositor renders into
 * the buffer EDC scans.  arg = physical address, 16-byte aligned.
 */
#define HWS_EDC_SET_SCANOUT	_IO('F', 0x40)
/*
 * hws10101u v251: HWC overlay programming.  struct hws_edc_channel describes
 * one plane; phys == 0 disables it.  The HWC passes the physical address it
 * got from gralloc's private_handle_t, so no VA translation is needed here.
 */
struct hws_edc_channel {
	__u32 ch;
	__u32 phys;	/* source start: buffer base + crop.y*stride + crop.x*4 */
	__u32 stride;
	__u32 w;	/* source extent (== on-screen extent, no scaler) */
	__u32 h;
	__u32 bgr;
	/*
	 * hws10101u v296: position of the window on the panel.  Vendor
	 * edc_overlay.c:1335 passes dst.x/dst.y here while the source crop
	 * offset lives in the address, which is what lets a dialog or a
	 * status bar be scanned directly instead of being composited.
	 */
	__u32 x;
	__u32 y;
	/*
	 * hws10101u v366: pixel-alpha blending for CH2 over CH1.  The client
	 * target SurfaceFlinger renders into is RGBA with real transparency
	 * (status bar, navigation bar), so CH2 must blend over the base plane
	 * instead of replacing it.  Vendor edc_overlay.c:751-757 programs
	 * blend_en + alp_src=PIXEL + pix_alp_src=CH2 + ch2_alp_sel=COEFF_3.
	 */
	__u32 blend;
};
#define HWS_EDC_SET_CHANNEL	_IOW('F', 0x41, struct hws_edc_channel)

#define HWS_FB_BUFFERS		4
#define HWS_STAT_PERIOD_MS	5000

/*
 * Colour order of the scanned memory.
 *
 * -1: keep whatever the bootloader programmed and only report it.
 *  0/1: force it.  Usable from the kernel command line as
 *       hi3620_edc_fb.bgr=0/1, so the question can be answered without a
 *       rebuild.
 *
 * The default is 1 (EDC_BGR), which means "the scanned buffer is R,G,B in
 * memory, let the EDC swap on scan-out".  Two independent measurements pin
 * this down:
 *   - with the old CPU copy that swapped R/B (memory B,G,R) bgr had to be 0;
 *   - with the zero-copy CMA buffers the GPU writes R,G,B, and bgr=0 showed
 *     red and blue exchanged (user-confirmed), i.e. bgr=1 is the right value.
 * The vendor HWC agrees: hwc_hal.c programs its composited buffers (Android
 * RGBA, R,G,B in memory) with bgr=1 and notes that 0 swaps the channels.
 */
/*
 * GPU execution accounting, provided by the etnaviv driver.  Printed here
 * because this is the one place that already reports the panel frame rate:
 * "gpu=Nms/5s jobs=M avg=Xus max=Yms" next to "flips/s" answers whether a slow
 * screen is GPU-bound or blocked somewhere else.
 */
extern u64 hws_gpu_busy_ns;
extern unsigned long hws_gpu_busy_jobs;
extern u64 hws_gpu_busy_max_ns;
extern u64 hws_gpu_svc_ns;
extern unsigned long hws_gpu_svc_jobs;
extern u64 hws_gpu_svc_max_ns;
extern unsigned long hws_sub_sf;
/* hws10101u v247: submit-shape and service-time attribution. */
extern unsigned long hws_sub_total;
extern unsigned long hws_sub_resolve;
extern unsigned long hws_clk_bad;
extern unsigned long hws_clk_samples;
extern u64 hws_svc_res_ns;
extern unsigned long hws_svc_res_n;
extern u64 hws_svc_res_max_ns;
extern u64 hws_svc_draw_ns;
extern unsigned long hws_svc_draw_n;
extern u64 hws_svc_draw_max_ns;
extern unsigned long hws_bos_hist[6];
extern unsigned long hws_cmd_hist[5];
extern unsigned long hws_q_hist[6];
extern unsigned long hws_svc_hist[9];
extern void hws_gpu_dump_comms(void);
extern unsigned long hws_sub_ba;
extern unsigned long hws_sub_other;
/* Provided by arch/arm/mach-hisi/hi3620-gpu-power.c. */
extern int hws_gpu_profile_check(u32 *profile);

static int bgr = 1;
module_param(bgr, int, 0644);
MODULE_PARM_DESC(bgr, "EDC colour order: -1 keep, 0 EDC_RGB, 1 EDC_BGR");

/* 0: do not touch the channel, only report and flip the address. */
static int program_channel = 1;
module_param(program_channel, int, 0644);
MODULE_PARM_DESC(program_channel, "Program EDC CH2 at probe (default 1)");

struct hws_edc_fb {
	struct fb_info *info;
	void __iomem *edc;
	struct clk *clk;
	phys_addr_t fb_phys;
	u32 stride;
	u32 bgr;
	u32 width;
	u32 height;
	unsigned int flips;
	unsigned int flips_last;
	u64 gpu_busy_last;
	unsigned long gpu_jobs_last;
	u64 gpu_svc_last;
	unsigned long gpu_svc_jobs_last;
	unsigned long sub_sf_last;
	unsigned long sub_ba_last;
	unsigned long sub_other_last;
	unsigned int profile_fixes;
	u32 profile_now;
	u64 flip_last_ns;
	u64 flip_gap_ns;
	u64 flip_gap_max_ns;
	unsigned long flip_gap_n;
	u64 flip_io_ns;
	unsigned long flip_io_n;
	/* hws10101u v251: overlay channel state. */
	u32 ch1_addr_last;
	u32 ch1_x, ch1_y, ch1_w, ch1_h;
	unsigned long ch1_sets;
	struct delayed_work stat_work;
};

/*
 * One concise line every 5 s: how many frames the composer handed to the
 * controller, plus the current scan address and channel state.  Cheap, and it
 * is the only place the real present rate is visible.
 */
static void hws_edc_stat_work(struct work_struct *work)
{
	struct hws_edc_fb *fb = container_of(to_delayed_work(work),
					     struct hws_edc_fb, stat_work);
	unsigned int delta = fb->flips - fb->flips_last;
	u32 scan = fb->clk ? readl(fb->edc + EDC_CH2L_ADDR) : 0;
	u32 ch2 = fb->clk ? readl(fb->edc + EDC_CH2_CTL) : 0;
	u64 gpu_busy = hws_gpu_busy_ns;
	unsigned long gpu_jobs = hws_gpu_busy_jobs;
	u64 gpu_window = gpu_busy - fb->gpu_busy_last;
	unsigned long gpu_jobs_delta = gpu_jobs - fb->gpu_jobs_last;
	u64 svc = hws_gpu_svc_ns;
	unsigned long svc_jobs = hws_gpu_svc_jobs;
	u64 svc_window = svc - fb->gpu_svc_last;
	unsigned long svc_delta = svc_jobs - fb->gpu_svc_jobs_last;
	unsigned long sf = hws_sub_sf - fb->sub_sf_last;
	unsigned long ba = hws_sub_ba - fb->sub_ba_last;
	unsigned long ot = hws_sub_other - fb->sub_other_last;
	/* div_u64: this is a 32-bit SoC, u64 division has no hardware op. */
	u64 gpu_delta_ms = div_u64(gpu_window, 1000000);
	u64 gpu_avg_us = gpu_jobs_delta ?
		div_u64(div_u64(gpu_window, gpu_jobs_delta), 1000) : 0;
	u64 svc_avg_us = svc_delta ?
		div_u64(div_u64(svc_window, svc_delta), 1000) : 0;

	fb->flips_last = fb->flips;
	fb->gpu_busy_last = gpu_busy;
	fb->gpu_jobs_last = gpu_jobs;
	fb->gpu_svc_last = svc;
	fb->gpu_svc_jobs_last = svc_jobs;
	fb->sub_sf_last = hws_sub_sf;
	fb->sub_ba_last = hws_sub_ba;
	fb->sub_other_last = hws_sub_other;

	/*
	 * hws10101u v279: with the diagnostic parameter set, rescan every tick so
	 * the live kmsg stream always carries a fresh result (a one-shot scan ran
	 * before the serial gadget was up and was never seen).
	 */
	if (scan_regs)
		hws_edc_scan_regs(fb);

	if (hws_gpu_profile_check(&fb->profile_now) > 0)
		fb->profile_fixes++;

	pr_info("hwsedcfb: clk_profile=%#x fixes=%u | ", fb->profile_now,
		fb->profile_fixes);
	pr_info("hwsedcfb: res n=%lu svc=%llums avg=%lluus max=%llums | "
		"draw n=%lu svc=%llums avg=%lluus max=%llums | "
		"total=%lu resolve=%lu badclk=%lu/%lu\n",
		hws_svc_res_n, div_u64(hws_svc_res_ns, 1000000),
		hws_svc_res_n ? div_u64(div_u64(hws_svc_res_ns, hws_svc_res_n), 1000) : 0,
		div_u64(hws_svc_res_max_ns, 1000000),
		hws_svc_draw_n, div_u64(hws_svc_draw_ns, 1000000),
		hws_svc_draw_n ? div_u64(div_u64(hws_svc_draw_ns, hws_svc_draw_n), 1000) : 0,
		div_u64(hws_svc_draw_max_ns, 1000000),
		hws_sub_total, hws_sub_resolve, hws_clk_bad, hws_clk_samples);

	pr_info("hwsedcfb: bos %lu %lu %lu %lu %lu %lu | cmd %lu %lu %lu %lu %lu | "
		"q %lu %lu %lu %lu %lu %lu | svcms %lu %lu %lu %lu %lu %lu %lu %lu %lu\n",
		hws_bos_hist[0], hws_bos_hist[1], hws_bos_hist[2],
		hws_bos_hist[3], hws_bos_hist[4], hws_bos_hist[5],
		hws_cmd_hist[0], hws_cmd_hist[1], hws_cmd_hist[2],
		hws_cmd_hist[3], hws_cmd_hist[4],
		hws_q_hist[0], hws_q_hist[1], hws_q_hist[2],
		hws_q_hist[3], hws_q_hist[4], hws_q_hist[5],
		hws_svc_hist[0], hws_svc_hist[1], hws_svc_hist[2],
		hws_svc_hist[3], hws_svc_hist[4], hws_svc_hist[5],
		hws_svc_hist[6], hws_svc_hist[7], hws_svc_hist[8]);

	pr_info("hwsedcfb: ch1 addr=%#x rect=%u,%u %ux%u sets=%lu | flip gap avg=%lluus max=%lluus n=%lu | io avg=%lluus\n",
		fb->ch1_addr_last, fb->ch1_x, fb->ch1_y, fb->ch1_w, fb->ch1_h,
		fb->ch1_sets,
		fb->flip_gap_n ? div_u64(fb->flip_gap_ns, fb->flip_gap_n) : 0,
		div_u64(fb->flip_gap_max_ns, 1000), fb->flip_gap_n,
		fb->flip_io_n ? div_u64(fb->flip_io_ns, fb->flip_io_n) : 0);

	/* hws10101u v349: CMA footprint of the scanout heap (hi3620-fbheap.c). */
	{
		unsigned long live, peak;
		unsigned int allocs, frees;

		hws_fbheap_get_stats(&live, &peak, &allocs, &frees);
		pr_info("hwsedcfb: fbheap live=%luKB peak=%luKB alloc=%u free=%u\n",
			live >> 10, peak >> 10, allocs, frees);
	}

	hws_gpu_dump_comms();

	pr_info("hwsedcfb: %u flips/s (total %u) scan=%#x ch2=%#x bgr=%u | "
		"gpu=%llums jobs=%lu avg=%lluus max=%llums | "
		"svc=%llums n=%lu savg=%lluus smax=%llums | "
		"sub sf=%lu ba=%lu ot=%lu\n",
		delta * 1000 / HWS_STAT_PERIOD_MS, fb->flips, scan, ch2,
		!!(ch2 & CH2_BGR), gpu_delta_ms, gpu_jobs_delta, gpu_avg_us,
		div_u64(hws_gpu_busy_max_ns, 1000000),
		div_u64(svc_window, 1000000), svc_delta, svc_avg_us,
		div_u64(hws_gpu_svc_max_ns, 1000000), sf, ba, ot);

	/* hws10101u v357: sample the horizontal centre band at y=600, where the
	 * boot animation logo and the launcher icon grid both have content.
	 * The CMA heap maps cached pages, so a kmap() read only returns the
	 * zeroed cache lines from allocation - GPU writes to DRAM are invisible
	 * that way.  Read through an uncached ioremap instead. */
	if (scan_probe && scan && fb->stride) {
		phys_addr_t ctr = (phys_addr_t)scan + (phys_addr_t)fb->stride * 600 +
				  832 * 4;
		unsigned long pfn = PHYS_PFN(ctr & PAGE_MASK);
		unsigned long off = ctr & ~PAGE_MASK;
		struct page *pgs[2];
		void *va = NULL;

		/* ioremap_nocache refuses normal RAM on ARM, so build the
		 * uncached window with vmap() instead. */
		if (pfn_valid(pfn) && pfn_valid(pfn + 1)) {
			pgs[0] = pfn_to_page(pfn);
			pgs[1] = pfn_to_page(pfn + 1);
			va = vmap(pgs, 2, VM_MAP, pgprot_noncached(PAGE_KERNEL));
		}
		if (va) {
			const u32 *p = (const u32 *)(va + off);
			unsigned long sumC = 0;
			u32 maxC = 0, p0, p1;
			int k;

			/*
			 * scan_probe >= 2: paint a green band into the buffer the
			 * panel is scanning.  If it shows up on screen, the CMA
			 * window, the uncached mapping and the EDC scanout are all
			 * fine and the black frames really come from the GPU never
			 * writing these buffers.
			 */
			if (scan_probe >= 2) {
				u32 *w = (u32 *)(va + off);

				for (k = 0; k < 256; k++)
					w[k] = 0xff00ff00;
			}
			p0 = p[0];
			p1 = p[1];
			for (k = 0; k < 256; k++) {
				u32 v = p[k];

				sumC += v;
				if (v > maxC)
					maxC = v;
			}
			pr_info("hwsedcfb: scanprobe addr=%#x sumC=%lu maxC=%#x px=%#x %#x\n",
				scan, sumC, maxC, p0, p1);
			vunmap(va);
		}
	}

	schedule_delayed_work(&fb->stat_work,
			      msecs_to_jiffies(HWS_STAT_PERIOD_MS));
}

/*
 * hws10101u v251: program one EDC channel.
 *
 * @ch is 1 (bottom) or 2 (top).  @stride is in bytes, @w/@h in pixels, and
 * @phys == 0 disables the channel.  Both channels use the same pixel format
 * encoding (ARGB8888) and the same bgr bit position; only the enable bit and
 * the extra tile fields differ.
 */
/*
 * hws10101u v281: CFG_OK is the frame-boundary handshake.
 *
 * Vendor k3_fb.c: "edc will load data when cfg_ok reset to 0" - the hardware
 * clears DISP_CTL.CFG_OK once it has taken the shadow registers at a frame
 * boundary, and the vendor refuses to touch the registers while it is still
 * set.  Programming a new scan address mid-latch is what corrupted the
 * picture whenever the overlay path was active.
 *
 * Returns 0 when the previous config has been consumed, -EBUSY when it is
 * still pending after a whole frame.
 */
static int hws_edc_wait_cfg_ok(struct hws_edc_fb *fb)
{
	int i;

	if (!fb->clk)
		return -ENODEV;

	for (i = 0; i < 220; i++) {	/* up to ~22 ms, one 60 Hz frame */
		if (!(readl(fb->edc + EDC_DISP_CTL) & DISP_CFG_OK))
			return 0;
		udelay(100);
	}
	return -EBUSY;
}

static void hws_edc_set_channel(struct hws_edc_fb *fb, int ch, phys_addr_t phys,
				u32 stride, u32 w, u32 h, bool bgr,
				u32 x, u32 y, bool blend)
{
	u32 ctl, addr_reg, stride_reg, xy_reg, size_reg, ctl_reg, en_bit;

	if (!fb->clk)
		return;
	if (hws_edc_wait_cfg_ok(fb))
		return;	/* previous config not latched yet: drop this update */

	if (ch == 1) {
		addr_reg = EDC_CH1L_ADDR;
		stride_reg = EDC_CH1_STRIDE;
		xy_reg = EDC_CH1_XY;
		size_reg = EDC_CH1_SIZE;
		ctl_reg = EDC_CH1_CTL;
		en_bit = CH1_EN;
	} else {
		addr_reg = EDC_CH2L_ADDR;
		stride_reg = EDC_CH2_STRIDE;
		xy_reg = EDC_CH2_XY;
		size_reg = EDC_CH2_SIZE;
		ctl_reg = EDC_CH2_CTL;
		en_bit = CH2_EN;
	}

	ctl = readl(fb->edc + ctl_reg);
	ctl &= ~(CH2_PIX_FMT_MASK | CH2_BGR | CH2_COLORK_EN | en_bit);

	if (!phys) {
		writel(ctl, fb->edc + ctl_reg);
		return; /* the caller commits (ch 0) after both planes */
	}

	writel(phys, fb->edc + addr_reg);
	writel(stride, fb->edc + stride_reg);
	/*
	 * XY is the window position on the panel, not a source offset: the
	 * vendor folds the crop origin into the address (edc_overlay.c:1335,
	 * computeDisplayAddr) and passes dst.x/dst.y here.  y in bits 0-11,
	 * x in bits 16-27 (EDC_CH2_XY in edc_reg.c).
	 */
	writel(((x & 0xfff) << 16) | (y & 0xfff), fb->edc + xy_reg);
	writel(((w - 1) << 16) | (h - 1), fb->edc + size_reg);
	/* CH1's tile fields must stay off: the buffers are linear. */
	if (ch == 1)
		ctl &= ~(BIT(13) | BIT(14) | BIT(15));
	ctl |= EDC_ARGB_8888 << CH2_PIX_FMT_SHIFT;
	if (bgr)
		ctl |= CH2_BGR;
	ctl |= en_bit;
	writel(ctl, fb->edc + ctl_reg);

	/*
	 * CH2 is the window on top of the base plane.  A partial window needs
	 * ch2_top explicit: without it the full-screen base plane would hide
	 * it.  blend=1 switches to the vendor's pixel-alpha setup
	 * (edc_overlay.c:751-757) so the client target's translucent status and
	 * navigation bars composite over the base plane instead of replacing it.
	 */
	if (ch == 2) {
		u32 ovly = readl(fb->edc + EDC_CH12_OVLY);

		ovly |= CH12_CH2_TOP;
		ovly &= ~(CH12_BLEND_EN | CH12_ALP_MODE | CH12_PIX_ALP_SRC |
			  CH12_CH2_ALP_SEL_COEFF3);
		if (blend)
			ovly |= CH12_BLEND_EN | CH12_ALP_MODE | CH12_PIX_ALP_SRC |
				CH12_CH2_ALP_SEL_COEFF3;
		writel(ovly, fb->edc + EDC_CH12_OVLY);
	}

	if (ch == 1) {
		fb->ch1_addr_last = phys;
		fb->ch1_x = x;
		fb->ch1_y = y;
		fb->ch1_w = w;
		fb->ch1_h = h;
		fb->ch1_sets++;
	}

}

/* Point channel 2 at @addr and latch the shadow registers. */
/*
 * hws10101u v275: find the frame/line counters.
 *
 * A register that changes between two reads 400 us apart is either the line
 * counter (~14 us per line at 60 Hz) or the frame counter (16.7 ms).  Scanning
 * the control block once tells us which register can be used to synchronise
 * scanout switches with the vertical blanking interval - the missing piece
 * that keeps the overlay path from corrupting the picture.
 */
static void hws_edc_scan_regs(struct hws_edc_fb *fb)
{
	int off;

	if (!fb->clk)
		return;
	pr_info("hwsedc-scan: begin\n");
	for (off = 0; off < 0x200; off += 4) {
		u32 a, b;

		a = readl(fb->edc + off);
		udelay(400);
		b = readl(fb->edc + off);
		if (a != b)
			pr_info("hwsedc-scan: reg %#04x %#x -> %#x\n", off, a, b);
	}
	pr_info("hwsedc-scan: end\n");
}

static void hws_edc_set_scanout(struct hws_edc_fb *fb, phys_addr_t addr)
{
	u32 ctl;

	writel(addr, fb->edc + EDC_CH2L_ADDR);
	writel(fb->stride, fb->edc + EDC_CH2_STRIDE);

	if (program_channel) {
		/*
		 * Write every field the latch will apply, not just the ones that
		 * changed. cfg_ok latches the whole shadow register set, and we
		 * cannot know what the bootloader left in the ones we never wrote.
		 * The size fields are "dimension - 1" (measured: 0x077f04af for
		 * 1920x1200).
		 */
		writel(0, fb->edc + EDC_CH2_XY);
		writel(((fb->width - 1) << 16) | (fb->height - 1),
		       fb->edc + EDC_CH2_SIZE);
		writel(((fb->width - 1) << 16) | (fb->height - 1),
		       fb->edc + EDC_DISP_SIZE);

		ctl = readl(fb->edc + EDC_CH2_CTL);
		ctl &= ~CH2_PIX_FMT_MASK;
		ctl |= EDC_ARGB_8888 << CH2_PIX_FMT_SHIFT;
		ctl &= ~CH2_BGR;
		if (fb->bgr)
			ctl |= CH2_BGR;
		ctl |= CH2_EN;
		writel(ctl, fb->edc + EDC_CH2_CTL);

		ctl = readl(fb->edc + EDC_DISP_CTL);
		ctl &= ~DISP_PIX_FMT_MASK;
		ctl |= EDC_OUT_RGB_888 << DISP_PIX_FMT_SHIFT;
		ctl |= DISP_EDC_EN;
		ctl |= DISP_CFG_OK;
		writel(ctl, fb->edc + EDC_DISP_CTL);
	} else {
		/* still need the latch so the new address takes effect */
		ctl = readl(fb->edc + EDC_DISP_CTL);
		writel(ctl | DISP_CFG_OK, fb->edc + EDC_DISP_CTL);
	}
}

static int hws_edc_pan_display(struct fb_var_screeninfo *var,
			       struct fb_info *info)
{
	struct hws_edc_fb *fb = info->par;
	phys_addr_t addr;

	/*
	 * Refuse any request that wants more virtual lines than we exposed.
	 * gralloc.default probes page flipping this way; accepting it makes the
	 * rest of the stack treat the framebuffer as double buffered.
	 */
	if (var->yres_virtual > info->var.yres)
		return -EINVAL;

	if (var->yoffset + var->yres > info->var.yres_virtual)
		return -EINVAL;

	addr = fb->fb_phys + (phys_addr_t)info->fix.line_length * var->yoffset +
	       var->xoffset * (info->var.bits_per_pixel >> 3);

	/* the EDC rejects anything that is not 16-byte aligned */
	if (addr & 0xf)
		return -EINVAL;

	/* without the block clock a register write stalls the bus */
	if (!fb->clk)
		return 0;

	hws_edc_set_scanout(fb, addr);
	fb->flips++;
	return 0;
}

static int hws_edc_ioctl(struct fb_info *info, unsigned int cmd,
			 unsigned long arg)
{
	struct hws_edc_fb *fb = info->par;

	if (cmd == HWS_EDC_SET_CHANNEL) {
		struct hws_edc_channel c;

		if (copy_from_user(&c, (void __user *)arg, sizeof(c)))
			return -EFAULT;

		/*
		 * hws10101u: ch == 0 latches the shadow registers and nothing else.
		 * The HWC programs CH1 and CH2 with ch 1/2 (no latch) and then
		 * commits once, so a channel switch can never show one plane from
		 * the new frame and the other from the old one.
		 */
		if (c.ch == 0) {
			u32 ctl;

			if (!fb->clk)
				return -ENODEV;
			if (hws_edc_wait_cfg_ok(fb))
				return -EBUSY;
			ctl = readl(fb->edc + EDC_DISP_CTL);
			writel(ctl | DISP_CFG_OK, fb->edc + EDC_DISP_CTL);
			return 0;
		}
		if (c.ch != 1 && c.ch != 2)
			return -EINVAL;
		if (c.phys & 0xf)
			return -EINVAL;
		if (!fb->clk)
			return -ENODEV;
		if (c.phys && (c.w < 2 || c.h < 2 || (c.stride & 0x3)))
			return -EINVAL;
		/*
		 * hws10101u v296: the window (position + extent) has to stay inside
		 * the panel - EDC has no clipping we could rely on, and a window
		 * that runs off the edge would make the controller read past the
		 * buffer.  The stride must also be able to hold the source extent.
		 */
		if (c.phys) {
			if (c.x > 0xfff || c.y > 0xfff)
				return -EINVAL;
			if (c.x + c.w > fb->width || c.y + c.h > fb->height)
				return -EINVAL;
			if ((c.stride >> 2) < c.w)
				return -EINVAL;
		}
		/*
		 * hws10101u: tell userspace when the previous configuration has
		 * not been latched yet.  The HAL must then keep the frame it is
		 * already showing and retain the layer buffers (no release
		 * fences), exactly like the vendor's overlay worker does.
		 */
		if (hws_edc_wait_cfg_ok(fb))
			return -EBUSY;
		hws_edc_set_channel(fb, c.ch, c.phys, c.stride, c.w, c.h,
				    !!c.bgr, c.x, c.y, !!c.blend);
		if (c.phys && c.ch == 2)
			fb->flips++;
		return 0;
	}

	if (cmd != HWS_EDC_SET_SCANOUT)
		return -ENOTTY;

	/* Only the scan address changes; stride and channel setup stay as
	 * programmed because every buffer comes from the same heap. */
	if (arg & 0xf)
		return -EINVAL;
	if (!fb->clk)
		return -ENODEV;

	{
		u64 t0 = ktime_get_ns();

		hws_edc_set_scanout(fb, (phys_addr_t)arg);
		fb->flip_io_ns += ktime_get_ns() - t0;
		fb->flip_io_n++;
		if (fb->flip_last_ns) {
			u64 g = t0 - fb->flip_last_ns;

			fb->flip_gap_ns += g;
			fb->flip_gap_n++;
			if (g > fb->flip_gap_max_ns)
				fb->flip_gap_max_ns = g;
		}
		fb->flip_last_ns = t0;
	}
	fb->flips++;
	return 0;
}

/*
 * No fb_check_var on purpose. fbmem treats a missing check_var specially
 * (fbmem.c: "if (!info->fbops->fb_check_var) { *var = info->var; return 0; }"):
 * the caller's var is replaced by ours and the call succeeds. gralloc.default
 * probes page flipping with FBIOPUT_VSCREENINFO(yres_virtual = 2 * yres) and
 * then re-reads it; with a check_var that accepts the request it believes in
 * double buffering, treats the framebuffer as 2400 lines tall and SwiftShader
 * segfaults writing past it. Leaving check_var out keeps the var pinned to
 * what we registered, exactly like simple-framebuffer did.
 */
static struct fb_ops hws_edc_fb_ops = {
	.owner		= THIS_MODULE,
	.fb_fillrect	= cfb_fillrect,
	.fb_copyarea	= cfb_copyarea,
	.fb_imageblit	= cfb_imageblit,
	.fb_pan_display	= hws_edc_pan_display,
	.fb_ioctl	= hws_edc_ioctl,
};

static int hws_edc_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct hws_edc_fb *fb;
	struct fb_info *info;
	struct resource *res;
	u32 width = 0, height = 0, stride = 0, edc_base = EDC0_BASE_DEFAULT;
	u32 ctl, disp, scan;
	u64 size;
	int ret;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -ENODEV;

	if (of_property_read_u32(np, "width", &width) ||
	    of_property_read_u32(np, "height", &height))
		return -EINVAL;
	of_property_read_u32(np, "stride", &stride);
	of_property_read_u32(np, "hisilicon,edc-base", &edc_base);

	fb = kzalloc(sizeof(*fb), GFP_KERNEL);
	if (!fb)
		return -ENOMEM;

	info = framebuffer_alloc(0, &pdev->dev);
	if (!info) {
		kfree(fb);
		return -ENOMEM;
	}

	fb->info = info;
	info->par = fb;
	fb->fb_phys = res->start;
	fb->stride = stride ? stride : width * 4;
	fb->width = width;
	fb->height = height;
	fb->bgr = bgr < 0 ? 0 : !!bgr;

	size = resource_size(res);

	fb->edc = devm_ioremap(&pdev->dev, edc_base, SZ_8K);
	if (!fb->edc) {
		ret = -ENOMEM;
		goto err_free;
	}

	/*
	 * EDC register access without the block clock stalls the bus and takes
	 * the whole kernel with it (v199: no init, no relay output). The vendor
	 * driver enables edc_clk before every register access; do the same and
	 * keep it running, because the display is scanned by this block.
	 */
	fb->clk = clk_get(&pdev->dev, "edc0");
	if (IS_ERR(fb->clk))
		fb->clk = clk_get(NULL, "clk_edc0");
	if (IS_ERR(fb->clk)) {
		dev_warn(&pdev->dev, "hwsedcfb: no edc0 clock, will not touch the controller\n");
		fb->clk = NULL;
		program_channel = 0;
	} else if (clk_prepare_enable(fb->clk)) {
		dev_warn(&pdev->dev, "hwsedcfb: cannot enable edc0 clock, will not touch the controller\n");
		fb->clk = NULL;
		program_channel = 0;
	} else {
		dev_info(&pdev->dev, "hwsedcfb: edc0 clock enabled\n");
		usleep_range(1000, 2000);
	}

	info->screen_base = devm_ioremap_wc(&pdev->dev, fb->fb_phys, size);
	if (!info->screen_base) {
		ret = -ENOMEM;
		goto err_free;
	}

	strscpy(info->fix.id, "hwsedcfb", sizeof(info->fix.id));
	info->fix.smem_start = fb->fb_phys;
	info->fix.smem_len = size;
	info->fix.line_length = fb->stride;
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_TRUECOLOR;
	info->fix.accel = FB_ACCEL_NONE;

	info->var.xres = width;
	info->var.yres = height;
	info->var.xres_virtual = width;
	/*
	 * Deliberately no extra virtual lines. gralloc.default asks for
	 * yres_virtual = 2 * yres and, if the driver accepts, starts treating the
	 * framebuffer as double buffered; with this driver the flip is controlled
	 * by the composer, not through the fb var, so keep the var identical to
	 * what simple-framebuffer exposed.
	 */
	info->var.yres_virtual = height;
	info->var.xoffset = 0;
	info->var.yoffset = 0;
	info->var.bits_per_pixel = 32;
	/*
	 * BGRX in memory (red at byte 2), i.e. what simple-framebuffer exposed as
	 * "x8r8g8b8" and what the panel scans.
	 *
	 * gralloc.default derives the framebuffer format from red.offset
	 * (framebuffer.cpp: non-zero => BGRA_8888), and SwiftShader only renders
	 * straight into the display buffer when the EGL config's render target
	 * format equals the display format (Config.cpp: EGL_FRAMEBUFFER_TARGET_
	 * ANDROID). With BGRA reported here, SwiftShader's BGRA config matches and
	 * the whole chain stays BGRA end to end.
	 *
	 * The EDC bgr bit is *not* an alternative: turning it on with red@0 data
	 * inverted red and blue on screen (measured), so the main plane ignores it
	 * and the memory order has to match the panel.
	 */
	info->var.red.offset = 16;
	info->var.red.length = 8;
	info->var.green.offset = 8;
	info->var.green.length = 8;
	info->var.blue.offset = 0;
	info->var.blue.length = 8;
	info->var.transp.offset = 24;
	info->var.transp.length = 8;

	info->fbops = &hws_edc_fb_ops;
	info->flags = FBINFO_DEFAULT;

	/*
	 * Report what the bootloader left behind before touching anything.
	 * Nothing here runs without the block clock: an unclocked read is what
	 * killed v199.
	 */
	if (fb->clk) {
		ctl = readl(fb->edc + EDC_CH2_CTL);
		disp = readl(fb->edc + EDC_DISP_CTL);
		scan = readl(fb->edc + EDC_CH2L_ADDR);

		dev_info(&pdev->dev, "hwsedcfb: before: scan=%#x ch2_ctl=%#x (pixfmt=%u bgr=%u en=%u) disp_ctl=%#x\n",
			 scan, ctl, (ctl & CH2_PIX_FMT_MASK) >> CH2_PIX_FMT_SHIFT,
			 !!(ctl & CH2_BGR), !!(ctl & CH2_EN), disp);

		/* Keep the current buffer if it already lives in our region. */
		if (scan >= fb->fb_phys && scan < fb->fb_phys + size &&
		    !((scan - fb->fb_phys) % fb->stride))
			info->var.yoffset = (scan - fb->fb_phys) / fb->stride;
		else
			info->var.yoffset = 0;

		if (bgr < 0)
			fb->bgr = !!(ctl & CH2_BGR);
	} else {
		info->var.yoffset = 0;
	}

	ret = register_framebuffer(info);
	if (ret)
		goto err_free;

	if (fb->clk) {
		hws_edc_set_scanout(fb, fb->fb_phys +
				    (phys_addr_t)fb->stride * info->var.yoffset);

		ctl = readl(fb->edc + EDC_CH2_CTL);
		disp = readl(fb->edc + EDC_DISP_CTL);
		dev_info(&pdev->dev, "hwsedcfb: after: scan=%#x ch2_ctl=%#x (pixfmt=%u bgr=%u en=%u) disp_ctl=%#x\n",
			 readl(fb->edc + EDC_CH2L_ADDR), ctl,
			 (ctl & CH2_PIX_FMT_MASK) >> CH2_PIX_FMT_SHIFT,
			 !!(ctl & CH2_BGR), !!(ctl & CH2_EN), disp);
	}
	dev_info(&pdev->dev, "hwsedcfb: %ux%u, %u buffers of %u bytes at %pa, bgr=%u\n",
		 width, height, HWS_FB_BUFFERS, fb->stride * height,
		 &fb->fb_phys, fb->bgr);

	INIT_DELAYED_WORK(&fb->stat_work, hws_edc_stat_work);
	schedule_delayed_work(&fb->stat_work,
			      msecs_to_jiffies(HWS_STAT_PERIOD_MS));
	platform_set_drvdata(pdev, fb);
	return 0;

err_free:
	framebuffer_release(info);
	kfree(fb);
	return ret;
}

static int hws_edc_remove(struct platform_device *pdev)
{
	struct hws_edc_fb *fb = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&fb->stat_work);
	unregister_framebuffer(fb->info);
	if (fb->clk)
		clk_disable_unprepare(fb->clk);
	framebuffer_release(fb->info);
	kfree(fb);
	return 0;
}

static const struct of_device_id hws_edc_of_match[] = {
	{ .compatible = "hisilicon,hi3620-edc-fb" },
	{ }
};
MODULE_DEVICE_TABLE(of, hws_edc_of_match);

static struct platform_driver hws_edc_driver = {
	.probe = hws_edc_probe,
	.remove = hws_edc_remove,
	.driver = {
		.name = "hwsedcfb",
		.of_match_table = hws_edc_of_match,
	},
};
builtin_platform_driver(hws_edc_driver);

MODULE_DESCRIPTION("Hi3620 EDC framebuffer with page flipping (hws10101u)");
MODULE_LICENSE("GPL v2");
