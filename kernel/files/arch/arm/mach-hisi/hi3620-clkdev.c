/*
 * Legacy clkdev aliases for the Hi3620 (K3V2) display clocks
 *
 * The vendor 3.0.8 clock driver registered its clocks under clkdev names
 * with a NULL device id ("clk_edc0", "clk_ldi0", ...), and the display
 * drivers ported from that tree still call clk_get(NULL, "<vendor name>").
 *
 * The mainline clock driver (drivers/clk/hisilicon/clk-hi3620.c) registers
 * the same clocks under mainline names and without any clkdev alias, so
 * clk_get(NULL, "<vendor name>") would return -ENOENT.  Register the
 * vendor names as aliases here rather than changing the clock driver or
 * the consumers.
 *
 * clk_get(NULL, con_id) ends up in clk_get_sys(NULL, con_id) ->
 * clk_find(NULL, con_id) (drivers/clk/clkdev.c:134, clk_get() at :169),
 * which only walks the clkdev table.  clk_register_clkdev(clk, alias, NULL)
 * creates exactly the "con_id only" lookup entry that path needs.
 *
 * arch_initcall, not late_initcall: the K3 display platform devices are
 * created from device_initcall context (k3_board.c, k3_fb.c and the panel
 * driver), which runs before late_initcall.  The clocks themselves are
 * registered by CLK_OF_DECLARE() during of_clk_init(), before any
 * initcall, so they are already present here.
 */

#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/init.h>
#include <linux/kernel.h>

struct hi3620_clk_alias {
	const char *alias;	/* name used by the K3 display drivers */
	const char *name;	/* name registered by clk-hi3620.c */
};

/*
 * Every entry below maps the vendor clock to the mainline clock that
 * drives the same register field.  Vendor register addresses are all
 * relative to REG_BASE_SCTRL, offset 0xFC802000
 * (s10fhd/arch/arm/mach-k3v2/include/mach/platform.h:401), the same page
 * the mainline "clock@0" node maps.  Each alias points at the outermost
 * clock of the chain (mux -> divider -> gate) so that
 * clk_prepare_enable() reaches the gate and clk_set_rate() reaches the
 * divider.
 *
 * Vendor "clksel_mask"/"clkdiv_mask" values use the HIWORD write-enable
 * convention: the upper 16 bits are the write-enable mask and the real
 * field lives at __ffs(mask) - 16 (k3v2_clocks_ops.c:447).  The divider
 * register therefore holds "divisor - 1", which is what clk_divider does
 * without CLK_DIVIDER_ONE_BASED.
 *
 * CS or ES?  The vendor tree builds both tables and picks one at boot
 * from the chip id parsed out of the "boardid=" command line
 * (board-k3v2oem1.c:2490-2500, common.c:2074-2088,
 * include/mach/boardid.h:17-18: 0x36200110 = CS "mass-produced chip",
 * 0x36200100 = DI/ES "design-in chip").  It is not a CONFIG symbol and
 * has nothing to do with hw_version (common.c:2133-2184).  The display
 * register fields are bit-for-bit identical in both tables
 * (k3v2_clocks_cs.c:475-485,584-586,627-633,753-755 vs
 * k3v2_clocks_es.c:431-436,522-524,588-606,646-664), so these aliases
 * are valid on either variant.  Values were taken from the CS table,
 * which is what a mass-produced S10-101u uses; still to be confirmed on
 * hardware.
 *
 *	clk_edc0  : EN_REG1(0x30) bit8 gate, DIV_REG5(0x114) div bits0..5,
 *		    sel bit22 -> low select bit 6
 *		    k3v2_clocks_cs.c:627-633
 *		    mainline: edc0_mux -> edc0_div -> edc0_clk (gate)
 *
 *	clk_edc1  : EN_REG1 bit10 gate, DIV_REG6(0x118) div bits0..5,
 *		    sel 0xC00000 (vendor 2 bits; mainline models bit 6 only)
 *		    k3v2_clocks_cs.c:584-586
 *		    mainline: edc1_mux -> edc1_div -> edc1_clk (gate)
 *
 *	clk_ldi0  : EN_REG1 bit9 gate, DIV_REG5 div bits7..12,
 *		    sel 0x60000000 -> low select bits 13..14
 *		    k3v2_clocks_cs.c:475-482
 *		    mainline: ldi0_mux -> ldi0_div -> ldi0_clk (gate)
 *
 *	clk_ldi1  : EN_REG1 bit11 gate, DIV_REG6 div bits8..13,
 *		    sel 0xC0000000 -> low select bits 14..15
 *		    k3v2_clocks_cs.c:483-485
 *		    mainline: ldi1_mux -> ldi1_div -> ldi1_clk (gate)
 *
 *	clk_g2d   : EN_REG1 bit2 gate, DIV_REG3(0x10c) sel 0x200000
 *		    -> low select bit 5 (vendor divider bits16..20 is not
 *		    modelled)
 *		    k3v2_clocks_cs.c:753-755
 *		    mainline: g2d_mux -> g2d_clk (gate)
 *
 *	clk_pwm0  : EN_REG2(0x40) bit7 enable, DIV_REG1(0x104) sel
 *		    0x4000000 -> low bit 10, parent CLKIN_RF32K
 *		    k3v2_clocks_cs.c:526-529
 *		    mainline: pwmclk0 @0x40 bit7, parent pwm0_mux @0x104 bit10
 *		    (clk-hi3620.c:186 and :121)
 *
 *	clk_dphy0 : EN_REG1 bit15, parent CLKIN_SYS = 26MHz
 *		    k3v2_clocks_cs.c:599-607
 *		    mainline: dphy0_clk @0x30 bit15, parent osc26m
 *		    (clk-hi3620.c:178, "osc26m" = 26MHz at :84)
 *
 *	clk_dphy2 : EN_REG1 bit17, parent CLKIN_SYS = 26MHz
 *		    k3v2_clocks_cs.c:593-595
 *		    mainline: dphy2_clk @0x30 bit17, parent osc26m
 *		    (clk-hi3620.c:180)
 *
 * EDC/LDI now have the full chain, so clk_set_rate() programs the vendor
 * divider and clk_prepare_enable() really gates/ungates the block.  G2D
 * has only the gate: its vendor divider at DIV_REG3(0x10c) bits16..20
 * (k3v2_clocks_cs.c:755) is intentionally not modelled, so a G2D rate
 * request only reaches g2d_mux/pll and may fail.
 *
 * "clk_edc0_rst" is deliberately absent: it is not a clock at all but a
 * reset pulse sequence (k3v2_clocks_cs.c:636-696) with no mainline
 * counterpart, so k3_fb.c has to cope with not finding it.
 */
static const struct hi3620_clk_alias hi3620_clk_aliases[] __initconst = {
	{ "clk_edc0",	"edc0_clk"	},
	{ "clk_edc1",	"edc1_clk"	},
	{ "clk_ldi0",	"ldi0_clk"	},
	{ "clk_ldi1",	"ldi1_clk"	},
	{ "clk_g2d",	"g2d_clk"	},
	{ "clk_pwm0",	"pwmclk0"	},
	{ "clk_dphy0",	"dphy0_clk"	},
	{ "clk_dphy2", 	"dphy2_clk" 	},
	{ "clk_wd", 	"wd_clk" 	},
	/* USB: the DWC2 gadget code looks these up by mainline name. */
	{ "usbphy_clk",	"usbphy_clk"	},
	{ "usb2dvc_clk", "usb2dvc_clk"	},
};

static int __init hi3620_clkdev_init(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(hi3620_clk_aliases); i++) {
		const struct hi3620_clk_alias *a = &hi3620_clk_aliases[i];
		struct clk *clk = __clk_lookup(a->name);
		int ret;

		if (!clk) {
			pr_warn("hi3620-clkdev: %s not registered, alias %s skipped\n",
				a->name, a->alias);
			continue;
		}

		ret = clk_register_clkdev(clk, a->alias, NULL);
		if (ret)
			pr_warn("hi3620-clkdev: failed to add alias %s -> %s: %d\n",
				a->alias, a->name, ret);
	}

	return 0;
}
arch_initcall(hi3620_clkdev_init);
