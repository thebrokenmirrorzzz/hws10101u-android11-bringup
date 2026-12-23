/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * K3v2 (Hi3620) holding pen for secondary CPUs.
 *
 * The BootMonitor in the shipped firmware does not know mainline's per-core
 * jump registers. It reads the entry address from SCTRL+0x314 and releases a
 * parked core on SGI 1, so every secondary starts here and spins until
 * pen_release names it. The final branch must stay PC-relative: secondaries
 * run with the MMU off at the physical address.
 */
#include <linux/linkage.h>
#include <asm/assembler.h>

	.text
	.arm

ENTRY(k3v2_secondary_startup)
	mrc	p15, 0, r0, c0, c0, 5
	and	r0, r0, #15
	adr	r4, 1f
	ldmia	r4, {r5, r6}
	sub	r4, r4, r5
	add	r6, r6, r4
pen:	ldr	r7, [r6]
	cmp	r7, r0
	bne	pen

	/*
	 * Released: secondary_stack now holds this core's SVC stack.
	 */
	b	secondary_startup

1:	.long	.
	.long	pen_release
ENDPROC(k3v2_secondary_startup)
