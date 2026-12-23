# Debug: display black screen

- session: display-black-screen
- project_root: `C:\Users\guduy\Documents\MyProject\MediaPad 10 FHD s10-101u`
- debug_evidence_dir: `C:\Windows\Temp\trae-debug\display-black-screen`
- log_path: `C:\Windows\Temp\trae-debug\display-black-screen\trae-debug-log-display-black-screen.ndjson`
- env_path: `C:\Windows\Temp\trae-debug\display-black-screen\display-black-screen.env`
- symptom: Linux 3.18 test image has backlight but no visible image or console.

## Hypotheses

1. `k3_fb` registers, but no initial EDC channel address/size/stride is programmed; panel/backlight can still turn on while EDC outputs blank data.
2. The EDC framebuffer physical address is wrong or the framebuffer mapping is invalid.
3. MIPI-DSI/PHY reaches panel power and backlight but does not reach video mode or PHY ready.
4. The EDC/LDI clocks are prepared but not actually enabled or configured at the required rate.
5. The framebuffer console never opens `fb0`, so no text reaches the display even if the display pipeline is alive.

## Evidence plan

Add only kernel instrumentation first. Capture probe, resume, first pan-display, EDC channel registers, MIPI transition, and clock state through the existing kernel log/pstore path. Apply a minimal fix only after the evidence identifies the failing stage.

## Runtime transport correction

The framebuffer is not a usable evidence transport because the display is black. The first ramoops attempt also lacked the required Linux 3.18 `ramoops.*` module parameters, so the DT reserved-memory node alone could not instantiate the driver. The current test image adds `ramoops.mem_address`, `mem_size`, `record_size`, and `console_size` parameters, plus a panic notifier that arms the Hi3620 hardware watchdog for a 5-second reset. The watchdog clock alias `clk_wd` is also registered.

## First-frame fix

The K3 EDC resume path now programs the first framebuffer before enabling EDC: physical address derived from `fb_info`, stride, 1920x1200 size, pixel format, BGR mode, channel enable, then EDC enable/config-ok. The kernel and test image rebuilt successfully.

## Control experiment: independent watchdog reset

User reports the same flicker/corruption then black, and no automatic reboot. The previous reset path depended on the panic notifier, which is a weak link. A control experiment now arms the Hi3620 hardware watchdog directly inside `hi3620_restart_init()` (arch_initcall) when cmdline contains `hi3620_wd_test`, with a 20 second timeout and no disarming. `boottest_panic` now also arms the watchdog directly before `panic()`.

Interpretation:
- Device reboots by itself within ~20s => kernel definitely ran to arch_initcall and the watchdog reset channel works.
- Device never reboots => either the watchdog programming is wrong or the kernel never reaches arch_initcall.

The same defect `HI3620_SCTRL_VIRT` was a virtual address being passed to `ioremap()` in the restart path; it is now `HI3620_SCTRL_PHYS` (0xfc802000).

## Result: watchdog control test failed

The device never rebooted with `hi3620_wd_test`, so either the watchdog register programming is wrong or the kernel never reaches arch_initcall. No conclusion can be drawn from that run alone.

## Next probe: screen as an indicator

Because neither UART nor pstore is proven reachable, the next image uses the panel itself as output. At `early_initcall`, `k3_fbpaint.c` now:

1. reads `EDC0 + 0x04` (CH1L address), `EDC0 + 0x24` (CH2L address), and `EDC0 + 0x94` (DISP_CTL) - values the bootloader already programmed;
2. validates the address is inside DRAM and 16-byte aligned;
3. fills that address with red/green/blue in sequence, 500 ms each, 9 steps.

`CONFIG_FB_K3V2` is disabled for this run so no driver touches the display afterwards, and `hi3620_wd_test`/`boottest_panic` are removed so the observation is not cut short.

Interpretation:
- Solid red/green/blue blinking => kernel reaches `early_initcall` and the bootloader framebuffer address is known.
- No change at all => kernel does not reach `early_initcall`, or EDC is already stopped.

## Result: screen indicator PASSED

The panel showed solid red/green/blue alternation, then stopped. This confirms:

- Hypothesis 2 is CONFIRMED: the hardcoded framebuffer base `0x37100000` was wrong. The address read back from `EDC0 + 0x24` (CH2L) is the memory the panel actually scans.
- The kernel reaches `early_initcall`; the earlier "no reboot" result must be attributed to the watchdog/restart path, not to a dead kernel.

## Fix: use the bootloader-programmed framebuffer address

`k3_fbpaint.c` now stores the address read from EDC into `k3_boot_fb_addr`, and `k3_fb.c` uses it as `fix.smem_start` for fb0 instead of the constant. The hardcoded value remains only as a fallback. `CONFIG_FB_K3V2` is enabled again and `k3fbprobe` stays in cmdline so the three blinks still confirm the early path before fbcon takes over.

## Result: address fix alone not enough

Three blinks appeared, then the screen went black with no text. The address is correct, so the driver's own reconfiguration of EDC/LDI/DSI is what kills the output. Most likely cause: `clk_set_rate()` on `edc0_clk` / `ldi0_clk` changes the divider that the bootloader had set, so EDC output goes out of step; and `mipi_dsi_on()` re-runs the whole DSI/PHY init.

## keep-boot mode

Added cmdline flag `k3keepboot`. When set:

- `clk_set_rate()` for edc0 and ldi0 is skipped entirely, so divider values stay as the bootloader left them;
- the unblank path for fb0 skips `edc_fb_resume()` and the whole `pdata->on()` chain, so no DSI/PHY re-init and no panel power cycle;
- only the EDC channel registers are updated: CH2 and CH1 both point at the framebuffer address, with stride/size/pixel format/enable, then `cfg_ok`.

Also switched the framebuffer pixel format from RGBA8888 to XRGB8888 so text is not blended away by a zero alpha channel.

## keep-boot mode, second iteration: zero register writes

Writing EDC channel registers in keep-boot mode still produced a black screen. The likely reason is that the driver enabled the other plane (CH1) with reset/default state, or that `fb_blank(POWERDOWN)` ran `pdata->off()` and switched off the panel/backlight while keep-boot never re-initializes it.

Changes:

- keep-boot unblank path now performs **no EDC register writes at all**; it only marks the panel as powered and returns;
- `edc_fb_pan_display()` returns immediately in keep-boot mode, so fbcon's pan/var updates cannot reprogram the channel;
- the POWERDOWN/default branch of `k3_fb_blank_sub()` is ignored in keep-boot mode, so the panel and backlight are never switched off.

The framebuffer address is the one the bootloader programmed, and fbcon draws straight into that memory, so the panel should show text without any EDC change.

## keep-boot zero-write result: still black

Zero EDC register writes still ended in a black screen after the three blinks. That means the black is not caused by our channel programming. The memory that was blue after the blink became black, so something cleared it - most plausibly fbcon taking over the console, which also means the display pipeline and our mapping are both working.

To separate "pipeline died" from "text color invisible", a fbcon-independent late probe was added: `late_initcall` painting eight color bars into the same physical framebuffer, repeated five times one second apart. If bars appear, the pipeline is alive for the whole boot and only text rendering/color is wrong. If nothing appears, EDC/DSI is switched off late in boot.

## Result: late bars never appeared

Three blinks appeared, then black, and the late `late_initcall` color bars never showed. So the display stops scanning our buffer somewhere between `early_initcall` and `late_initcall`, even with zero EDC register writes from the keep-boot path. Hypothesis 1 (only a missing first frame) is therefore rejected; the pipeline is being shut down or disturbed by something else during boot.

## A/B test: k3 driver fully disabled

`CONFIG_FB_K3V2` is now disabled for the next image. `k3_board.c`, `k3_fb.c`, the panel driver, PWM backlight and all clock/prepare calls therefore never run. Only two things remain:

- `early_initcall`: read the bootloader EDC address and blink three times;
- `late_initcall`: paint eight color bars five times, one second apart.

Interpretation:
- Bars appear => the display survives the whole boot without our driver, so the k3 driver is what shuts it down, and the fix is to stop reconfiguring clocks/DSI.
- No bars => the driver is not the cause; something else (clock gating, PMIC rail, or the blink itself) breaks the pipeline.

## Result: bars still missing with k3 driver disabled

No color bars even with `CONFIG_FB_K3V2=n`, so the k3 driver is not what kills the display. Two kernel-wide cleanups run near the end of boot and can shut a bootloader-initialized display down:

1. `clk_disable_unused()` at `late_initcall_sync` - disables every clock the kernel thinks is unused, including the EDC/LDI/MIPI gates the bootloader turned on;
2. `regulator_init_complete()` at `late_initcall_sync` - disables regulators that were on at boot but have no enabled consumer, which cuts the panel rail.

Both run right after `late_initcall`, which matches "bars never visible".

Changes:
- cmdline adds `clk_ignore_unused`, so unused clocks are no longer gated;
- the `lcdio-vcc` regulator node gets `regulator-boot-on` and `regulator-always-on`, so the panel rail stays powered;
- the bar painting is no longer a one-shot: a `delayed_work` repaints the bars every 2 seconds for about 60 seconds, so a late clear cannot hide the result.

## Result: still no bars after clock/regulator protection

`clk_ignore_unused`, `regulator-always-on` and 60 seconds of repeated bar painting still produced no bars after the three blinks. So the stop is not caused by the k3 driver, not by unused-clock gating, and not by the panel regulator being cut.

Remaining ambiguity: the screen may be black because the image pipeline stopped, or because the backlight/panel supply stopped. The next image adds an independent backlight ramp (`k3bkl`) that writes PWM0 registers directly and sweeps brightness four times.

Interpretation:
- Backlight visibly ramps => panel and backlight are alive; the failure is on the EDC/clock/DDR side.
- No backlight change => panel power or the backlight path is already off.

## Result: backlight does not respond either

Writing PWM0 registers produced no visible brightness change. Since the backlight is still lit but ignores PWM writes, the PWM block itself is likely clock-gated too, so this test cannot separate panel power from pipeline power. What it does show is that two independent peripherals (EDC output and PWM0) become unresponsive after `early_initcall`, which points at a shared clock or power domain being shut off.

## Visual progress bar to time the failure

A `timer_list` started at `early_initcall` now clears the screen and then fills two rows every 100 ms with a hue that changes every 8 steps, completing the 1200-row panel in 60 seconds. The last visible fill height therefore maps directly to how long after `early_initcall` the display died, which identifies the boot phase responsible.

## Result: even the top of the progress bar is missing

After the three blinks the screen is uniformly black, so the full-screen black clear in `k3fb_progress_start()` was displayed but the first 100 ms timer tick was not. The display therefore dies within about 100 ms of `early_initcall` returning.

That reframes the whole problem: the kernel most likely panics or oopses almost immediately after `early_initcall`, and the screen simply freezes on the last frame we painted. That also explains the long-standing "never reboots": `arm_pm_restart` was installed at `arch_initcall`, which runs *after* `core_initcall`/`postcore_initcall`, so at panic time the hook was still NULL and `emergency_restart()` did nothing.

## Fix: install the restart hook at early_initcall

- `arm_pm_restart` is now set from an `early_initcall`, which only needs `ioremap`, so it is registered immediately after the display probe;
- the watchdog mapping, clock lookup and panic notifier moved to a separate `arch_initcall` that no longer blocks the reset hook;
- the restart handler now arms the hardware watchdog for 2 seconds before entering the vendor's `SCSYSSTAT` write loop, so two independent reset paths are tried;
- cmdline adds `panic=5` so a panic reboots five seconds later.

If the kernel really does panic early, the device should now reset and the ramoops buffers should be readable from Android.

## Result: no reset even with the hook installed at early_initcall

`panic=5` plus an `arm_pm_restart` installed at `early_initcall` still produced no reboot. Combined with the fact that adb never enumerates, the most likely explanation is not a panic but a **hang**: a hung kernel never calls `emergency_restart()`, so no reset path can fire, and the screen simply keeps showing the last frame we painted (the black clear).

That also explains why the progress bar never drew a single row and why PWM writes did nothing - the kernel stopped executing.

## Bisect experiment: minimal kernel

New script `re/mk_minboot.sh` builds `platform-tool/boot_318_min.img` with `MMC`, `USB`, `USB_SUPPORT`, `PHY_HI3620_USB`, `REGULATOR`, `FB`, `FB_K3V2`, `FB_SIMPLE`, `FRAMEBUFFER_CONSOLE` and `VT` all disabled, keeping only clocks, GIC, timers and the display probes. The saved full `.config` is restored right after packaging.

Interpretation:
- Progress bar fills the screen => the kernel survives initcalls without those subsystems, so the hang is inside one of them.
- Progress bar still stops immediately => the hang is in core code or the display really does die.

## Result: minimal kernel behaves identically

Disabling MMC, USB, PHY, regulator, pinctrl, FB and VT changed nothing: three blinks, then black. So neither the k3 driver nor any of those subsystems is responsible, and the failure sits in core code or in the display path itself.

## Synchronous band test (no timer dependency)

The previous bar test relied on a `timer_list`, which would also stay silent if the kernel hung. To remove that variable, the probe now paints eight horizontal color bands synchronously at `early_initcall`, 150 ms apart, repeating ten rounds (about 12 s). No timer, no interrupt, no workqueue.

Interpretation:
- Bands keep cycling => the kernel keeps executing and framebuffer writes keep reaching the panel; the earlier black must come from something that runs after `early_initcall` but does not block the CPU.
- Bands stop after N bands => the CPU or the display stops at about N times 150 ms after `early_initcall`, and the band index gives the timing.

## Result: bands appeared, then froze, then black at 12 s

All eight bands appeared, the picture then stayed static, and the screen went black at about 12 seconds - exactly when the synchronous 10-round loop finishes and the init thread resumes running initcalls. Two conclusions:

- the display pipeline and framebuffer writes are genuinely alive after `early_initcall`, so hypothesis "display never worked" is rejected;
- the static picture was an artefact of the same palette being used every round, so it does not prove the CPU stopped.

## Next: per-round palette offset plus `idle=poll`

Two changes to separate "CPU stopped" from "display switched off when initcalls resume":

1. the band palette is offset by the round index, so every round looks different and any continued execution is visible;
2. cmdline adds `idle=poll`, so the CPU never enters WFI even after the loop. If the SoC's idle path is what gates the EDC/bus clocks, the picture should now survive past the loop.

Interpretation:
- colours keep cycling for 12 s and then the picture survives => the display dies only when the CPU idles, i.e. a clock/bus gating problem in the idle path;
- colours keep cycling for 12 s and then it goes black anyway => some initcall after `early_initcall` switches the display off;
- colours stop changing => the CPU really stops executing.

## Result: CPU alive for the whole 12 s, display dies when initcalls resume

Colours kept cycling for the full 12 seconds, so the CPU never stopped. The screen went black exactly when the synchronous loop returned and the init thread continued with the remaining initcall levels. `idle=poll` was already in the cmdline, so this is not a CPU-idle clock gating effect: an initcall switches the display off.

## Next: one colour per initcall level

The band loop is replaced by seven markers, one per initcall level, each filling the whole screen with a distinct colour and no delay:

| level | colour |
| --- | --- |
| core | red |
| postcore | green |
| arch | blue |
| subsys | yellow |
| fs | magenta |
| device | cyan |
| late | white |

The last colour visible on screen identifies the level where the display stops working. If the screen stays blue (the last blink colour), the display already died at `core_initcall`.

progress_status: awaiting_addr_colour_report

## Result: markers flashed by too fast to read

The seven per-level markers all ran within a few microseconds, so the screen only produced one extra flash on top of the three blinks, then went black. That still proves every initcall level can write to the framebuffer - the black screen comes afterwards.

## Next: report the framebuffer address in colour, and keep the allocator away

Two changes in this image (`boot_318_fbtest.img`):

1. `k3fbaddr` - after the three blinks, the bootloader framebuffer address is encoded into four full-screen colours, 1 s each with a 400 ms black gap, and afterwards eight rainbow bands are left on screen and never repainted.

   | symbol | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
   | --- | --- | --- | --- | --- | --- | --- | --- | --- |
   | colour | white | yellow | green | cyan | blue | magenta | red | grey |

   `sym_i = (addr >> (29 - 3*i)) & 7`, `addr_high12 = sym0<<9 | sym1<<6 | sym2<<3 | sym3`, address = `addr_high12 << 20`.

2. `mem=768M` - the kernel now only uses `0x00000000..0x30000000`. Everything above (where the bootloader framebuffer and the GPU pmem region live) is outside kernel memory, so the buddy allocator cannot hand it out or clear it, regardless of whether the `no-map` reserved-memory carve-out is honoured on 3.18.

Interpretation of the next run:

- rainbow bands stay on screen => the framebuffer was being clobbered by kernel allocations; keep `mem=768M` and continue with the real display driver;
- bands appear, then the screen goes black again => the memory is not the problem, something after `late_initcall` switches the display off (EDC/LDI/DSI reset or panel power), and the next step is to bisect that.

## Result: address decoded, rainbow bands appeared then went black

The three blinks came out red / green / blue, so the pixel order is plain RGB and the colour values are being written as expected.

Address symbols: **yellow, red, white, cyan** = `1, 6, 0, 3`.

```
0x383 = 0011 1000 0011
        001  110  000  011
        黄   红   白   青
```

So `k3_boot_fb_addr = 0x38300000` (912 MiB). That is not the `0x37100000` predicted from the vendor pmem layout - the bootloader is using a buffer further up, still inside the `gpu-pmem@34f00000` 91 MB carve-out (`0x34f00000..0x3c128000`).

The eight rainbow bands appeared top-to-bottom, and the screen went black the moment the full picture was complete. Because `mem=768M` already keeps the buddy allocator away from everything above `0x30000000`, hypothesis "kernel allocations clear the framebuffer" is **REJECTED**. The black screen arrives exactly when the init thread resumes running initcalls.

Two remaining explanations:

- **(a)** some initcall turns the display pipeline off (EDC/LDI/DSI/panel power);
- **(b)** the EDC flips from CH2 to CH1, and only CH2 was ever written.

## Next: 1 Hz colour counter on both channels

`k3fbcnt` starts a kernel timer in `early_initcall` that repaints the whole screen once per second for 120 s, and it writes **both** `0x38300000` (CH2L) and the CH1L address every round. The init thread is never blocked, so initcalls run normally while the counter keeps going.

Interpretation:

- colours keep changing for the full 120 s => the display survived the entire boot and only fbcon is broken;
- colours stop at second N and never return => the code that runs at second N killed the display; bisect from there;
- a few changes, then black, then an occasional flash => something else keeps stealing the channel.

progress_status: awaiting_boot_phy_state

## Result: the core is driving the PHY, the host still sees nothing

```
pcgctl=a80a4000
```

Only the hardware status feedback bits are set:

| bit | field | meaning |
| --- | --- | --- |
| 31 | `IF_DEV_MODE` | core is in device mode |
| 29:28 | `P2HD_PRT_SPD` | 01 = high speed |
| 27:26 | `P2HD_DEV_ENUM_SPD` | 01 = high speed |
| 19 | `MAX_TERMSEL` | **TermSelect asserted: core wants the D+ pull-up** |
| 18:17 | `MAX_XCVRSELECT` | 01 = high speed |

All my control bits (`STOPPCLK`, `GATEHCLK`, `PWRCLAMP`, `RSTPDWNMODULE`, `PHY_IN_SLEEP`) read back as 0, so the PHY is out of low-power state and the core is actively asking for a high-speed term selection.

Yet `gintsts` never shows `USBRST`. The host is not responding to a pull-up the core believes it enabled. That leaves two possibilities:

- the PICO PHY is not actually powered/clocked at the analog side, so `TermSelect` in never reaches the pins;
- or our PHY reset sequence destroys a configuration the bootloader had set up.

Since fastboot enumerates over the same cable and connector, the second is worth ruling out first.

## Next: capture bootloader PHY state and offer an A/B switch

Two additions, both diagnostic:

1. before touching anything, dump the PHY/SCTRL registers the bootloader left behind:

   ```
   dwc2-hi3620: boot phy sctrl[30]=... [50]=... [8c]=... [a4]=... pctrl[40]=... [44]=... [1f4]=...
   ```

2. a new `k3usbkeep` cmdline option that leaves the PHY completely untouched and only enables the clock. Comparing the default image against `k3usbkeep` will tell whether our reset sequence is the fault.

This image runs the default path (full reset). The register dump is the new evidence to collect.


## Result: no host event at all

Six samples, all identical:

```
gintsts=04000020 gotgctl=04c900c0 dctl=00000000
```

`0x04000020` is only bit 5 `NPTXFEMP` plus bit 26 `PTXFEMP` - both are idle FIFO flags. `USBRST` (bit 12) and `ENUMDONE` (bit 13) never appear, so the host never began a reset. The D+ pull-up is not being driven in reality even though the core believes it is connected.

## Root cause found: PHY is still powered down

The 3.18 s3c-hsotg gadget driver never writes `PCGCTL`. Vendor `dwc_otg_core_dev_init()` starts device initialisation with:

```c
/* Restart the Phy Clock */
DWC_WRITE_REG32(core_if->pcgcctl, 0);
```

`PCGCTL` holds all the PHY low-power controls:

| bit | name |
| --- | --- |
| 0 | `STOPPCLK` |
| 1 | `GATEHCLK` |
| 2 | `PWRCLMP` |
| 3 | `RSTPDWNMODULE` |
| 6 | `PHY_IN_SLEEP` |

Leaving those set keeps the PICO PHY asleep, so it never produces the 60 MHz UTMI clock nor enables the D+ pull-up. Every core register still reads back correct, which is exactly the symptom observed.

## Next: clear PCGCTL before configuring the device

`s3c_hsotg_core_init()` now writes `PCGCTL = 0` for Hi3620 just before programming `GUSBCFG`, matching the vendor sequence. The 3 s `GINTSTS` watch now also prints `pcgctl` so the PHY power state is visible.

Expected on success: `pcgctl=00000000` and `USBRST` appearing in `gintsts`.


## Result: PHY clock is correct, core state is correct, host still silent

```
dwc2-hi3620: phy clk enabled, rate=12000000
dwc2-hi3620: pullup gotgctl=04c900c0 dctl=00000000 dcfg=00040000 gusbcfg=40001407 hwcfg4=fff00060
```

The 12 MHz reference is running and every visible core field is right:
high speed, 8-bit UTMI, forced peripheral, B session valid, soft-connect cleared.

So the failure is below the databook-visible layer. Two candidates remain:

- the PICO PHY never produces its 60 MHz UTMI clock / never enables its D+ pull-up;
- the data pair is not actually routed to this controller.

Both are distinguishable from `GINTSTS`: a host that sees the pull-up always issues a bus reset.

## Next: watch GINTSTS for 3 s after connect

`pullup(1)` now polls for 3 s and prints six emergency lines:

```
dwc2-hi3620: gintsts=... gotgctl=... dctl=...
```

Decoding:

| observation | meaning |
| --- | --- |
| `gintsts` bit 12 (`USBRST`) appears | host saw the device; the fault is above PHY |
| bit 13 (`ENUMDONE`) appears | enumeration completed, so the host should list a COM port |
| both stay 0 for 3 s | nothing reached the host: PHY output or D+/D- routing is dead |


## Result: every core register is already correct

The pullup dump:

```
gotgctl=04c900c0 dctl=00000000 dcfg=00040000 gusbcfg=40001407 hwcfg4=fff00060
```

decoded against this tree's `hw.h`:

| register | field | value | verdict |
| --- | --- | --- | --- |
| gotgctl | BSESVLD (19) | 1 | VBus seen |
| gotgctl | CONID_B (16) | 1 | B-device connector |
| gotgctl | BVALIDOVEN/VAL (6/7) | 1/1 | override active |
| dctl | SFTDISCON (1) | 0 | core is connected |
| dcfg | DevSpd (1:0) | 0 | high speed |
| gusbcfg | PHYSEL (6) | 0 | HS PHY, not FS |
| gusbcfg | ULPI_UTMI_SEL (4) | 0 | UTMI+ |
| gusbcfg | PHYIF (3) | 0 | 8-bit |
| gusbcfg | SRPCAP/HNPCAP (8/9) | 0/0 | matches vendor |
| gusbcfg | FORCEDEVMODE (30) | 1 | peripheral forced |

The controller believes it is connected at high speed over an 8-bit UTMI PHY. So the remaining suspect is the PHY itself: the PICO PHY cannot produce its 60 MHz UTMI clock unless its 12 MHz reference is actually running.

That reference was never enabled through the clock framework - only the SCTRL gate bit was poked, which does not program the `usbphy_clk -> rclk_pico -> hsic_div` mux/divider chain.

## Next: enable usbphy_clk properly

`hi3620_usb_phy_enable()` now does `clk_get(NULL, "usbphy_clk")` + `clk_prepare_enable()` and prints the resulting rate:

```
dwc2-hi3620: phy clk enabled, rate=12000000
```

clkdev aliases for `usbphy_clk` and `usb2dvc_clk` were added so the lookup resolves.

Expected rate is 12 MHz. If the log shows a different rate or `no usbphy_clk`, the clock tree is the bug rather than the PHY tuning.


## Result: switch pins set, but the host still sees nothing

The GPIO switch now succeeds, yet Windows reports no new device. The switch only routes the data lines to the AP controller; it does not make the core pull up D+.

`s3c_hsotg_core_init()` does clear `DCTL.SFTDISCON` at its end, so soft-connect is not the blocker. The likely blocker is `GOTGCTL.BSESVLD`: the PHY's VbusValid input is not visible to the core on this board, so the controller stays in "no B session" and never drives the D+ pull-up.

## Next: force BVALID and dump the connect registers

`pullup(1)` now overrides a valid B session:

```c
GOTGCTL |= BVALIDOVEN | BVALIDOVVAL;   /* bits 6 and 7 */
```

and then prints, at emergency level:

```
dwc2-hi3620: pullup gotgctl=... dctl=... dcfg=... gusbcfg=... hwcfg4=...
```

Each field answers one question:

| field | bit to check | meaning |
| --- | --- | --- |
| `gotgctl` | 19 (`BSESVLD`) | was VBus ever detected by the core |
| `gotgctl` | 6/7 | the forced B-session override took effect |
| `dctl` | 1 (`SFTDISCON`) | 0 means the core is connected |
| `dcfg` | 0..1 (`DevSpd`) | 0 = high speed |
| `gusbcfg` | 3 (`PHYIF`) | 0 = 8-bit UTMI, 1 = 16-bit |
| `hwcfg4` | 4..5 (`UTMIWidth`) | the width the silicon actually implements |


## Result: direct PL061 GPIO switch succeeded

The next image printed the emergency line twice:

```
dwc2-hi3620: USB switch set to AP device mode
dwc2-hi3620: USB switch set to AP device mode
```

This confirms the direct PL061 register writes succeeded for the three vendor switch pins. The first print is during DWC2/PHY bring-up; the second is during gadget pull-up/bind. The previous `-EPROBE_DEFER` and invalid GPIO errors are gone.

Other conclusions remain valid:

- the watchdog registers are all zero and are not resetting the board;
- EDC is scanning framebuffer `0x38300000`;
- `panic=0` leaves the complete root-fs panic on screen;
- DWC2/g_serial can now reach the correct AP device switch path.

## Next: check host-side ACM enumeration

Leave the tablet stopped at the panic screen, reconnect the USB data cable, and inspect Windows Device Manager for `USB Serial Device (COMx)`, `Linux USB Serial Gadget`, CDC ACM, or an unknown USB device. Once the host sees the gadget, the next step is to mirror printk into the USB serial stream.

## Result: emergency console works; GPIO provider still defers

The `loglevel=1` image produced the expected emergency-only output:

- WDT is all zero and stays disarmed;
- EDC is scanning framebuffer `0x38300000`;
- the root-fs panic is visible and the device stays stopped.

The USB lines were not visible because they are normal `info/warn` level, not because the controller necessarily failed.

The previous detailed USB output showed the core and `g_serial` were alive, but the GPIO consumer API still returned `-EPROBE_DEFER` for all three switch pins. The helper continued into invalid writes, so it could never select the AP device path.

## Next: bypass GPIO provider probe with direct PL061 access

The vendor pins map to PL061 blocks:

- GPIO82: `0xFC810000`, bit 2;
- GPIO145: `0xFC818000`, bit 1;
- GPIO21: `0xFC808000`, bit 5.

The DWC2 gadget path now writes the PL061 mask-addressed data register and direction register directly, using the vendor device-mode values `0/1/0`. It reports success only if all three direct mappings succeed.

The rebuilt image is ready. With `loglevel=1`, a successful switch will print the emergency line:

```
dwc2-hi3620: USB switch set to AP device mode
```


## Result: `loglevel=0` hid the console

The previous image showed nothing. `loglevel=0` was too aggressive for this old 3.18 console path and suppressed all visible output. It has been changed to `loglevel=1`, which keeps emergency-level messages and panic output while filtering ordinary LDO/MMC/network noise.

The new image keeps `panic=0`, `console=tty0`, and `consoleblank=0`, so the final panic should remain visible without the screen being flooded.


## Result: GPIO framework is present, but its three providers were disabled

The new log changed the failure from `-ENOSYS` to `-EPROBE_DEFER` (`-517`):

```
gpio2 request failed: -517
gpio145 request failed: -517
gpio21 request failed: -517
gpio_direction_output_raw: invalid GPIO
```

This means GPIOLIB is now working, but the providers for the requested lines were still disabled in the base DTS:

- GPIO21 -> `gpio2` (`gpio@808000`)
- GPIO82 -> `gpio10` (`gpio@810000`)
- GPIO145 -> `gpio18` (`gpio@818000`)

The board DTS now overrides all three to `status = "okay"`. The switch helper also no longer prints a false success: it checks both `gpio_request()` and `gpio_direction_output()` and reports configuration failure if either step fails.

The rebuilt image is ready. A successful boot should show no GPIO request/direction errors; only then can the USB cable reach the AP DWC2 device path.


## Result: DWC2 and g_serial are healthy; GPIO support was missing

The screen log proves the USB controller itself is working:

- `regs ..., irq 84`
- `EPs: 15, dedicated fifos, 3584 entries in SPRAM`
- `g_serial ready`
- `bound driver g_serial`

The only failure was:

```
dwc2-hi3620: gpio82 request failed: -38
dwc2-hi3620: gpio145 request failed: -38
dwc2-hi3620: gpio21 request failed: -38
```

`-38` is `-ENOSYS`, not `-EBUSY`: the 3.18 image had `CONFIG_GPIOLIB` disabled, so the GPIO API was a stub. The previous "USB switch set" message was therefore misleading; no pin was actually changed.

A second issue was found at the same time: `s3c_hsotg_init()` overwrote the earlier Hi3620 8-bit UTMI setting with hard-coded `GUSBCFG_PHYIF16`. Both are now fixed:

- `CONFIG_GPIOLIB=y`, `CONFIG_GPIO_PL061=y`;
- GPIO82/145/21 can now select the vendor AP-device path;
- the later DWC2 initialization preserves `hsotg->phyif` and forced peripheral mode.

The rebuilt image is ready for the next enumeration test.


## Result: no USB enumeration

The PC showed no new device. The DWC2/g_serial image built, but the vendor board has an additional USB switch path that was not present in the first attempt. The FSA880 device-mode values are:

- GPIO82 `SWITCH_OUT5V_GPIO`: 0
- GPIO145 `SWITCH_AP5V_GPIO`: 1
- GPIO21 `SWITCH_USB_ID_GPIO`: 0

The vendor `HID_AS_DEVICE = 0x0a` path drives exactly those values before calling `k3v2_otg_id_status_change(USB_CONNECT)`. The initial 3.18 image never touched them, so the external USB switch could remain on the host/other path even though the DWC2 core was configured as peripheral.

## Next: force the physical USB switch to AP device mode

The DWC2 gadget probe now requests/drives GPIO82/145/21 to `0/1/0` before PHY setup, then logs:

```
dwc2-hi3620: USB switch set to AP device mode
```

The rebuilt image is ready. If Windows still sees nothing, the next evidence needed is the screen line around `dwc2-hi3620` and whether the panel shows a DWC2 probe error (`Bad value`, missing IRQ/clock/supply, or core reset timeout).


## USB logging path: first bring up the physical gadget

The display is now a reliable panic console (`panic=0`, `nosmp`). The next channel is USB device mode, not the existing EHCI host node.

Vendor facts collected from the 3.0.8 tree:

- DWC OTG/device controller: `0xFD240000`, 256 KiB register bank, IRQ GIC SPI 52 = Linux IRQ 84.
- PHY interface: UTMI+ 8-bit, not HSIC/ULPI.
- SCTRL: DVC reset bit 17 and DVC-PHY reset bit 28 at `+0xA4`; PICO PHY reset bit 24 at `+0x8C`; clocks DVC `+0x50 bit17`, PICO `+0x30 bit24`.
- PCTRL tuning: `0xFCA09040`, `0xFCA09044`, `0xFCA091F4` with the S10 values from `hiusb_android.c`.
- USB supplies: vendor `usb20-vcc` is HI6421 LDO4, `usbphy-vcc` is LDO8.

The first USB image now includes:

1. A `hisilicon,hi3620-dwc2` peripheral DT node at `0xfd240000`, IRQ 84, `usb2dvc_clk`, and `dr_mode = "peripheral"`.
2. Hi3620 PHY reset/clock/tuning code in the 3.18 DWC2 gadget driver.
3. USB LDO4/LDO8 DT nodes and DWC2 supply names.
4. `USB_DWC2_PERIPHERAL`, `USB_GADGET`, CDC ACM and `g_serial` enabled.
5. Hi3620 forced device mode and a CS-chip FIFO layout based on the vendor 2.94a values.

The image is built successfully. This phase intentionally tests **USB enumeration first**; `g_serial` creates `/dev/ttyGS0`, but it does not yet mirror printk automatically. Once the PC sees the ACM device, the next change will bridge the kernel console to the USB serial transport.


## Root cause of every spontaneous reboot: `panic=-1` means "reboot immediately"

`kernel/panic.c` in this tree:

```c
if (panic_timeout > 0) {
	/* wait panic_timeout seconds */
}
if (panic_timeout != 0) {
	emergency_restart();          /* -1 is not 0, so this runs */
}
```

In 3.18 `panic` is a `core_param`, so `panic=-1` sets `panic_timeout = -1`, which skips the delay but still calls `emergency_restart()`. Only `panic=0` skips the restart altogether.

So the sequence of runs makes sense:

- `panic=5` -> panic, wait 5 s, `emergency_restart()` -> `hi3620_restart()` -> SoC reset;
- `panic=-1` -> panic, `emergency_restart()` **immediately** -> that is why the reboot arrived earlier after the change;
- `panic=0` -> panic, no restart, the machine hangs and the text stays.

The panic notifier fix and the WDT dump were both correct but irrelevant to this symptom.

Also worth remembering for later: `CONFIG_PANIC_ON_OOPS=y`, `CONFIG_BOOTPARAM_HUNG_TASK_PANIC=y`, `CONFIG_BOOTPARAM_SOFTLOCKUP_PANIC=y`, so any oops, hung task or soft lockup also ends in a panic.

## Next: `panic=0`

Nothing else changed. The kernel should now stop at the panic and leave the message on the panel.


## Reboot audit

Every path that can reset this SoC, and its state after this round:

| # | path | reachable? | status |
| --- | --- | --- | --- |
| 1 | `arm_pm_restart = hi3620_restart`, called from `emergency_restart()` | only when `panic_timeout > 0`, or from `kernel_restart()` in userspace | NOT reachable: `panic=-1` and there is no userspace |
| 2 | panic notifier arms the watchdog for 5 s | was registered unconditionally | FIXED: registered only with `hi3620_wd_test` |
| 3 | Linux watchdog subsystem | `CONFIG_WATCHDOG` is not set, no driver is built | NOT reachable |
| 4 | hardware WDT left running by the bootloader | vendor `hisik3_wdt.c` defaults to a **10 s** timeout and feeds it from a keepalive thread; 3.18 has neither | **still armed - new suspect** |
| 5 | `hi3620_wd_test` cmdline | not present | NOT reachable |
| 6 | userspace reboot (Android recovery) | initramfs removed | NOT reachable |

Path 4 matches the symptom exactly: a reset at a fixed delay after boot, unaffected by any panic setting. The vendor driver's `DEFAULT_TIMEOUT` is 10 s, and `wdt_default_init()` is only called from its own probe.

## Next: dump and disarm the WDT

`hi3620_wdt_dump_and_disarm()` reads `lock / load / value / ctrl / ris / mis` and prints them, then unlocks, clears `WDTCONTROL`, loads `0xffffffff` and clears the interrupt. It runs twice: at `early_initcall` (before the clock framework exists, in case the APB clock is already on) and again at `arch_initcall` once `clk_wd` is available.

The printed values answer everything:

- `ctrl` bit 1 set => the reset output was enabled, i.e. it really was a watchdog;
- `value` divided by 32000 => how many seconds were left;
- all zeros => the WDT was never armed and the reset comes from somewhere else.


## Result: without the ramdisk it reboots even faster

Removing the initramfs made the reboot arrive sooner, so it was never recovery doing it either. The real cause is in `arch/arm/mach-hisi/hi3620-restart.c`: a panic notifier arms the hardware watchdog for 5 seconds, so every panic is followed by a hard SoC reset no matter what `panic=` says. That notifier was written back when the screen was unusable and ramoops was the only way to get logs.

## Next: only arm that watchdog when asked

The panic notifier is now registered only when `hi3620_wd_test` is on the cmdline. With `panic=-1` and no watchdog, a panic stops the machine and the text stays on the panel for good.


## Result: still black then a reboot, so it is not the kernel panic path

`panic=-1` did not stop the reboot. The test image was built on top of the vendor recovery image, so its 2.6 MB ramdisk contains Android recovery's `/init`. Once the initcalls finish, recovery starts, opens `/dev/graphics/fb0`, paints its own UI (black), fails, and reboots. Nothing in the kernel cmdline can prevent that.

## Next: boot with no initramfs at all

`mk_test_boot.py` now accepts `none` and writes a zero-length ramdisk. Without an initramfs the kernel finds no `/init`, falls into `prepare_namespace()`, cannot mount a root filesystem and panics. With `panic=-1` the machine stops right there and the panic text stays on the panel.

The image is only 2.40 MB. After the panic the board has to be force-powered-off, since nothing will ever reboot it.


## Result: fbcon works, penguin and text appear, then the screen is cleared

The panel now shows the Linux penguin and real kernel text. That is the first log channel on this board. The text then disappears and the device reboots, which is consistent with the kernel reaching a `panic()` and `panic=5` plus a working `arm_pm_restart` resetting the SoC.

Two cmdline changes to make the log stay put:

- `panic=-1` - never reboot on panic, so the panic message and backtrace remain on the panel;
- `consoleblank=0` - disable console blanking so the VT is never cleared by the blank timer.

The last visible lines should now be the panic reason, which is the next thing to read.


## Result: `nosmp` fixes everything

All stages played through dark red, so every initcall level ran with the display alive, and the board then rebooted by itself - the first time `arm_pm_restart` has ever fired. Hypothesis "SMP bring-up kills the display" is CONFIRMED.

SMP stays broken for now; the display path and the log channel are the priority.

## Next: register the bootloader framebuffer as a simple framebuffer

With the display now surviving the whole boot, a `simple-framebuffer` node is added back at the confirmed address:

```
framebuffer@38300000 {
	compatible = "simple-framebuffer";
	reg = <0x38300000 0x2328000>;
	width = <1920>;
	height = <1200>;
	stride = <7680>;
	format = "x8r8g8b8";
};
```

`CONFIG_FB_SIMPLE` is enabled, `console=tty0` is on the cmdline, and `k3fbmark` is removed so nothing paints over the console.

If fbcon binds, the kernel boot log appears as text on the panel - the first real log channel on this board.


## Result: dies between the end of early_initcall and core_initcall

Stages A (magenta), B (cyan) and C (red/green/blue) all played, then the backlight flashed once and the screen went black. The white `core_initcall` marker never appeared.

In 3.18 the only things between these two levels are:

```
do_pre_smp_initcalls();   /* the early_initcall level - our markers */
smp_init();               /* bring up CPU1..CPU3 */
do_basic_setup();         /* core_initcall onwards - the white marker */
```

So the display dies during **SMP secondary CPU bring-up**. That also explains why a panic has never produced a reboot: if bring-up wedges the SoC, the panic path can never run.

## Next: `nosmp`

Add `nosmp` to the cmdline. If the markers now continue past white, SMP bring-up is confirmed as the killer and the display work can proceed with a single core; SMP comes back as a separate bug.

If it still goes black at the same point with `nosmp`, the window contains something else and the next step is to instrument `smp_init()` itself.


## Result: with the blink removed, nothing at all appeared

The blink is gated by `k3fbprobe`, which had been dropped from the cmdline for that run. Worse, not even the `core_initcall` white marker showed up, even though it dwells 3 s. So either the kernel never reaches `core_initcall`, or `k3_boot_fb_addr` was still 0 when the marker ran.

## Next: anchor the sequence inside `early_initcall` itself

`k3_boot_fb_addr` is now pre-seeded with `0x38300000` (the address decoded from the screen) before the EDC read, so a picture can be painted at the very first statement of `early_initcall`. The full sequence, every stage dwelling 3 s:

| stage | where | colour |
| --- | --- | --- |
| A | first statement of `early_initcall` | magenta |
| B | right after the EDC registers are read | cyan |
| C | three quick blinks | red / green / blue |
| D | core | white |
| E | postcore | yellow |
| F | arch | grey |
| G | subsys | green |
| H | fs | orange |
| I | device | blue |
| J | late | purple |
| K | late_initcall_sync | dark red |

If A does not appear, the kernel never reaches `early_initcall` at all and the whole framebuffer probe is moot - the failure is much earlier. If A appears but D does not, the kernel dies between `early_initcall` and `core_initcall`.


## Result: the 1 Hz counter never painted a single frame

After the three blinks the screen went straight to black; the timer that fires one second later never put anything on screen.

That is a strong result. The previous run kept the display alive for about 5.6 s of `mdelay()` inside `early_initcall`. The only difference now is that the init thread is allowed to continue instead of being blocked. So the display dies **within one second of `early_initcall` returning**, i.e. during the core/postcore/arch initcalls, or the whole kernel stops executing there.

The "one extra flash" seen in the earlier marker run is consistent: that was the `core_initcall` marker, painted before the killer ran.

## Next: per-level marker with a 3 s dwell

The markers are re-registered with `mdelay(3000)` after each full-screen fill, and they paint **both** EDC channels.

| order | level | colour |
| --- | --- | --- |
| 1 | core | white |
| 2 | postcore | yellow |
| 3 | arch | cyan |
| 4 | subsys | magenta |
| 5 | fs | grey |
| 6 | device | green |
| 7 | late | blue |
| 8 | late_initcall_sync | orange |

Reading the result:

- the last colour that stays on screen for a full 3 s is the last level the kernel reached, and the level after it is where everything dies;
- if it stops on orange and never changes, every initcall ran and the display survived all of them - the failure is later, in `kernel_init`/userspace;
- if it goes black instead of staying on a colour at some level, whatever runs next actively turns the display off rather than the kernel hanging.


