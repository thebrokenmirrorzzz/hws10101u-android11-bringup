# 图形栈改造方案：从 AOSP 参考桩到接近原生的 Android 11 图形栈

> 目标：把 hws10101u（Hi3620 / K3V2，GC4000，1920×1200 MIPI）的图形栈从当前
> 「AOSP 桩 HAL + SwiftShader」改造为「GPU 渲染 + 硬件合成/零拷贝扫描」，
> 性能向原厂 4.1 看齐，同时满足 Android 11（LineageOS 18.1）的现代规范。
>
> 依据：3.0.8 内核源码（android_kernel_huawei_s10-101x）、原厂 4.1 vendor blob、
> 逆向档案（逆向华为平板内核固件重建工作.md）、当前 5.4（ACK android11-5.4）树。

---

## 1. 结论：现在为什么这么慢

当前 Android 11 跑的是 **AOSP 的三件参考实现**，没有一件是硬件加速的：

| 层 | 实际在用的东西 | 后果 |
|---|---|---|
| Composer/HWC | `hwcomposer.default.so`（fbdev 桩，只认 FB_TARGET） | 所有应用层都被判为 CLIENT，SF 自己用 GLES 合成 |
| Gralloc | `gralloc.default.so`（ashmem） | 缓冲区非连续、无 dma-buf，GPU/显示器都无法直接使用 |
| GL/EGL | `libGLESv2_swiftshader.so` | 所有光栅化都在 CPU 上 |

一帧 1920×1200×4 = **9.216 MB**。当前路径每帧至少发生：
1. SwiftShader 逐层光栅化（CPU）；
2. SF 的 RenderEngine 把每层当纹理画一遍（还因为 EGLImage 不可用，需要 CPU 上传）；
3. 合成结果写入 client target（9.2 MB 写）；
4. fbdev 桩把 client target 拷进 `/dev/fb0`（9.2 MB 读 + 9.2 MB 写）；
5. 如果格式对不上（见 §3.1），再来一次逐像素 R/B 交换。

单核 A9 的实测内存带宽（逆向档案，CM11 时期）：读 **1.07 GB/s**、写 **1.99 GB/s**。
仅第 3–5 步就 30–40 MB 的搬运量 → 一帧几十毫秒，再叠 CPU 光栅化，
**实际 5–10 fps**，输入分发 5 秒超时就变成「System UI 无响应」。

对照原厂同一台机器（CM11 + 厂商 GPU 栈，逆向档案实测）：
- GPU 填充率 426 Mpx/s（全屏一层 5.4 ms），修掉 `G3D_CHAN_MASK` 后 444 Mpx/s；
- Settings 滑动 **26.6 fps**，稳态 **28.4–29.1 fps**；
- 帧时间归因：**SF onDraw 30.9 ms/帧 = 98% 预算**，其中约 18 ms 被怀疑是
  `eglCreateImageKHR` + 逐层纹理上传（厂商 `eglCreateImageKHR` 在 `libGAL` 里必 SIGSEGV）。

**所以「卡」不是主频问题**（CPU 已经 1200 MHz / 96 Miter/s），
而是图形栈的三层全是软件实现，且每帧在搬 30–40 MB 内存。

---

## 2. 现状盘点（5.4 侧能力与缺口）

| 能力 | 现状 | 缺口 |
|---|---|---|
| DRM/KMS | 无（只有 `simple-framebuffer`） | 需要 EDC KMS 或至少一个能改 EDC 寄存器的驱动 |
| GPU 驱动 | **完全没有**（DT 有 `galcore@fa000000` 节点但无驱动） | 二选一：etnaviv 或移植 galcore |
| GPU 时钟门控 | 时钟驱动里只有 `edc0/edc1/ldi`，**无 g3d** | 补 `clk_g3d`（EN_REG1 bit0 / RST_EN1 bit14） |
| GPU 供电/复位 | 无 `vcc_g3d`/`gpu-vcc` 驱动 | 补 regulator + SCTRL soft-reset/isolation 时序 |
| 连续内存 | `CONFIG_CMA is not set`、`ION` 无 system heap | 需要 carveout 保留区或 CMA |
| dma-buf | `CONFIG_DMA_SHARED_BUFFER=y` | 可导出/导入，但没有 heap |
| dma-buf heap | 5.4 无 `drivers/dma-buf/heaps` | 自写一个小 exporter（或 ion carveout） |
| sync fences | **`CONFIG_SYNC_FILE` 未开** | HWC2/SF 的 present/release fence 需要 |
| VINTF | composer 2.1（HWC2On1Adapter）+ mapper 2.0 | 目标 composer 2.4 + allocator/mapper |
| SELinux | permissive | HAL 域 + file_contexts |

设备树里已经有的东西（可直接用）：
- `framebuffer@38300000`：1920×1200，stride 7680，**36,864,000 字节 = 4 块 9.216 MB**；
- `gpu-pmem@34f00000`：91 MB 保留区（原厂布局：galcore 36 MB + fb 36.8 MB + copybit 16 MB）；
- `galcore@fa000000`：G3D 0xFA000000/256 KiB、G2D 0xFA040000/256 KiB、IRQ 32/33。

---

## 3. 选型分析

### 3.1 颜色：要不要「用 BGRA」？

**事实（三份来源互相印证）：**
1. 原厂面板文件一律写 `bgr_fmt = EDC_RGB`（0），LDI/EDC 通道 bgr 位都取 `panel_info.bgr_fmt`；
2. 设备实测：bgr=0 时 EDC 扫描读到的字节序是 **B,G,R,A**（红在 byte2），
   把 `fb_var` 的红蓝偏移改成 `red@0/blue@16` **画面不变**（控制器不认 var info）；
3. Android 的 `RGBA_8888` 内存字节序是 **R,G,B,A**。

所以：**bgr=0 + RGBA 数据 = 屏幕上 R/B 互换**。当前 18.1 颜色是对的，
说明现在这条链里有一次逐像素/整帧的 R/B 交换（由 fbdev 桩或 SwiftShader 的 blit 完成），
这正是要消掉的成本。

**两条互斥的解法：**

| 方案 | 做法 | 每帧成本 | Android 11 规范 |
|---|---|---|---|
| **A. 翻 EDC 的 bgr 位（推荐）** | EDC_CH2_CTL.bit19 = 1，字节序与 RGBA 对齐；全栈保持 `RGBA_8888` | **0**（一次寄存器写入） | 完全符合：RGBA_8888 是 Android 11 的首选格式 |
| B. 全栈 BGRA | gralloc/client target/扫描缓冲全用 `BGRA_8888` | 0 | **合法但非首选**：`HAL_PIXEL_FORMAT_BGRA_8888`/AHardwareBuffer format 5 受支持，但 SF/Skia/Mesa 的默认路径都是 RGBA，属于"能跑但逆着生态" |

**结论：`用 BGRA` 能满足 Android 11（合法格式），但不是最优**。最优是方案 A：
保持 Android 原生 `RGBA_8888`，用显示控制器的一位寄存器做颜色序，**每帧零转换**。

注意一个细节：**EDC 的 CH1 叠加通道和主平面行为不同**——逆向档案里
`bgr_fmt = EDC_RGB` 时叠加通道颜色是正确的（即 CH1 按 RGB 序读）。
所以即使走方案 B，App 层也应该是 RGBA 送 CH1，只有主平面/合成目标用 BGRA。
方案 A 没有这种分裂。

**验证方法（5 分钟）**：写一个 10 行的模块/用例，把 `EDC0+0x038`（CH2_CTL）的
bit19 置 1、`EDC0+0x094`（DISP_CTL）`cfg_ok=1` 锁存，屏幕上放一张纯红/纯蓝图，
看颜色是否翻转。翻 → 方案 A 成立。

### 3.2 GPU：etnaviv+Mesa 还是移植 galcore？

| | etnaviv + Mesa（推荐） | 移植 galcore 4.6.6 |
|---|---|---|
| 内核 | 5.4 树里已有 `drivers/gpu/drm/etnaviv`，**显式支持 GC4000**（`etnaviv_gpu.c` 里 0x5222/0x5245/0x5208） | 3.0.8 的 `drivers/misc/gpu_drv` 整体移植 |
| 用户态 | Mesa `etnaviv` gallium + libdrm etnaviv **都已在树里** | 只能复用 2012 年的 `libGAL/libEGL_VIVANTE` blob |
| EGLImage | Mesa 用 dma-buf 导入，**EGLImage 正常** | 厂家 `eglCreateImageKHR` 在 `libGAL` 里必 SIGSEGV（档案实测）→ SF 只能 CPU 上传纹理 |
| 内存模型 | GEM + shmem + 自带 MMU（**不需要 CMA**） | 36 MB carveout + get_user_pages + 私有 MMU |
| 规范 | 主线 DRM/GEM/dma-buf，标准路径 | 私有 ioctl 30000/30001，Android 11 无法直接接 |
| 风险 | Mesa 对 GC4000 的功能集需实测 | 5.4 内核 API 破坏面大（`get_user_pages` 签名、`do_mmap_pgoff`、`page_cache_release`、`IRQF_DISABLED`、`dmac_map_area`、`SetPageReserved`、`early_suspend`…）+ EGLImage 先天缺陷 |

**结论：选 etnaviv + Mesa。** 这条路线把「GPU 渲染」和「EGLImage/dma-buf」一次解决，
而且内核驱动已经在树里，工作量集中在供电/时钟/DT 和 Mesa 构建上。
galcore 仅作为「etnaviv 在 GC4000 上实测不可用」时的备份方案。

### 3.3 显示与 HWC：fbdev + 直通 HWC，还是 DRM/KMS + drm_hwcomposer？

从 3.0.8 源码得到的硬事实：
- EDC0：`0xFA202000`（8 KiB），IRQ 70；LDI `+0x800`，MIPI DSI `+0x900`；
- **两个通道**：CH1（`CHCAP_ALL`：alpha/CSC/**缩放**/旋转）和 CH2（主平面，**无缩放**）；
- 写 `EDC_DISP_CTL.cfg_ok=1` 是锁存动作；
- 通道格式：ARGB1555/RGB565/XRGB8888/ARGB8888/YUV422（**无 NV12**）；
- 4 块 framebuffer 就是为翻页准备的；主平面翻页 = 改 `CH2L_ADDR` + `cfg_ok`；
- 原厂 HWC 是 **HWC 0.3**，`set()` 还是 4 参数的私有 ABI → **Android 11 完全不能复用**。

| 方案 | 工作量 | 规范 | 性能 |
|---|---|---|---|
| **P1/P2：自写 EDC 驱动（fbdev）+ 自写 HWC2 直通** | 中（寄存器已知） | HWC2.4 over fbdev（合法；很多车机/盒子这么做） | 单层全屏可零拷贝翻页；多层靠 GPU 合成 |
| P3：EDC 写 DRM/KMS + `drm_hwcomposer` | 大（CRTC/plane/encoder/connector/atomic） | 最规范 | 同上，但基础设施标准化 |

**建议**：先做 P1/P2（fbdev + HWC2），把性能和颜色先拿到；
如果后续要把这套栈长期维护，再演进到 DRM/KMS（P4，可选）。

---

## 4. 目标架构

```
             ┌───────────────────────────────┐
 App ──GLES──┤ Mesa etnaviv (gallium)        │──dma-buf──┐
             └───────────────────────────────┘           │
             ┌───────────────────────────────┐           │
 SF ────────►│ HWC2.4 composer (自写)        │◄──────────┘
             │  · 单层全屏不透明 → CH2 翻页  │
             │  · 第二层 → CH1 叠加(带缩放)  │
             │  · 其余 → client target       │
             └──────────┬────────────────────┘
                        │ fb ioctl / (P4: atomic)
             ┌──────────▼────────────────────┐
             │ hi3620-edc 驱动               │
             │  CH2 主平面 + 翻页 + vsync    │
             │  CH1 叠加 + 缩放 + CSC        │
             │  bgr 位（颜色序）              │
             └──────────┬────────────────────┘
                        │
                  EDC0 0xFA202000 ──► LDI ──► MIPI DSI ──► 面板

 内核内存： reserved-memory
   · scanout 36.8 MB（4×9.216 MB，连续）
   · GPU/gralloc 池（连续，导出 dma-buf）
```

---

## 5. 分阶段实施

### P0（0.5 天）：先把「慢」量化，避免再猜

1. 内核 `k3_fbpaint.c`/fb 提交路径加帧计数器，每 10 s printk 一次 **实际 FPS**；
2. `hws-diag` 里加：`/proc/interrupts` 触摸计数、`/proc/loadavg`、`top -b -n1 -m 8`；
3. 记录基线：桌面滑动 fps、Settings 打开耗时、`SF onDraw` 耗时。

**验收**：拿到「当前真实 fps」和「每帧谁最贵」两张表。

### P1（2–3 天）：颜色归位 + 零拷贝扫描（不依赖 GPU）

1. **`hi3620-edc` 最小驱动**（新文件 `arch/arm/mach-hisi/hi3620-edc.c` 或 `drivers/video/fbdev/k3/`）
   - ioremap EDC0（0xFA202000），接管 DT 的 `framebuffer@38300000` 区域；
   - 配 CH2：`CH2L_ADDR/STRIDE/SIZE/CTL(pix_fmt=ARGB8888, bgr=1)` + `cfg_ok`；
   - `fb_pan_display`：yoffset 0..3 → 改 `CH2L_ADDR`；
   - `FBIO_WAITFORVSYNC` + `present fence`：EDC IRQ 70 时间戳；
   - 导出 `/dev/fb0` 与原接口兼容（让现有 composer 仍能跑，便于 A/B）。
2. **颜色验证**：`bgr=1` 后屏幕上纯红/纯蓝不再互换；关掉现有的任何 R/B 交换代码。
3. **翻页验证**：SF 的 client target（或 fbdev 桩的输出）改为直接落在 4 块之一，翻页而非 memcpy。

**验收**：
- 同一张测试图，`bgr=0/1` 只有一版颜色正确；
- 每帧不再有「合成 → 拷进 fb」这一步（用 ftrace/计数器证明）；
- 桌面滑动 fps **≥ 15**（当前基线的 1.5–2 倍）。

### P2（1–2 周）：GPU 起来（etnaviv + Mesa）

1. 内核：
   - `CONFIG_DRM=y`、`CONFIG_DRM_ETNAVIV=y`、`CONFIG_SYNC_FILE=y`；
   - 时钟：在 `drivers/clk/hisilicon/clk-hi3620.c` 补 `g3d_clk`（EN_REG1 bit0 / RST_EN1 bit14）；
   - 供电/复位：新增 `hi3620-gpu-power`（`vcc_g3d` regulator + SCTRL soft-reset/isolation
     + `gpu-vcc` DCDC），用 genpd 或 probe 顺序保证先上电再给 etnaviv；
   - DT：把 `galcore@fa000000` 改成 etnaviv 节点（`compatible="vivante,gc"`、
     `reg=<0xFA000000 0x40000>`、`interrupts=<0 32 4>`、`clocks`、`power-domains`）；
   - GPU DVFS：移植 `k3v2_dcdc_gpu_profile.c` 的档位表（58/120/240/360/480 MHz，
     **注意 `G3D_CHAN_MASK 0x00E00000` 会让 GPU 慢 4.5 倍**），以 devfreq 暴露。
2. 用户态：
   - `BOARD_MESA3D_GALLIUM_DRIVERS := etnaviv`，构建 `libEGL_etnaviv`/`libGLESv2_etnaviv`；
   - 提供 `gralloc_drm_handle.h` 兼容的 handle（Mesa 的 `platform_android.c` 需要）；
   - `ro.hardware.egl=etnaviv`，SwiftShader 保留为 fallback。
3. **Gralloc 重写**（与 P2 同步）：
   - HIDL `allocator@2.0` + `mapper@2.0/2.1`（后续可升 AIDL 4.0）；
   - 后端：reserved-memory carveout 导出 dma-buf（扫描用，`HW_FB/HW_COMPOSER`），
     GPU-only 用 shmem；handle 里带 stride/format/usage；
   - 支持 `RGBA_8888/BGRA_8888/RGB565`（+ YUV 供视频）。

**验收**：
- `es2_info`/自写 GLES2 测试在 etnaviv 上跑通；
- SF 的 RenderEngine 用 Mesa（日志确认，且 **EGLImage 路径不再崩**）；
- 桌面滑动 fps **≥ 20**；Settings 打开 **< 2 s**。

### P3（2–4 周）：真 HWC2.4 + 硬件合成

1. 新 HAL：`android.hardware.graphics.composer@2.4-service`（自写，替换 `hwcomposer.default`）
   - `validateDisplay`：
     - 单个全屏不透明层且格式/stride 可扫描 → `Composition::Device`（该层 buffer 直接翻到 CH2）；
     - 两层以内，第二层适合 CH1（带 alpha/缩放/CSC）→ 该层 `Device`，其余 `Client`；
     - 否则全 `Client`。
   - `presentDisplay`：写 CH2/CH1 寄存器 + `cfg_ok`；等 vsync；返回 **present fence**（sync_file）；
   - 每层 `release fence`（上一帧的 fence 在 flip 完成后 signal）；
   - `getDisplayCapabilities`/`getColorModes`/`setColorMode` 等 2.4 必需项。
2. Gralloc 与 HWC 的 usage/format 协商：`HW_COMPOSER` 缓冲区保证连续 + 可扫描。
3. 可选：把 CH1 的缩放用于视频层（YUYV/UYVY，EDC 无 NV12，需 VPP/G2D 转换）。

**验收（对照原厂基线）**：
- 单层全屏（游戏/视频）：**≥ 40 fps**（零拷贝翻页）；
- 桌面/设置滑动：**25–30 fps**（原厂 CM11 实测 26.6–29.1）；
- `dumpsys SurfaceFlinger` 无 HWC 错误，present/release fence 正常；
- 连续 30 分钟无 ANR、无 SIGSEGV。

### P4（可选，1–2 月）：DRM/KMS + drm_hwcomposer（最规范）

把 `hi3620-edc` 升级为 DRM/KMS：CRTC=EDC、plane=CH1/CH2、encoder=LDI、connector=MIPI DSI，
实现 atomic modeset + page flip + vblank；用户态换 AOSP `drm_hwcomposer`；
GPU 用 etnaviv render node。这是「主线性」的终点，也是长期维护成本最低的形态。

---

## 6. Android 11 规范符合性核对

| 要求 | 现在 | 方案落地后 |
|---|---|---|
| Composer HAL | 2.1（HWC2On1Adapter 套 HWC 0.3 桩） | **2.4**（HIDL，Android 11 上限；AIDL 3.0 是 Android 12+） |
| Allocator / Mapper | 只有 `gralloc.default`（legacy hw_module） | `allocator@2.0` + `mapper@2.0/2.1`，**dma-buf**，后续可升 4.0 |
| 缓冲格式 | RGBA + 逐帧转换 | **RGBA_8888 原生**（EDC bgr 位解决颜色），BGRA 仅作 fallback |
| Fences | 无（`CONFIG_SYNC_FILE` 未开） | present/release fence 走 sync_file |
| dma-buf heaps | 无 | 自写 carveout exporter（5.4 无 heaps 框架）或 ion carveout |
| VINTF manifest | composer 2.1/allocator 2.0/mapper 2.0 | 更新为 composer 2.4 + allocator/mapper 2.x |
| SELinux | permissive | HAL 域 + file_contexts（`hal_attribute`） |
| EGL 选择 | `ro.hardware.egl=swiftshader` | `etnaviv`，SwiftShader 作 fallback |
| GPU | 无驱动 | etnaviv（DRM/GEM/dma-buf，主线路径） |
| HWC 合成 | 全 CLIENT | Device（CH2 翻页 / CH1 叠加）+ Client 混合 |

**关于「用 BGRA」的结论**：满足规范（`BGRA_8888` 是合法 AHardwareBuffer 格式），
但**不是首选**——Android 11 的默认/优先格式是 `RGBA_8888`。首选方案是用 EDC 的 bgr 位
把颜色序对齐，全栈保持 RGBA；BGRA 作为「bgr 位无效」时的 fallback。

---

## 7. 风险与回退

| 风险 | 影响 | 缓解 |
|---|---|---|
| etnaviv 在 GC4000 上功能集不足 | GPU 起不来 | 保留 SwiftShader；退回 galcore 移植（ABI 不变，blob 可用） |
| EDC bgr 位实际行为与预期相反 | 颜色错 | 先用 10 行用例验证；不行则走 BGRA 全栈 |
| 5.4 内核改 DRM/etnaviv 撑爆 p11 8 MiB | 刷不进 | 关掉不用的驱动；必要时把 boot 分区扩到 128 MB（此前待办） |
| CH1 叠加与主平面 z 序 | 叠加不可见 | 逆向档案已证：CH1 在 fb 之上，只能叠最高层；单层全屏优先走 CH2 |
| 1 GB 版没有 OVC/overlay_pmem | 多通道合成不可用 | 只用 CH1+CH2 两条；2 GB 版再开 OVC |
| 触摸/suspend 等既有问题 | 体验 | 与本方案解耦，按需单独修 |

**回退点**：每个阶段都保留上一版 boot/payload 镜像（`k319/` 下已有多版），
HAL 层用 `ro.hardware.egl`/服务 rc 开关切换，随时可回到 SwiftShader + 桩 HAL。

---

## 8. 立即可做的三件事

1. **P0 探针**：fb 提交计数 + 触摸中断计数 + 负载采样，拿到真实 fps 基线（1 次刷机）。
2. **bgr 位验证**：一个最小 EDC 写寄存器用例，确认 bit19 能让 RGBA 直接正确显示
   （决定走方案 A 还是 B，影响后续所有格式决策）。
3. **etnaviv 冒烟**：开 `CONFIG_DRM`+`CONFIG_DRM_ETNAVIV`，加 `clk_g3d` 和上电时序，
   用最小测试确认能读到 GPU identity（0x5222/0x5245/0x5208）并跑一个 clear。
