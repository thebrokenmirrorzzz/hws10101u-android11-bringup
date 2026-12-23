/*
 * 早期显示探针 / bootloader framebuffer 地址捕获
 *
 * 目的：
 *   1. 在 early_initcall 读取 EDC0 通道地址寄存器，拿到 bootloader 真正
 *      在扫描的 framebuffer 物理地址（不再猜 0x37100000 之类的常量）；
 *   2. 该地址直接交给 k3_fb 驱动使用，保证驱动画的正是屏幕正在扫描的
 *      那块内存；
 *   3. cmdline 带 k3fbprobe 时，额外用纯色闪烁三次，作为"内核已启动"的
 *      肉眼可见信号。
 *
 * 寄存器来源：drivers/video/fbdev/k3/edc_reg.h
 *   EDC_CH1L_ADDR_OFFSET = 0x04
 *   EDC_CH2L_ADDR_OFFSET = 0x24
 * EDC0 物理基址 0xFA202000（k3_regs.h，厂商 mach/platform.h REG_BASE_EDC0）。
 *
 * 已实测：纯色闪烁可见，说明内核能跑到 early_initcall，且该地址有效。
 */

#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/timer.h>
#include <linux/workqueue.h>

#define K3_EDC0_PHYS		0xFA202000UL
#define EDC_CH1L_ADDR_OFFSET	0x04
#define EDC_CH1_CTL_OFFSET	0x18
#define EDC_CH2L_ADDR_OFFSET	0x24
#define EDC_CH2_CTL_OFFSET	0x38
#define EDC_DISP_CTL_OFFSET	0x94

/*
 * EDC 通道控制寄存器里的 BGR 位（CHx_CTL bit19）。厂商 3.18 的
 * k3_fb_set_par() 给出的映射是：
 *   var->red.offset  == 0  （内存 R,G,B,A） -> bit19 = 1  （EDC_BGR）
 *   var->blue.offset == 0  （内存 B,G,R,A） -> bit19 = 0  （EDC_RGB）
 *
 * 实测：v121 把这个位从 bootloader 的 0 强改成 1，屏幕颜色一点没变，
 * 说明这条 EDC 通道的扫描顺序并不跟着这个位走（或者需要 cfg-ok 锁存）。
 * 因此不去动它，只记录原值；gralloc 那边按面板实际的 BGR 顺序做 R/B
 * 交换（内存 B,G,R,A，与这个位的 0 一致）。
 */
#define EDC_CTL_BGR_BIT		19

#define K3_FB_LEN		0x2328000UL	/* 1920*1200*4*4 */
#define K3_FB_W			1920
#define K3_FB_H			1200
#define K3_FB_STRIDE		(K3_FB_W * 4)

/* 只接受落在 DRAM 且 16 字节对齐的候选地址，避免写坏寄存器空间 */
#define K3_FB_ADDR_MIN		0x30000000UL
#define K3_FB_ADDR_MAX		0x40000000UL

/*
 * bootloader 交接时 EDC 通道里的 framebuffer 物理地址。
 * k3_fb.c 通过它取得真正的 framebuffer 基址。
 */
unsigned long k3_boot_fb_addr;
unsigned long k3_boot_fb_addr_ch1;

/*
 * 为 1 时表示“保留 bootloader 已经调好的显示配置”：驱动不改 EDC/LDI
 * 时钟分频、不重跑 MIPI-DSI/PHY 初始化、不重做面板上电，只把 EDC 通道
 * 地址指到我们的 framebuffer。用于验证显示通路本身是否可用。
 */
int k3_keep_boot_display;

static int k3fbprobe_enabled;

static int __init k3fbprobe_setup(char *str)
{
	k3fbprobe_enabled = 1;
	return 1;
}
__setup("k3fbprobe", k3fbprobe_setup);

static int __init k3keepboot_setup(char *str)
{
	k3_keep_boot_display = 1;
	return 1;
}
__setup("k3keepboot", k3keepboot_setup);

static bool k3_fb_addr_ok(u32 addr)
{
	return addr >= K3_FB_ADDR_MIN && addr < K3_FB_ADDR_MAX &&
		!(addr & 0xF);
}

static void k3_fb_fill(void __iomem *base, u32 color)
{
	unsigned int y, x;
	u32 __iomem *row;

	for (y = 0; y < K3_FB_H; y++) {
		row = (u32 __iomem *)((char __iomem *)base + y * K3_FB_STRIDE);
		for (x = 0; x < K3_FB_W; x++)
			writel_relaxed(color, &row[x]);
	}
}

static void k3_fb_blink(u32 addr, int steps)
{
	void __iomem *fb;
	u32 colors[3] = { 0xffff0000, 0xff00ff00, 0xff0000ff };
	int i;

	fb = ioremap_wc(addr, K3_FB_LEN);
	if (!fb) {
		pr_err("k3fbprobe: ioremap failed for 0x%08x\n", addr);
		return;
	}

	pr_emerg("k3fbprobe: blinking at 0x%08x\n", addr);

	for (i = 0; i < steps; i++) {
		k3_fb_fill(fb, colors[i % 3]);
		mdelay(500);
	}

	iounmap(fb);
}

/*
 * 把 framebuffer 物理地址"报"到屏幕上
 *
 * 已确认的事实：
 *   - 早期能往 bootloader 的 framebuffer 里画彩色，屏幕能显示；
 *   - CPU 一直活着（彩带颜色连续循环 12 秒）；
 *   - 所有 initcall 级别都能画上颜色（一闪而过），之后画面才变黑。
 *
 * 因此黑屏最可能是：这块 framebuffer 没有被内核保留，被页分配器当成
 * 普通内存清零了。要保留它，先得知道它的物理地址。
 *
 * 编码方式：把地址的高 12 位（bit31..20，即 1MiB 粒度）拆成 4 个 3 位
 * 符号，每个符号用一整屏颜色表示，1 秒一个，中间黑屏 400ms：
 *
 *   符号 0 白   1 黄   2 绿   3 青   4 蓝   5 品红   6 红   7 灰
 *
 * 用户依次报出 4 个颜色，即可反推出 framebuffer 所在区间，例如
 *   红 绿 蓝 白  => 6,2,4,0 => 0x6 << 9 | 0x2 << 6 | 0x4 << 3 | 0x0
 */
static const u32 k3fb_sym_color[8] = {
	0xffffffff, 0xffffff00, 0xff00ff00, 0xff00ffff,
	0xff0000ff, 0xffff00ff, 0xffff0000, 0xff808080,
};

static void k3fb_solid(u32 color)
{
	void __iomem *fb;
	int y;
	unsigned int x;
	u32 __iomem *row;

	if (!k3_boot_fb_addr)
		return;

	fb = ioremap_wc((u32)k3_boot_fb_addr, K3_FB_LEN);
	if (!fb)
		return;

	for (y = 0; y < K3_FB_H; y++) {
		row = (u32 __iomem *)((char __iomem *)fb + y * K3_FB_STRIDE);
		for (x = 0; x < K3_FB_W; x++)
			writel_relaxed(color, &row[x]);
	}

	iounmap(fb);
}

/*
 * 在 framebuffer 上留 8 条彩虹横条，之后不再碰它。
 * 用来区分「内容被清掉 / 显示被关掉」和「根本没画上」。
 */
static void k3fb_bars_hold(void)
{
	static const u32 colors[8] = {
		0xffffffff, 0xffffff00, 0xff00ff00, 0xff00ffff,
		0xff0000ff, 0xffff00ff, 0xffff0000, 0xff000000,
	};
	void __iomem *fb;
	unsigned int y, x, band;
	u32 __iomem *row;

	if (!k3_boot_fb_addr)
		return;

	fb = ioremap_wc((u32)k3_boot_fb_addr, K3_FB_LEN);
	if (!fb)
		return;

	for (y = 0; y < K3_FB_H; y++) {
		band = (y * 8) / K3_FB_H;
		row = (u32 __iomem *)((char __iomem *)fb + y * K3_FB_STRIDE);
		for (x = 0; x < K3_FB_W; x++)
			writel_relaxed(colors[band], &row[x]);
	}

	iounmap(fb);
}

static int k3fb_addr_enabled;

static int __init k3fbaddr_setup(char *str)
{
	k3fb_addr_enabled = 1;
	return 1;
}
__setup("k3fbaddr", k3fbaddr_setup);

static void k3fb_show_addr(void)
{
	u32 addr = (u32)k3_boot_fb_addr;
	int i;

	for (i = 0; i < 4; i++) {
		u32 sym = (addr >> (29 - 3 * i)) & 0x7;

		pr_emerg("k3fbaddr: symbol %d = %u\n", i, sym);
		k3fb_solid(k3fb_sym_color[sym]);
		mdelay(1000);
		k3fb_solid(0xff000000);
		mdelay(400);
	}

	pr_emerg("k3fbaddr: encoded 0x%08x\n", addr);

	/*
	 * 最后留一张 8 条彩虹横条，不做任何清屏。
	 * 之后如果屏幕自己变黑，说明内容被清掉或显示被关掉，而不是"没画上"。
	 */
	k3fb_bars_hold();
}

/*
 * 持续换色计数测试
 *
 * 目的：判断显示到底是在哪一刻死掉的。
 *
 * 实测结论链（都是硬件观察得来的）：
 *   1. early_initcall 能往 bootloader 的 framebuffer 里画，屏幕能看到；
 *   2. 同步循环画 12 秒期间颜色一直在变，说明 CPU 和显示都活着；
 *   3. 一旦同步循环结束、init 线程继续跑 initcall，屏幕立刻变黑；
 *   4. 七级 initcall marker 全部能画上（一闪而过），之后仍然是黑。
 *
 * 因此黑屏只可能来自两件事之一：
 *   (a) 初始化的某个环节把显示通路（EDC/LDI/DSI/面板电源）关掉了；
 *   (b) EDC 从 CH2 切到了 CH1，而我们只往 CH2 写过。
 *
 * 本测试同时打掉这两点：
 *   - 用内核定时器每秒换一次全屏颜色，不阻塞 init 线程，所以 initcall
 *     会正常往下跑，黑掉的时刻就是"凶手"运行的时刻；
 *   - 每一轮同时写 CH1L 和 CH2L 两块地址，即使 EDC 切换通道也照样有色。
 *
 * 判读：
 *   颜色一直换到第 120 秒 => 整个启动过程中显示都是活的，问题只在 fbcon；
 *   换到第 N 秒变黑并再也不变 => 第 N 秒运行的代码关掉了显示，按时间二分；
 *   换了少数几次就黑、之后又零星闪 => 被别的驱动间歇性抢占了通道。
 *
 * 用法：cmdline 加 k3fbcnt
 */
static int k3fb_cnt_enabled;

static int __init k3fbcnt_setup(char *str)
{
	k3fb_cnt_enabled = 1;
	return 1;
}
__setup("k3fbcnt", k3fbcnt_setup);

#define K3FB_CNT_ROUNDS	120

static const u32 k3fb_cnt_color[8] = {
	0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff,
	0xffffff00, 0xff00ffff, 0xffff00ff, 0xff808080,
};

static struct timer_list k3fb_cnt_timer;
static void __iomem *k3fb_cnt_base;
static void __iomem *k3fb_cnt_base_ch1;
static int k3fb_cnt_round;

static void k3fb_cnt_tick(struct timer_list *unused)
{
	u32 color = k3fb_cnt_color[k3fb_cnt_round & 7];

	if (k3fb_cnt_base)
		k3_fb_fill(k3fb_cnt_base, color);
	if (k3fb_cnt_base_ch1)
		k3_fb_fill(k3fb_cnt_base_ch1, color);

	if (++k3fb_cnt_round < K3FB_CNT_ROUNDS) {
		mod_timer(&k3fb_cnt_timer, jiffies + HZ);
	} else {
		pr_emerg("k3fbcnt: %d rounds done\n", K3FB_CNT_ROUNDS);
	}
}

static void __init k3fb_cnt_start(void)
{
	if (!k3_boot_fb_addr)
		return;

	k3fb_cnt_base = ioremap_wc((u32)k3_boot_fb_addr, K3_FB_LEN);
	if (!k3fb_cnt_base) {
		pr_err("k3fbcnt: ioremap ch2 failed\n");
		return;
	}

	if (k3_boot_fb_addr_ch1 && k3_boot_fb_addr_ch1 != k3_boot_fb_addr)
		k3fb_cnt_base_ch1 = ioremap_wc((u32)k3_boot_fb_addr_ch1,
					       K3_FB_LEN);

	pr_emerg("k3fbcnt: ch2=0x%08lx ch1=0x%08lx\n",
		 k3_boot_fb_addr, k3_boot_fb_addr_ch1);

	timer_setup(&k3fb_cnt_timer, k3fb_cnt_tick, 0);
	mod_timer(&k3fb_cnt_timer, jiffies + HZ);
}

/*
 * 逐级 initcall 定位（带停留时间）
 *
 * 之前一版每个 initcall 级别只涂一次色、无延时，七级在微秒内跑完，屏幕
 * 只闪一下，读不出停在哪一级。这里每一级涂满全屏后 mdelay(3000)，
 * 停在原地 3 秒，肉眼可以直接数。
 *
 * 两个通道都涂：万一 EDC 已经切到 CH1，也能照常看见。
 *
 * 判读：屏幕上最后停留满 3 秒的那个颜色，就是内核最后到达的级别。
 *   白 core / 黄 postcore / 青 arch / 品红 subsys / 灰 fs /
 *   绿 device / 蓝 late / 橙 late_sync
 * 若最后的颜色之后立刻变黑，说明下一级把它关掉了。
 * 若最后停在橙色且一直不变，说明整个 initcall 流程都活着，问题在更后面。
 */
static int k3fb_mark_enabled;

static int __init k3fbmark_setup(char *str)
{
	k3fb_mark_enabled = 1;
	return 1;
}
__setup("k3fbmark", k3fbmark_setup);

static void __init k3fb_mark(u32 color)
{
	void __iomem *fb;

	if (!k3fb_mark_enabled || !k3_boot_fb_addr)
		return;

	fb = ioremap_wc((u32)k3_boot_fb_addr, K3_FB_LEN);
	if (fb) {
		k3_fb_fill(fb, color);
		iounmap(fb);
	}

	if (k3_boot_fb_addr_ch1 && k3_boot_fb_addr_ch1 != k3_boot_fb_addr) {
		fb = ioremap_wc((u32)k3_boot_fb_addr_ch1, K3_FB_LEN);
		if (fb) {
			k3_fb_fill(fb, color);
			iounmap(fb);
		}
	}

	pr_emerg("k3fbmark: color 0x%08x\n", color);
	mdelay(3000);
}

static int __init m_core(void)
{
	k3fb_mark(0xffffffff);
	return 0;
}
core_initcall(m_core);

static int __init m_postcore(void)
{
	k3fb_mark(0xffffff00);
	return 0;
}
postcore_initcall(m_postcore);

static int __init m_arch(void)
{
	k3fb_mark(0xff808080);
	return 0;
}
arch_initcall(m_arch);

static int __init m_subsys(void)
{
	k3fb_mark(0xff00ff00);
	return 0;
}
subsys_initcall(m_subsys);

static int __init m_fs(void)
{
	k3fb_mark(0xffff8000);
	return 0;
}
fs_initcall(m_fs);

static int __init m_device(void)
{
	k3fb_mark(0xff0000ff);
	return 0;
}
device_initcall(m_device);

static int __init m_late(void)
{
	k3fb_mark(0xff800080);
	return 0;
}
late_initcall(m_late);

static int __init m_late_sync(void)
{
	k3fb_mark(0xff800000);
	return 0;
}
late_initcall_sync(m_late_sync);

/*
 * 上一次开机的控制台日志（ramoops 黑匣子）
 *
 * 现在 USB 已经能枚举，但在打开核心中断后系统会在 pullup 之后无声停住，
 * 屏幕上看不到后续任何输出。pstore/ramoops 一直在把控制台内容写进
 * 0x3fb29000，所以在下次开机时把它挖出来打印，就能看到"究竟卡在哪一行"。
 *
 * persistent_ram 缓冲区头（drivers/staging/android/persistent_ram.h）：
 *     u32 sig;   必须等于 0x43474244 ("DBGC")
 *     u32 start; 环形缓冲区里最旧字节的位置
 *     u32 size;  已写入的总字节数
 *     data...
 *
 * cmdline: ramoops.mem_address=0x3fb29000 mem_size=0x100000
 *          record_size=0x40000 console_size=0x40000
 */
#define K3_RAMOOPS_PHYS	0x3fb29000UL
#define K3_RAMOOPS_SIZE	0x100000
#define K3_PRAM_SIG	0x43474244
#define K3_PRAM_CAP	0x40000
#define K3_PRAM_TAIL	2000

/*
 * 上一次启动的日志现在可以直接从 USB 串口看了，这里只是把旧 ramoops 区
 * 的尾巴按可打印字符倒出来，内容是二进制垃圾且会吃掉 2000 字节环形缓冲，
 * 所以改成默认关闭，需要时用 cmdline 的 k3lastlog 打开。
 */
static int k3lastlog_enabled;

static int __init k3lastlog_setup(char *str)
{
	k3lastlog_enabled = 1;
	return 1;
}
__setup("k3lastlog", k3lastlog_setup);

static void __init k3fb_dump_last_boot(void)
{
	void __iomem *base;
	char *out;
	int off;

	base = ioremap(K3_RAMOOPS_PHYS, K3_RAMOOPS_SIZE);
	if (!base)
		return;

	out = kmalloc(K3_PRAM_TAIL + 1, GFP_KERNEL);
	if (!out) {
		iounmap(base);
		return;
	}

	for (off = 0; off + 12 <= K3_RAMOOPS_SIZE; off += 4) {
		u32 start, size, total, n, begin, k;

		if (readl(base + off) != K3_PRAM_SIG)
			continue;

		start = readl(base + off + 4);
		size = readl(base + off + 8);
		if (start >= K3_PRAM_CAP || !size || size > K3_PRAM_CAP * 4)
			continue;

		total = size > K3_PRAM_CAP ? K3_PRAM_CAP : size;
		n = total > K3_PRAM_TAIL ? K3_PRAM_TAIL : total;
		begin = (start + total - n) % K3_PRAM_CAP;

		for (k = 0; k < n; k++) {
			u8 c = readb(base + off + 12 +
				     ((begin + k) % K3_PRAM_CAP));

			out[k] = (c >= 0x20 && c < 0x7f) ||
				 c == '\n' || c == '\t' ? c : '.';
		}
		out[n] = 0;

		pr_emerg("k3lastlog: zone 0x%05x total=%u bytes, tail:\n%s---\n",
			 off, total, out);
	}

	kfree(out);
	iounmap(base);
}

static int __init k3fbprobe_init(void)
{
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(110); }
	void __iomem *edc;
	u32 ch1, ch2, disp_ctl;
	u32 ch1_ctl, ch2_ctl, ch2_ctl_after;

	/*
	 * 先用上次从屏幕解出来的地址当缺省值，这样在还没读 EDC 之前就能
	 * 画第一屏，证明 early_initcall 真的执行到了。
	 */
	k3_boot_fb_addr = 0x38300000UL;

	k3fb_mark(0xffff00ff);		/* A: early_initcall 入口, 品红 3s */

	{ extern void k3fb_smp_count(int value); k3fb_smp_count(111); }
	edc = ioremap(K3_EDC0_PHYS, SZ_4K);
	if (!edc) {
		pr_err("k3fbprobe: cannot map EDC0\n");
		return 0;
	}

	{ extern void k3fb_smp_count(int value); k3fb_smp_count(112); }
	ch1 = readl(edc + EDC_CH1L_ADDR_OFFSET);
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(113); }
	ch2 = readl(edc + EDC_CH2L_ADDR_OFFSET);
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(114); }
	disp_ctl = readl(edc + EDC_DISP_CTL_OFFSET);
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(115); }

	ch1_ctl = readl(edc + EDC_CH1_CTL_OFFSET);
	ch2_ctl = readl(edc + EDC_CH2_CTL_OFFSET);
	/*
	 * 颜色：这个位实测不改变扫描顺序（v121 从 0 改成 1，屏幕颜色完全没变），
	 * 所以只把 bootloader 的原值打进日志，不写寄存器。像素顺序由 gralloc
	 * 的 R/B 交换负责（内存 B,G,R,A 对应这里的 0）。回读一次确认没被改。
	 */
	ch2_ctl_after = readl(edc + EDC_CH2_CTL_OFFSET);
	pr_emerg("k3fbprobe: EDC0 ch1_ctl=0x%08x ch2_ctl=0x%08x (bgr ch1=%d ch2=%d, untouched=0x%08x)\n",
		 ch1_ctl, ch2_ctl,
		 !!(ch1_ctl & (1u << EDC_CTL_BGR_BIT)),
		 !!(ch2_ctl & (1u << EDC_CTL_BGR_BIT)), ch2_ctl_after);

	pr_emerg("k3fbprobe: EDC0 ch1=0x%08x ch2=0x%08x dispctl=0x%08x\n",
		 ch1, ch2, disp_ctl);

	iounmap(edc);
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(116); }

	k3fb_mark(0xff00ffff);		/* B: 读完 EDC 寄存器, 青 3s */

	if (k3_fb_addr_ok(ch2)) {
		k3_boot_fb_addr = ch2;
	} else if (k3_fb_addr_ok(ch1)) {
		/* CH2 无效时退回 CH1 */
		k3_boot_fb_addr = ch1;
	}
	if (k3_fb_addr_ok(ch1))
		k3_boot_fb_addr_ch1 = ch1;

	pr_emerg("k3fbprobe: using bootloader fb 0x%08lx\n", k3_boot_fb_addr);

	{ extern void k3fb_smp_count(int value); k3fb_smp_count(117); }
	if (k3lastlog_enabled)
		k3fb_dump_last_boot();
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(118); }

	{ extern void k3fb_smp_count(int value); k3fb_smp_count(119); }
	if (k3fbprobe_enabled && k3_boot_fb_addr)
		k3_fb_blink((u32)k3_boot_fb_addr, 3);
	{ extern void k3fb_smp_count(int value); k3fb_smp_count(120); }

	if (k3fb_addr_enabled && k3_boot_fb_addr)
		k3fb_show_addr();

	if (k3fb_cnt_enabled)
		k3fb_cnt_start();

	return 0;
}
early_initcall(k3fbprobe_init);

/*
 * 启动后期再读一次 EDC，用来判断"屏幕黑掉"到底是显示控制器被改坏了，
 * 还是仅仅文字没画上去：和 early_initcall 那次的值对比即可。
 */
static int __init k3fb_edc_late_check(void)
{
	void __iomem *edc;
	u32 ch1, ch2, disp_ctl;

	if (!k3fbprobe_enabled)
		return 0;

	edc = ioremap(K3_EDC0_PHYS, SZ_4K);
	if (!edc)
		return 0;

	ch1 = readl(edc + EDC_CH1L_ADDR_OFFSET);
	ch2 = readl(edc + EDC_CH2L_ADDR_OFFSET);
	disp_ctl = readl(edc + EDC_DISP_CTL_OFFSET);
	iounmap(edc);

	pr_emerg("k3fbprobe: late EDC0 ch1=0x%08x ch2=0x%08x dispctl=0x%08x\n",
		 ch1, ch2, disp_ctl);
	return 0;
}
late_initcall(k3fb_edc_late_check);

/*
 * 晚期绘制测试（与 fbcon 完全无关）
 *
 * 目的：判断内核初始化到后期时，EDC 是否仍在扫描 bootloader 那块内存。
 * fbcon 是否画字、颜色是否正确，都会干扰判断，所以这里绕过 fbcon，
 * 直接往那段物理内存里画几条纯色横条，并重复几次覆盖掉可能的清屏。
 *
 *   能看到横条 => 显示通路在整个启动过程中都活着，问题只剩"文字颜色/格式"
 *   完全黑     => EDC/DSI 在内核后期被关掉了，与 fbcon 无关
 *
 * 用法：cmdline 加 k3fblate
 */
static int k3fblate_enabled;

static int __init k3fblate_setup(char *str)
{
	k3fblate_enabled = 1;
	return 1;
}
__setup("k3fblate", k3fblate_setup);

/* 延迟工作：持续重画彩条，用来判断显示是否在启动后期被关掉 */
static void k3_fb_bars(void __iomem *fb);
static void __iomem *k3fb_bar_base;
static struct delayed_work k3fb_bar_work;
static int k3fb_bar_count;

static void k3fb_bar_fn(struct work_struct *work)
{
	if (!k3fb_bar_base)
		return;

	k3_fb_bars(k3fb_bar_base);

	if (++k3fb_bar_count < 30) {
		schedule_delayed_work(&k3fb_bar_work, 2 * HZ);
	} else {
		pr_emerg("k3fblate: bar painting finished\n");
	}
}

static void k3_fb_bars(void __iomem *fb)
{
	u32 colors[8] = {
		0xffffffff, 0xffffff00, 0xff00ffff, 0xff00ff00,
		0xffff00ff, 0xffff0000, 0xff0000ff, 0xff000000,
	};
	unsigned int y, x, band;
	u32 __iomem *row;

	for (y = 0; y < K3_FB_H; y++) {
		band = (y * 8) / K3_FB_H;
		row = (u32 __iomem *)((char __iomem *)fb + y * K3_FB_STRIDE);
		for (x = 0; x < K3_FB_W; x++)
			writel_relaxed(colors[band], &row[x]);
	}
}

static int __init k3fblate_init(void)
{
	void __iomem *fb;
	int i;

	if (!k3fblate_enabled || !k3_boot_fb_addr)
		return 0;

	fb = ioremap_wc((u32)k3_boot_fb_addr, K3_FB_LEN);
	if (!fb) {
		pr_err("k3fblate: ioremap failed\n");
		return 0;
	}

	pr_emerg("k3fblate: painting bars at 0x%08lx\n", k3_boot_fb_addr);

	/* 画 5 次，间隔 1 秒，避免被某一次清屏掩盖 */
	for (i = 0; i < 5; i++) {
		k3_fb_bars(fb);
		msleep(1000);
	}

	/* 之后交给延迟工作继续画 60 秒，观察显示是否在中途被关掉 */
	k3fb_bar_base = fb;
	INIT_DELAYED_WORK(&k3fb_bar_work, k3fb_bar_fn);
	schedule_delayed_work(&k3fb_bar_work, 2 * HZ);

	return 0;
}
late_initcall(k3fblate_init);

/*
 * 背光独立测试
 *
 * 目的：区分"画面不再扫描"和"背光/面板电源被关掉"。这两种都表现为黑屏，
 * 但修法完全不同。
 *
 * 直接写 PWM0 寄存器把背光从暗到亮再到暗循环几次：
 *   PWM0 物理基址 0xFCA05000（厂商 mach/platform.h REG_BASE_PWM0）
 *   偏移 0x00 = 使能，0x08 = 分频，0x10 = 占空比
 *   来源：drivers/video/fbdev/k3/backlight_pwm.c:36-37,78-113
 *
 *   背光能看到明暗变化 => 面板和背光都活着，问题在 EDC/时钟/DDR 一侧
 *   背光毫无变化       => 面板电源或背光通路已经被关掉
 *
 * 用法：cmdline 加 k3bkl
 */
#define K3_PWM0_PHYS	0xFCA05000UL
#define PWM_EN_OFF	0x00
#define PWM_DIV_OFF	0x08
#define PWM_OUT_OFF	0x10
#define PWM_MAX_DIV	0xE0

static int k3bkl_enabled;

static int __init k3bkl_setup(char *str)
{
	k3bkl_enabled = 1;
	return 1;
}
__setup("k3bkl", k3bkl_setup);

static int __init k3bkl_init(void)
{
	void __iomem *pwm;
	int round, v;

	if (!k3bkl_enabled)
		return 0;

	pwm = ioremap(K3_PWM0_PHYS, SZ_4K);
	if (!pwm) {
		pr_err("k3bkl: cannot map PWM0\n");
		return 0;
	}

	pr_emerg("k3bkl: ramping backlight\n");

	writel_relaxed(1, pwm + PWM_EN_OFF);
	writel_relaxed(PWM_MAX_DIV, pwm + PWM_DIV_OFF);

	for (round = 0; round < 4; round++) {
		for (v = PWM_MAX_DIV; v > 0; v -= 8) {
			writel_relaxed(v, pwm + PWM_OUT_OFF);
			mdelay(40);
		}
		for (v = 0; v <= PWM_MAX_DIV; v += 8) {
			writel_relaxed(v, pwm + PWM_OUT_OFF);
			mdelay(40);
		}
	}
	writel_relaxed(PWM_MAX_DIV, pwm + PWM_OUT_OFF);

	iounmap(pwm);

	return 0;
}
late_initcall(k3bkl_init);

/*
 * hws10101u: SMP progress breadcrumbs on the bootloader framebuffer.
 *
 * Secondary-CPU bring-up runs before do_initcalls(), i.e. before the USB
 * gadget registers, so a hang there leaves no serial output at all and the
 * panel simply keeps the bootloader logo. Painting one stripe per completed
 * SMP step makes the hang point visible: the stripes on screen tell how far
 * the primary CPU got. The EDC scans this buffer in BGR order, so the colour
 * is passed already packed for that layout.
 */
#define K3_SMP_FB_PHYS	0x38300000UL
#define K3_SMP_FB_LEN	0x2328000UL
#define K3_SMP_STRIDE	7680UL

static void __iomem *k3_smp_fb;

void k3fb_smp_mark(int index, u32 bgr)
{
	int y, x;

	if (index < 0 || index > 20)
		return;

	if (!k3_smp_fb) {
		k3_smp_fb = ioremap_wc(K3_SMP_FB_PHYS, K3_SMP_FB_LEN);
		if (!k3_smp_fb)
			return;
	}

	for (y = 0; y < 48; ++y) {
		u32 *row = (u32 *)(k3_smp_fb +
				   (u32)(32 + index * 56 + y) * K3_SMP_STRIDE + 4UL * 32);
		for (x = 0; x < 480; ++x)
			writel(bgr, row + x);
	}
	mb();
}
EXPORT_SYMBOL_GPL(k3fb_smp_mark);

/*
 * hws10101u: binary initcall counter for the pre-SMP initcall hunt.
 *
 * The hang is inside do_pre_smp_initcalls(), where hundreds of initcalls run
 * back to back and the serial console does not exist yet. Ten 16x16 cells in
 * the top right encode the number of completed initcalls in binary (cell 0 is
 * the least significant bit, white = 1, dark grey = 0), refreshed every few
 * calls so reading the panel gives the exact stop index.
 */
void k3fb_smp_count(int value)
{
	int bit, x, y;

	if (!k3_smp_fb) {
		k3_smp_fb = ioremap_wc(K3_SMP_FB_PHYS, K3_SMP_FB_LEN);
		if (!k3_smp_fb)
			return;
	}

	for (bit = 0; bit < 10; ++bit) {
		u32 colour = (value & (1 << bit)) ? 0x00ffffff : 0x00202020;
		u32 *base = (u32 *)(k3_smp_fb + (u32)8 * K3_SMP_STRIDE +
				    4UL * (u32)(760 + bit * 28));
		for (y = 0; y < 16; ++y) {
			for (x = 0; x < 16; ++x)
				writel(colour, base + x);
			base = (u32 *)((char *)base + K3_SMP_STRIDE);
		}
	}
	mb();
}
EXPORT_SYMBOL_GPL(k3fb_smp_count);
