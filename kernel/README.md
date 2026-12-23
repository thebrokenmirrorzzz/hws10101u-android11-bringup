# kernel/ — ACK 5.4.301 内核改动

基线：Android Common Kernel **5.4.301**（`kack54`，O= 构建目录 `kack54-out-v73`）。
本地没有未改动的 5.4.301 干净副本，所以这里**直接给出改动后的源文件**（`files/` 下保持原路径，共 70 个），
外加完整内核配置 `config/ack54-5.4.301-hws10101u.config` 与文件清单 `MODIFIED-FILES.txt`。
`files/drivers/gpu/drm/etnaviv.5.4.bak/` 是上游 etnaviv 的备份，未收入。

## 改动集中在

### 平台 / 启动（arch/arm/mach-hisi, arch/arm）
- `hi3620-clkdev.c`, `hi3620-restart.c`, `hisilicon.c`, `core.h`, `platsmp.c`, `headsmp.S` — Hi3620 平台基础、SMP 启动
- `hi3620-mcu.c`, `hi3620-mcu-fw.h`, `firmware/ipps/ipps-v2.bin` — IPPS MCU 固件与通信（CPU 1.2GHz 频率，`param 05 05 05 06`）
- `hi3620-gpu-power.c`, `hi3620-gpu-dcdc.c` — TPS62361B（i2c3 0x60 + GPIO2_3）给 GPU 供电
- `hi3620-edc-probe.c`, `k3_fbpaint.c`, `k3_panic_dump.c` — 早期显示/看板/panic 辅助
- `arch/arm/boot/dts/hi3620-hws10101u.dts`, `hi3620.dtsi`, `dts/Makefile` — 设备树
- `arch/arm/kernel/smp.c`, `arch/arm/mm/fault.c`, `kernel/{smp,cpu,signal}.c`, `kernel/bpf/syscall.c`, `init/main.c`,
  `security/selinux/{avc,hooks}.c`, `include/uapi/linux/android/binder.h` — 适配/调试补丁

### 显示（drivers/video/fbdev）
- `hi3620-edc-fb.c` — EDC 主平面/CH1/CH2：`SET_SCANOUT` ioctl、`bgr=1` 颜色、CH12_OVLY 混合位（v366 修正）、`scan_probe` 探针、
  停靠帧缓冲（无层可显示时停靠 fbdev 防花屏）、统计打印
- `hi3620-fbheap.c` — CMA dma-buf 堆 `/dev/hwsfbheap`（零拷贝扫描缓冲），alloc/free 统计
- `drivers/video/fbdev/Kconfig`, `Makefile`

### GPU（drivers/gpu/drm）
- `etnaviv/{etnaviv_drv,etnaviv_gem,etnaviv_gem_prime,etnaviv_gpu,etnaviv_gpu.h}` — GC4000 支持、供电/时钟、GEM 管理
- `drm_gem.c`, `drm_prime.c` — 修复：回退会二次扣减的 backport（v345 GEM UAF 修复）、重复 `drm_gem_free_mmap_offset`
- `include/uapi/drm/etnaviv_drm.h`

### 输入（drivers/input）
- `touchscreen/rmi4_k3/*` — RMI4 触摸驱动（rmi_bus / rmi_driver / rmi_f01 / rmi_f11 / rmi_i2c）
- `keyboard/k3v2_power_key.c`, `k3v2_gpio_key.c` — 电源键 / 音量键
- `touchscreen/Kconfig`, `Makefile`, `keyboard/Kconfig`, `Makefile`, `include/linux/rmi.h`

### USB 串口（drivers/usb/dwc2, drivers/tty）
- `dwc2/{hi3620,platform,params,core_intr,gadget,core.h,Makefile}` — hi3620 胶水、强制 `lpm=false`（EP0 `-EAGAIN` 根修）、FIFO 参数
- `gadget/function/u_serial.c`, `tty/n_tty.c` — g_serial / ttyGS0 路径

### 其它
- `i2c/busses/i2c-designware-platdrv.c` — i2c2 补丁
- `clk/hisilicon/clk-hi3620.c` — K3V2 时钟树
- `mfd/hi6421-pmic-core.c`, `include/linux/mfd/hi6421-pmic.h` — PMIC
- `include/dt-bindings/clock/hi3620-clock.h`

## 构建

构建不在本仓库里完成（完整内核树 1.1GB + 输出 1.9GB 未上传）。步骤见 `../kbuild/README.md`：
把 `files/` 覆盖回 ACK 5.4.301 源码树后运行 `build-ack54-los18-v372.sh`（脚本假定树在 `~/kbuild/kack54`，
O= `~/kbuild/kack54-out-v73`）。
