/*
 * Hi3620/K3V2 复位
 *
 * 主线 drivers/power/reset/hisi-reboot.c 是 platform 驱动，匹配
 * "hisilicon,sysctrl"；但 hi3620.dtsi 把这个节点放在 amba 总线下
 * （system-controller@802000，带 ranges/reg），of_platform_populate 会为
 * 它建 amba_device 而不是 platform_device，因此 hisi-reboot 永远不 probe，
 * arm_pm_restart 一直是 NULL —— panic 后 emergency_restart() 什么都不做，
 * 设备就停在死循环里，看起来像“没重启”。
 *
 * 这里直接按厂商 3.0.8 的实现补上：
 *   s10fhd/arch/arm/mach-k3v2/pm.c:297-306
 *     reboot_board(): 往 SCTRL + 0x004 反复写 0xdeadbeef，直到 SoC 复位。
 * 物理地址 REG_BASE_SCTRL = 0xFC802000（mach/platform.h:401），
 * 与 hisilicon.c 里 hi3620_map_io() 建立的静态映射
 * 0xFC802000 -> 0xFE802000 一致，可以直接用该虚拟地址写。
 */

#include <linux/clk.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/notifier.h>

#include <asm/processor.h>
#include <asm/system_misc.h>

#define HI3620_SCTRL_PHYS	0xfc802000
#define SCTRL_SCSYSSTAT		0x004

/* 厂商 pm.c:287  SECRAM_RESET_ADDR = REG_BASE_PMUSPI + (0x87 << 2) */
#define HI3620_PMUSPI_PHYS	0xfcc00000
#define SECRAM_RESET_OFF	(0x87 << 2)

/* 厂商 pm.c:314-323 k3v2_map[] 里的复位原因码 */
#define RESET_REASON_COLDBOOT	0x10
#define RESET_REASON_BOOTLOADER	0x01
#define RESET_REASON_RECOVERY	0x02

static void __iomem *secram;
static struct clk *wd_clk;
static void __iomem *wd_base;
static void __iomem *wd_sctrl;

#define HI3620_WD_PHYS	0xfca04000
#define WDTLOAD		0x000
#define WDTCONTROL	0x008
#define WDTINTCLR	0x00c
#define WDTLOCK		0xc00
#define WDTLOCK_ALLWEN	0x1acce551
#define WDT_INTEN	BIT(0)
#define WDT_RESEN	BIT(1)

#define WDTVALUE	0x004
#define WDTRIS		0x010
#define WDTMIS		0x014

/*
 * 把 WDT 的现状打到屏幕上，然后彻底关掉。
 *
 * 背景：3.18 里 CONFIG_WATCHDOG 没有开，没有任何驱动去喂这个硬件看门狗，
 * 而厂商 hisik3_wdt.c 的默认超时只有 10 秒（DEFAULT_TIMEOUT）。只要
 * bootloader 把它留着在跑，内核就会在固定时间后被强制复位，和
 * panic= 之类的设置完全无关。
 *
 * 输出 ctrl 里 WDT_RESEN(bit1) 表示复位使能，value 是当前倒计数值，
 * 用 value / 32kHz 可以算出还剩多少秒。
 */
static void hi3620_wdt_dump_and_disarm(void __iomem *base, const char *tag)
{
	u32 lock, load, val, ctrl, ris, mis;

	if (!base)
		return;

	lock = readl_relaxed(base + WDTLOCK);
	load = readl_relaxed(base + WDTLOAD);
	val  = readl_relaxed(base + WDTVALUE);
	ctrl = readl_relaxed(base + WDTCONTROL);
	ris  = readl_relaxed(base + WDTRIS);
	mis  = readl_relaxed(base + WDTMIS);

	pr_emerg("hi3620: [%s] WDT lock=%08x load=%08x value=%08x ctrl=%08x ris=%08x mis=%08x\n",
		 tag, lock, load, val, ctrl, ris, mis);

	writel_relaxed(WDTLOCK_ALLWEN, base + WDTLOCK);
	writel_relaxed(0, base + WDTCONTROL);
	writel_relaxed(0xffffffff, base + WDTLOAD);
	writel_relaxed(1, base + WDTINTCLR);
	writel_relaxed(0, base + WDTLOCK);

	pr_emerg("hi3620: [%s] WDT disarmed, ctrl now %08x\n",
		 tag, readl_relaxed(base + WDTCONTROL));
}

static void hi3620_watchdog_arm_secs(u32 secs)
{
	u32 rate = 32000;
	u32 load = rate * secs;

	if (!wd_base || IS_ERR_OR_NULL(wd_clk))
		return;
	if (clk_prepare_enable(wd_clk))
		return;
	writel_relaxed(WDTLOCK_ALLWEN, wd_base + WDTLOCK);
	writel_relaxed(load, wd_base + WDTLOAD);
	writel_relaxed(1, wd_base + WDTINTCLR);
	writel_relaxed(WDT_INTEN | WDT_RESEN, wd_base + WDTCONTROL);
	writel_relaxed(0, wd_base + WDTLOCK);
	pr_emerg("hi3620: watchdog armed for %u seconds\n", secs);
}

static void hi3620_watchdog_panic(void)
{
	hi3620_watchdog_arm_secs(5);
}

static int hi3620_panic_notifier(struct notifier_block *nb,
		unsigned long event, void *data)
{
	hi3620_watchdog_panic();
	return NOTIFY_DONE;
}

static struct notifier_block hi3620_panic_nb = {
	.notifier_call = hi3620_panic_notifier,
};

void hi3620_restart(enum reboot_mode mode, const char *cmd)
{
	unsigned long num = RESET_REASON_COLDBOOT;

	pr_emerg("hi3620: restart (mode=%d cmd=%s)\n", mode, cmd ? cmd : "none");

	/*
	 * 厂商 _k3v2oem1_reset()（pm.c:341-378）按命令字选复位原因写入
	 * SECRAM（k3v2_map[]：bootloader=0x01、recovery=0x02，其余按
	 * coldboot 0x10 处理），再调 reboot_board() 写 SCSYSSTAT。原因码
	 * 不对时 bootloader 拿不到目标模式，reboot bootloader 只会冷启动。
	 */
	if (cmd && !strcmp(cmd, "bootloader"))
		num = RESET_REASON_BOOTLOADER;
	else if (cmd && !strcmp(cmd, "recovery"))
		num = RESET_REASON_RECOVERY;

	if (secram)
		writel_relaxed(num, secram + SECRAM_RESET_OFF);

	if (!wd_sctrl)
		wd_sctrl = ioremap(HI3620_SCTRL_PHYS, 0x1000);

	/*
	 * 双保险：先武装硬件 watchdog（2 秒后强制复位），再进入厂商的
	 * SCSYSSTAT 写死循环。只要其中一条通路有效，设备就会重启，
	 * ramoops 里的日志才有机会被读出来。
	 */
	hi3620_watchdog_arm_secs(2);

	/* 与厂商 reboot_board()（pm.c:297-306）相同：写死循环直到复位发生 */
	if (wd_sctrl) {
		while (1) {
			writel_relaxed(0xdeadbeef, wd_sctrl + SCTRL_SCSYSSTAT);
			barrier();
			cpu_relax();
		}
	}
}

/*
 * 供 boottest 之类需要“先武装 watchdog 再主动 panic”的路径调用。
 * 必须在 arch_initcall 之后使用。
 */
void hi3620_arm_watchdog(void)
{
	hi3620_watchdog_arm_secs(5);
}

static int wd_test_arm;

static int __init hi3620_wd_test_setup(char *str)
{
	wd_test_arm = 1;
	return 1;
}
__setup("hi3620_wd_test", hi3620_wd_test_setup);

static int __init hi3620_restart_init(void)
{
	void __iomem *wd;
	extern void k3fb_smp_count(int value);

	k3fb_smp_count(100);		/* entered */
	secram = ioremap(HI3620_PMUSPI_PHYS, 0x1000);
	k3fb_smp_count(101);		/* secram mapped */
	wd_sctrl = ioremap(HI3620_SCTRL_PHYS, 0x1000);
	k3fb_smp_count(102);		/* sctrl mapped */

	/*
	 * 尽早看一眼硬件看门狗：如果 bootloader 留着它在跑，内核会在
	 * 固定的十几秒后被强制复位，跟 panic 设置毫无关系。这里只做
	 * ioremap 和寄存器读写，不依赖 clk 框架，所以可以放得很早。
	 */
	wd = ioremap(HI3620_WD_PHYS, 0x1000);
	k3fb_smp_count(103);		/* watchdog mapped */
	hi3620_wdt_dump_and_disarm(wd, "early");
	k3fb_smp_count(104);		/* watchdog disarmed */
	if (wd)
		iounmap(wd);
	k3fb_smp_count(105);		/* watchdog unmapped */

	/*
	 * 5.4 起 arm_pm_restart 不再导出（arch/arm/kernel/setup.c 里是
	 * static __arm_pm_restart，只从 mdesc->restart 赋值）。复位钩子因此
	 * 挂在 hisilicon.c 的 DT_MACHINE_START 上，这份 init 只负责尽早
	 * ioremap SECRAM、 disarm 看门狗并注册 panic notifier。
	 */

	return 0;
}
early_initcall(hi3620_restart_init);

static int __init hi3620_wd_init(void)
{
	wd_base = ioremap(HI3620_WD_PHYS, 0x1000);
	wd_clk = clk_get(NULL, "clk_wd");
	if (IS_ERR(wd_clk)) {
		pr_warn("hi3620: watchdog clock unavailable: %ld\n", PTR_ERR(wd_clk));
		wd_clk = NULL;
	}

	/* 时钟到齐后再确认一次，确保 early_initcall 那次没被门控吞掉 */
	if (wd_base && !wd_test_arm)
		hi3620_wdt_dump_and_disarm(wd_base, "arch");

	/*
	 * panic 时武装 5 秒硬件看门狗，本来是给"看不到屏幕、只能靠
	 * ramoops 取日志"那套用的。现在屏幕已经能显示 fbcon 日志，这个
	 * 通知反而会把 panic 信息在 5 秒后冲掉，所以只在显式要求
	 * hi3620_wd_test 时才挂。
	 */
	if (wd_test_arm) {
		atomic_notifier_chain_register(&panic_notifier_list,
					       &hi3620_panic_nb);

		pr_emerg("hi3620: wd_test armed at arch_initcall (wd=%p clk=%p)\n",
			 wd_base, wd_clk);
		/* 20 秒：给显示驱动足够时间初始化，之后再复位以便取 ramoops */
		hi3620_watchdog_arm_secs(20);
	}

	return 0;
}
arch_initcall(hi3620_wd_init);

