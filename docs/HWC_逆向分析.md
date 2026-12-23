# MediaPad 10 FHD（hws10101u / K3V2）显示合成链路逆向分析

> 分析对象：原厂 Android 4.1.2 的用户态显示链路（HWC / liboverlay / libGAL / gralloc）+ 本机 3.0.8 内核的 EDC 驱动。
> 目的：回答"原版 4.1.2 到底有没有硬件合成层"，并给出在 CM11（4.4.4）上复刻的可行方案。
> 分析方式：静态反汇编 + 符号/字符串/重定位解析 + 内核源码对照 + 本机实测交叉验证。

---

## 0. 结论速览

1. **原版 4.1.2 确实有硬件合成层，而且是两套彼此独立的机制**：
   - `OVERLAY`：`liboverlay` → EDC 叠加通道（`Overlay::setPipeCfg` + `Overlay::queueBuffer`）；
   - `BLITTER`：GC4000 的 G2D 2D 引擎（`gco2D_*`，集中在 `0x48e4`）。

   两者都在 `hwcomposer.hws10101u.so` 里，由运行时合成模式开关 `ctx+0x1d34` 二选一（见 §3.2 / §4.4）。
   **不存在"每帧先用 G2D 搬运、再交给 EDC 叠加"这样的单一路径** —— 这是我早前未验证就下的结论，已推翻。
2. **但它无法直接搬到 4.4 上复用**，有两个硬障碍：
   - **ABI 不兼容**：原厂 HWC 的 `set()` 是华为自己改过的 **4 参数**签名 `(dev, dpy, surface, list)`，内部自己调 `eglSwapBuffers`。AOSP 的 `set()` 是 2 参数。这不是"补几个结构体字段"能解决的。
   - **buffer 物理连续性**：EDC 只接受一个线性物理基址（见 §8），而 GPU 的 ion buffer 是离散页（本机实测 2250 页、跨度 33MB，见 §9.2）。
3. **在这台 1GB 版上，OVC（overlay compose）这条路是断的**：内核 `k3v2_overlay_compose_state()` 只对 2GB 版返回 true，因此 `Overlay::createOverlayCompose()` 必然失败；失败后原厂代码直接跳过 OVC 启用（存在明确的分支），不会把 `ctx+0x1d34` 提到 `2`，于是 `set()` 落到 `mode != 2` 的单层 overlay 分支（`0x830c`）。
   所以 **"G2D 搬运 + EDC 叠加"并不是本机的默认路径**，把方案建立在它上面是错的。
4. EDC 叠加通道本身在 1GB 版上是**可用**的（本机 `ovtest` 已用连续 pmem 实测出图、颜色正确、且内容不进 fb0），见 §9.3。

---

## 1. 分析素材与方法

| 对象 | 文件 | 大小 | 说明 |
|---|---|---|---|
| 原厂 HWC | `stock_system/lib/hw/hwcomposer.hws10101u.so` | 42096 | HWC 0.3，Vivante 提供 |
| overlay 抽象 | `stock_system/lib/liboverlay.so` | 12088 | `Overlay` / `OverlayControlChannel` / `OverlayDataChannel` |
| GPU 驱动用户态 | `stock_system/lib/libGAL.so` | 372140 | Vivante HAL：gcoOS/gcoHAL/gcoSURF/gco2D |
| 厂商 gralloc | `stock_system/lib/hw/gralloc.hws10101u.so` | 31272 | 含 gralloc 层自带的 overlay 实现 |
| 内核 EDC | `kbuild/s10/drivers/video/k3/{k3_fb.c,edc_overlay.c,k3_edc.h}` | — | 3.0.8 |

工具链：CM11 树内 `prebuilts/gcc/.../arm-eabi-4.7/bin/{objdump,readelf,nm}`。

关键方法（重要）：这些 so 是 **Thumb-2** 代码且被 strip，`objdump` 默认按 ARM 解码会得到乱码。必须加 `-M force-thumb`。
函数边界通过 `.ARM.exidx` 解出（每条 8 字节，首 4 字节是 prel31 偏移）：

```
首个条目：0x8670 + prel31(0x7fff97d8) = 0x1e48   ← 与入口函数吻合，方法自洽
```

产物目录：`~/re/`（`hwc.dis.txt` / `ovl.dis.txt` / `gra.dis.txt` / `gal.dis.txt` / `*.str.txt` / `*.syms.txt`）。

---

## 2. HWC 模块与设备结构

### 2.1 `HMI`（hw_module_t @ 0xace0）

```
+0x00 tag      = 0x48574d54 ("HWM_T")
+0x04 api      = 0x0002 / hal_api = 0x0002
+0x08 id       = 0x8b15 → "hwcomposer"
+0x0c name     = 0x8b20 → "Hardware Composer Module"
+0x10 author   = 0x8b39 → "Vivante Corporation"
+0x14 methods  = 0xad60 → { open = 0x1e49(Thumb), close = -1 }
```

### 2.2 设备结构体（`hwc_context_t`，malloc 0x1d50 = 7504 字节，memset 0）

`open`（0x1e48）填充的字段：

| 偏移 | 内容 | 对应 |
|---|---|---|
| +0x00 | 0x48574454 | `common.tag` |
| +0x04 | 3 | `common.version`（HWC 0.3） |
| +0x08 | module | `common.module` |
| +0x3c | 0x236c | `close` |
| +0x40 | 0x22f8 | `prepare` |
| +0x44 | 0x2164 | `set` |
| +0x4c | 0x62c0 | `registerProcs` |
| +0x50 | 0x62e8 | `query` |
| +0x54…+0x68 | 0x7558 / 0x7578 / 0x75c0 / 0x76fc / … | 厂商扩展函数 |
| +0x74 | methods | |
| +0x78 | 非 0 标志 | 与 `gcoHAL_SetHardwareType` 调用相关 |
| +0x94 | 标志 | EGL render buffer 扩展是否可用 |
| +0x1bc0 | gcoHAL/gcoOS 上下文 | `gcoOS_Construct(&ctx+0x1bc0)` |
| +0x1d00/+0x1d1c | 每图层 overlay 标志数组 | 见 §4.3 |
| +0x1d34 | 合成模式 | 见 §4.2 |

> 交叉验证：这张表与早期用 `hwcdump` 在真机上 dump 出来的活体结构完全一致（`tag=0x48574454, ver=3, close/prepare/set/registerProcs/query` 位置相同）。两套独立方法（静态反汇编 + 运行时 dump）互证。

### 2.3 `open` 做的事

```
strcmp(id, "hwcomposer")
eglGetProcAddress(...)                 ← 取 EGL_ANDROID_get_render_buffer，失败就报
                                          "EGL_ANDROID_get_render_buffer extension not found for hwcomposer"
malloc(0x1d50) + memset(0)
填设备结构体（见上表）
pthread_mutex_init(ctx+0x1d10)
gcoOS_Construct(&ctx+0x1bc0)
gcoHAL_Construct(...)
gcoHAL_QuerySeparated3D2D / SetHardwareType / IsFeatureAvailable(x5) / Get2DEngine
```
`gcoHAL_Get2DEngine` 说明它拿的是 **2D 引擎句柄**，后续所有 `gco2D_*` 都用它。

---

## 3. 两个 HWC 入口

### 3.1 `prepare` = 0x22f8（仅 0x74 字节）

```
if (!dev) return -1
if (!list) { bl 0x7ac4; return list; }
if (list->numHwLayers == 0) return numHwLayers
bl 0x2eac(list)          ← pthread_mutex_lock/unlock 包一层
return 0 / -22
```

`0x22f8` 本身只有 0x74 字节，但它调用 `0x2eac(dev, list)` —— **后者才真正遍历图层**，并在循环里逐层调用 `0x7b00(ctx, layer, i)` 去配置 overlay / 创建 OVC（`0x7e08` 是 `0x7b00` 的唯一调用点）。

所以 **prepare 阶段确实在做 overlay 决策**，`compositionType` 也在这一步被写回（见 §3.3）。早前"prepare 不遍历图层、不抢层"的说法不成立。

### 3.2 `set` = 0x2164 —— **华为自定义的 4 参数 ABI**

```
set(dev, dpy, surface, list)                 // r0=dev r1=dpy r2=surface r3=list
  if (!dev)     → log(140) → -1
  if (!dpy)     → log(145) → -1
  if (!surface) → log(150) → -1
  if (!list)    { eglSwapBuffers(dpy, surface); return 0; }
  if (list->numHwLayers == 0) return 0;
  if (!(list->flags & 2)) { eglSwapBuffers(dpy, surface); return 0; }   // 无几何变化

  if (0x7aee(ctx) != 0)                       // 即 ctx+0x1d34 != 2
        → tail-call 0x830c(ctx, list)         // 【OVERLAY 路径】setPipeCfg + queueBuffer

  // 下面是 ctx+0x1d34 == 2 的完整合成路径
  if (ctx->f94) {
        rb = eglGetRenderBufferANDROID(dpy, surface);
        if (ctx->f78) gcoHAL_SetHardwareType(hal, 2);   // 切 2D
  }
  ret = 0x40a8(ctx, rb, list);                // 【合成】G2D blit + 可选 OVC
  if (ret < 0) { log(238); return ret; }
  eglSwapBuffers(dpy, surface);
  if (!ctx->f94) gcoHAL_Commit(hal, 1);
  if (ctx->f78)  gcoHAL_SetHardwareType(hal, 1);        // 切回 3D
  return 0;
```

`0x40a8` 内部（`0x4836`–`0x4880`）：

```
if (ctx->f94) {                       // 148
    ret = 0x53f8(ctx);                // → 0x48e4：9 处 gco2D_* blit
    if (ret < 0) return ret;
}
if (ctx->fa0) 0x5dc8(ctx, list);      // 160：overlay compose
if (ctx->mode_1d34 == 1) 0x830c(ctx, list);   // 再走一次单层 overlay
```

`0x7aee(ctx)` 的实现只有 5 条指令：

```
r3 = ctx + 0x1d00
r1 = [r3 + 0x34]        // ctx+0x1d34
return ([ctx+0x1d34] != 2)
```

即：**`ctx+0x1d34 == 2` 才走完整合成（G2D）；`0` 和 `1` 都直接走 `0x830c`（liboverlay）**。

### 3.3 `ctx+0x1d34` 的三个写点（全量扫描，共 3 处）

用数据流脚本（`~/re/whowrites.py`，跟踪 `add.w rX, rY, #7424` 建立的基址）把整个 so 扫了一遍，写 `ctx+0x1d34` 的只有：

| 地址 | 写入值 | 上下文 |
|---|---|---|
| `0x7ace` | **0** | `0x7ac4`：销毁 overlay 后复位（`movs r4,#0` → `str r4,[r5,#52]`，随后清空 `ctx+0x1d1c` 起的 3 个槽并调 `0x784e`） |
| `0x8010` | **2** | `0x7b00`：`movs r5,#2`。前置条件：`[ctx+0x1d1c] != 0` 且 `index == numHwLayers` |
| `0x818e` | **1** | `0x7b00`：`movs r1,#1`。前置条件：某层格式检查（`[layer+0xa8]==256` 等）通过 |

`0x7b00` 里创建 OVC 的地方（`0x7e54`）：

```
7e4e: ldrb r6, [r4, #0]              ; 该 Overlay 对象是否已创建
7e50: cbnz r6, 7e7c                 ; 已创建 -> 跳过
7e52: mov  r0, r4
7e54: blx  Overlay::createOverlayCompose()
7e58: cbnz r0, 7e74                 ; 返回非 0 = 成功 -> setOverlayCompose(true)
      ; 失败 -> 打日志, 直接跳过启用 OVC
7e78: blx  Overlay::setOverlayCompose(bool)
```

**这是 1GB 版的关键分支**：OVC 建不起来 → `[ctx+0x1d1c]` 不会被填 → `0x8004 beq 0x81b8` → `0x7ac4` → `mode = 0` → `set()` 走 `0x830c`。

> **这是本次逆向最重要的结论之一**：原厂 HWC 的 `set()` 接收 `dpy/surface` 并自己调 `eglSwapBuffers`。说明华为改了 framework 侧 SF 的调用约定（他们整套 ROM 一起改）。所以这个 blob **无法**在 AOSP/CM11 的 SF 下工作 —— 不只是结构体偏移问题，连函数签名都不同。这解释了之前 4.4 加载 0.3 blob 后在 `eventControl` 就崩，以及后续所有"补 ABI"尝试最终失败。

### 3.4 原厂 boot/system 层面的交叉验证（不刷机可查）

把 `boot_stock.img` 解开（`ANDROID!` 在 offset 0x800，外面包了一层 ARM 跳转头 `EA0001FE`），得到 ramdisk：

| 检查项 | 结果 |
|---|---|
| `build.prop` | **没有任何** hwcomposer / overlay / egl / gpu / display 相关 property（只有 `ro.build.display.id`） |
| `init.rc` | 仅有一行被注释掉的 `ro.sf.lcd_density`；无合成模式开关 |
| `init.hws10101u.rc` | 只有 `chmod 777 /dev/overlay_pmem`，注释写着 `#OverlayCompose:` |
| `init.1g.rc` | **只做一件事：创建 swapfile**（`memsave.sh`），与显示无关 |
| `ueventd.hws10101u.rc` | 无 overlay 相关节点规则 |
| cmdline | `console=ttyS0 k3v2_pmem=1 vmalloc=512M androidboot.hardware=hws10101u ...` |

两个结论：

1. **原厂不存在任何静态开关**（property / init 参数）去选择 OVERLAY 还是 BLITTER。模式完全由运行时探测（`/dev/overlay_pmem` 是否存在）决定。
2. **1GB 版和 2GB 版共用同一套显示 blob**，`init.1g.rc` 只补了 swap —— 所以 1GB 版不是"HWC 走了另一条专门路径"，而是同一条代码在 OVC 不可用时自然退化。

内核侧的最终铁证（`arch/arm/mach-k3v2/pmem.c`）：

```c
/* :195 */
static int k3v2_overlay_compose_state(void) { return (SZ_2G == s10_get_mem_size()); }

/* :207 */
static unsigned long k3v2_overlay_compose_get_mem_size(void) {
    if (k3v2_overlay_compose_state()) overlay_size = HISI_PMEM_OVERLAY_SIZE;
    return overlay_size;            // 1GB -> 0
}

/* :489 */
static int __init k3v2_pmem_init(void) {
#if defined(CONFIG_OVERLAY_COMPOSE)
    if (k3v2_overlay_compose_state()) {
        printk("k3v2 overlay compose memory enable. \n");
        platform_add_devices(pmem_ext_devs, ...);   // 含 overlay_pmem
    } else
#endif
        platform_add_devices(pmem_devs, ...);       // 1GB：不含 overlay_pmem
    return 0;
}
```

**1GB 版走 `pmem_devs`，`/dev/overlay_pmem` 不会注册。** 于是：
内核不建节点 → `createOverlayCompose()` 返回 0 → 跳过 `setOverlayCompose(true)` → `mode` 进不了 2 → `set()` 走 `0x830c`。

> 仍无法只靠静态文件区分 `mode=0` 与 `mode=1`（`mode=1` 会先跑一遍 G2D 再调 `0x830c`）。要 100% 定死，只能抓原厂运行日志的 `Layer[%d](%s)` 行。

---

## 4. 硬件叠加路径细节

### 4.1 图层结构（`hwc_layer_t`，**68 = 0x44 字节**）

代码里用 `mla ip, 0x44, index, list` 取图层，`layers` 起始于 `list+8`（`hwc_display_contents_t{uint32_t flags; size_t numHwLayers; layers[]}`）。

字段使用点（来自 0x830c）：

| 偏移 | 用途 |
|---|---|
| +0x00 | `compositionType` |
| +0x08 | 与 `+0x10` 一起做非空判断 |
| +0x10 | **指向该图层 GPU surface 包装结构的指针**（被解引用到 +0x9c，不可能是标量） |

> 说明：AOSP 4.1 的 `hwc_layer_t` 由 `4+4+4+4+4+16+16+8+8` 组成，正好也是 68 字节，但**字段语义被华为改过** —— 至少 +0x10 在这个 blob 里是个指针。

#### 4.1.1 厂商自定义的 `compositionType` 枚举（来自 `0x26d0` 的日志映射）

`0x26d0` 是个纯日志函数，把 `layer->compositionType`（`layer+12`）翻成字符串再 `__android_log_print`。反查它引用的 `.rodata` 得到完整枚举：

| 值 | 字符串 | 地址 |
|---|---|---|
| 0 | `FRAMEBUFFER` | 0x8b99 |
| 1 | `OVERLAY` | 0x8ba5 |
| 100 (0x64) | （同一映射表的另一项） | — |
| 101 (0x65) | `DIM` | 0x8bb5 |
| 102 (0x66) | `CLEAR_HOLE` | 0x8bb9 |
| 其他 | `BLITTER` | 0x8bad |

日志格式：`Layer[%d](%s): flags=%d hand...`。

这说明原厂把"用 G2D blit 这一层"显式建模成了一种 layer 类型 `BLITTER`，与 `OVERLAY` 并列 —— **是两条并列的合成方式，不是串联的两步**。

### 4.2 0x830c：把图层贴到 EDC

流程（简）：

```
for (i = 0; i < min(numHwLayers, 3); i++) {
    layer = list + 8 + 0x44*i
    if (!layer->[+0x10]) continue;                  // 没有 surface
    if (!ctx->ovl_flag[i]) continue;                // 该层没被选中
    if (ctx->ovl_flag[i] == 0)  log(...)            // 诊断
    Overlay::setPipeCfg(bool)                       // 按"是否最后一层"决定参数
    // 组 k3fb_img（栈上 sp+0x70）：
    img.type          = EDC_LEFT_ADDR(0)
    img.phy_addr      = [surface + 0x2c]            // ★ 物理地址来自 surface
    img.actual_width  = [surface + 0x38] / gcoSURF_GetAlignedSize
    img.actual_height = [surface + 0x94]
    img.format        = [surface + 0x38] / gcoSURF_GetFormat
    img.stride        = [surface + 0x84]
    img.width         = [surface + 0x88]
    img.height        = [surface + 0x8c]
    img.is_video      = [surface + 0x90]
    img.src_rect      = 由各层可见区域合并（android::Region 求并集）
    Overlay::queueBuffer(img)
}
```

`Region` 那一大段（`Region::orSelf` / `Rect::intersect`）是在算"覆盖区域"，也就是决定最后一层要不要跟其它层合并。

### 4.3 谁来置 `ctx->ovl_flag[i]`

**更正**：置位发生在 **`prepare` 里**（`0x22f8 → 0x2eac → 0x7b00`），既不在 SF 侧，也不在 `set` 里。

`0x7b00(ctx, layer, i)` 每层调用一次，内部：

| 地址 | 调用 |
|---|---|
| `0x7e4a` | `Overlay::setPipeId(i)` |
| `0x7e54` | `Overlay::createOverlayCompose()`；失败（返回 0）则**跳过启用** |
| `0x7e78` | `Overlay::setOverlayCompose(true)` |
| `0x7e9c` | `Overlay::setOverlayComposeAlignmentW(i)` |
| 后续 | `setOverlayComposeCrop` / `setPosition` / `setParameter` |

成功后把 Overlay 对象写进 `ctx+0x1d1c` 起的槽位。所以 **`ctx+0x1d1c` 是 `Overlay* ovl[3]`**，`0x7ac4` 遍历销毁的也是它。

`0x40a8` 里那串 `gcoSURF_GetSize/GetAlignedSize/GetFormat/QueryFormat` + `malloc` 是在**合成阶段**按 surface 实际几何准备 blit 描述符，与 ovl 槽位无关。

> 与 §3.3 一致：1GB 版 OVC 创建失败 → `ctx+0x1d1c` 保持空 → `mode` 停在 0。

### 4.4 OVC 路径 0x7b00

调用：`stat()`、`gcoSURF_GetAlignedSize`、`Overlay::setPipeId`、`createOverlayCompose`、`setOverlayCompose(bool)`、`setOverlayComposeAlignmentW`、`setOverlayComposeCrop`、`setPosition`、`setParameter`、`Region` 运算、`ioctl`。

对应内核里的 **overlay compose（OVC）**：由 EDC 硬件把多个通道合成。它需要 `/dev/overlay_pmem`，而内核里

```c
/* arch/arm/mach-k3v2/pmem.c */
k3v2_overlay_compose_state() { return (SZ_2G == memsize); }
```

**只有 2GB 版才返回真**。所以 1GB 版（本机）走不到 OVC，`stat()` 失败后必然回落。这与本机日志 `overlay_compose_init: Failed to open overlay pmem device` 完全吻合。

---

## 5. liboverlay（12088 字节，导出 46 个函数）

导出类与方法（mangled 名）：

```
OverlayControlChannel:
    openDevices / closeControlChannel / startControlChannel
    setOverlayInformation / setPosition / setParameter / setPipeCfgVal
    setOverlayComposeVal / setOverlayComposeCrop / setOverlayComposeAlignmentW
    getOvSessionID
OverlayDataChannel:
    openDevices / closeDataChannel / startDataChannel
    queueBuffer(native_handle*) / queueBuffer(k3fb_img&) / setCrop
Overlay:
    createOverlay / createOverlayCompose / destroyOverlay
    setPipeId / setPipeCfg / setPipeStatus
    setPosition / setParameter / setChannelPosition / setChannelParameter
    setChannelOrientation / setChannelCrop
    queueBuffer(k3fb_img&) / queueBuffer(native_handle*)
    queueChannelBuffer(...) / getFBWidth / getFBHeight
```

依赖：`liblog, libcutils, libc, libstdc++, libm`（**不依赖 libGAL** —— 它只管 EDC 的"控制面"和"数据面"，搬运由调用者的 G2D 完成）。

反汇编里可见 `ioctl` 常量 `0x6d88/0x6d89/0x6d8a` 附近的使用点（对应 `K3FB_OVERLAY_SET/UNSET/PLAY`，magic `'m'`）。

---

## 6. libGAL（Vivante HAL）

HWC 用到（dynsym 导入，说明是链接期依赖）：

```
gcoOS_Construct / gcoOS_Destroy
gcoHAL_Construct / gcoHAL_Destroy / gcoHAL_Commit
gcoHAL_QuerySeparated3D2D / gcoHAL_SetHardwareType / gcoHAL_IsFeatureAvailable / gcoHAL_Get2DEngine
gcoSURF_Lock / gcoSURF_Unlock / gcoSURF_GetSize / gcoSURF_GetFormat
gcoSURF_GetAlignedSize / gcoSURF_QueryFormat / gcoSURF_QueryOrientation
gco2D_SetGenericSource / gco2D_SetGenericTarget / gco2D_Blit
gco2D_StretchBlit / gco2D_FilterBlitEx / gco2D_MultiSourceBlit / gco2D_Clear
gco2D_SetStretchFactors / gco2D_SetFilterType / gco2D_SetKernelSize
gco2D_EnableDither / gco2D_DisableAlphaBlend / gco2D_EnableAlphaBlendAdvanced
gco2D_SetPixelMultiplyModeAdvanced / gco2D_SetSourceGlobalColorAdvanced
gco2D_SetTargetGlobalColorAdvanced / gco2D_SetROP / gco2D_SetClipping
gco2D_SetSource / gco2D_LoadSolidBrush / gco2D_SetCurrentSourceIndex
gco2D_SetBitBlitMirror / gco2D_FreeFilterBuffer
```

**关键：HWC 没有导入 `gcoSURF_Construct`。** surface 不是它造的，是 gralloc 造的（见 §7）。

G2D 核心函数在 HWC 里的位置：

| 地址 | 作用 | 依据 |
|---|---|---|
| 0x48e4 | **G2D blit 总入口** | 集中了 20+ 个 `gco2D_*`：SetGenericSource×4、SetGenericTarget×2、Blit、StretchBlit、FilterBlitEx、MultiSourceBlit、Clear、各种 alpha/blend/ROP/filter 设置 |
| 0x53f8 | G2D 清屏/填充 | `SetClipping + DisableAlphaBlend + SetPixelMultiplyModeAdvanced + SetGenericTarget + Clear + gcoHAL_Commit×4` |

这证明**原厂确实用 2D 引擎做像素搬运/混合**，而不是只靠 3D 核。

---

## 7. 厂商 gralloc（31272 字节）—— 真正的枢纽

调用图里最关键的一条：**`gc_gralloc_alloc`（0x2fc0）内部**

```
pthread_mutex_lock / dup / operator new ×2 / getpid ×3
gcoHAL_SetHardwareType
gcoOS_GetBaseAddress            ← 取物理/显存基址
gcoSURF_ConstructWrapper        ← 把这块内存包装成 GPU surface
gcoSURF_SetBuffer
gcoSURF_SetWindow
gcoSURF_Lock / gcoSURF_Unlock
gcoSURF_QueryVidMemNode / gcoSURF_GetAlignedSize
gcoOS_CreateSignal / gcoOS_Signal
IPCThreadState::self() / getCallingPid()
```

结论：**每块 gralloc buffer 在 alloc 时就同时建立了一个 gcoSURF，并把 surface（以及它的物理基址）存进 private handle。** 这就是 HWC 能直接 `[layer+0x10] → surface → [+0x2c] = phy_addr` 的原因，也解释了为什么 HWC 一个 `gcoSURF_Construct` 都不需要。

`0x3790` 和 `0x3a9c` 表明 **gralloc 自己也实现了 overlay**：
```
0x3a9c: open + mmap + ioctl×5 + Overlay 构造 + pthread_mutex_init（overlay 初始化）
0x3790: Overlay::createOverlay / setPosition / setParameter / queueBuffer / destroyOverlay + ioctl×2
0x4f3c: Overlay::getFBWidth/getFBHeight + setPosition/setParameter/queueBuffer（播放）
```

也就是说存在两条完全独立的叠加通路（HWC 一条、gralloc 一条），这也是设备树里同时有 `copybit`、`gralloc_overlay` 日志的原因。

### 7.1 private_handle_t 实测布局（本机探针，K3V2 / 4.4）

用 1920×1200 RGBA_8888、usage = `HW_RENDER|HW_TEXTURE|HW_COMPOSER` 分配：

```
data[0]  = 0x0c            fd
data[1]  = 0x03141592      magic
data[2]  = 0
data[3]  = 0x008ca000      size = 9216000 = 1920*1200*4   ✔
data[4]  = 0               offset
data[5]  = 0x4465f000      用户态虚拟地址（== gralloc->lock() 返回的指针）✔
data[6]  = 0
data[7]  = 0
data[8]  = 0x91dd6000      内核映射区地址（pagemap 未驻留，不可当 vaddr 用）
data[9]  = 0x780 = 1920    width / stride
data[10] = 0x4b0 = 1200    height
data[11] = 0x132
numFds=1, numInts=39       （39 个 int 位 → handle 里塞了 surface 指针等私有数据）
```

**重要纠正**：早期的 `hdlprobe` 曾把 `data[8]` 当成虚拟地址，这是错的 —— `data[8]` 是内核侧地址，pagemap 查不到。真正可用的用户态地址是 `data[5]`（与 `lock()` 返回值一致）。

---

## 8. 内核侧 EDC 约束（决定性）

`drivers/video/k3/edc_overlay.c`：

```c
/* 源码地址计算 —— 只有一个物理基址，纯线性 */
addr = img->phy_addr + img->stride * src->y + src->x * get_bytespp(img->format);
```

- 没有任何 page table / 多地址 / 分散聚合支持 → **被扫描的 buffer 必须物理连续**。
- `is64BytesOddAlign()`：`stride/64` 的奇偶会影响面板时序配置，stride 需要 64 字节对齐。
- `edc_overlay_unset()` 在 `!panel_power_on` 时直接返回，即息屏期间不能操作通道。

`drivers/video/k3/k3_edc.h` 的 ABI（本项目已完整移植到 HAL 里）：
```
K3FB_OVERLAY_GET/SET/UNSET/PLAY      (ioctl 135/136/137/138, magic 'm')
K3FB_OVERLAY_UNSET 的参数是"指向 id 的指针"，不是 id 本身
enum EDC_XRGB_8888 = 2; enum EDC_RGB = 0, EDC_BGR = 1
enum OVERLAY_PIPE_EDC0_CH1=0, EDC0_CH2=1, EDC1_CH1=2, EDC1_CH2=3
```

**OVC 只在 2GB 版可用**：
```c
k3v2_overlay_compose_state() { return (SZ_2G == memsize); }
```
本机 `MemTotal = 848864 kB`（1GB 版）→ OVC 这条路永远走不通。

---

## 9. 本机实测数据（与逆向结论交叉验证）

### 9.1 版本与能力
- 原厂 HWC：`/system/lib/hw/hwcomposer.hws10101u.so`，42096 字节，`hwcdump` 实测 `version=3`（HWC 0.3）。
- 4.4 的 SF 能加载它（`Using composer version 0.0`、`Vivante HWComposer v2.2`），但 `set()` 签名不匹配 → 立即崩在 `eventControl`。

### 9.2 buffer 物理连续性实测（决定性）

**第一轮**：探针分配 1920×1200 RGBA_8888（`HW_RENDER|HW_TEXTURE|HW_COMPOSER`），`lock()` 拿 vaddr 查 `/proc/self/pagemap`：

```
lock vaddr = 0x4465f000
pagemap: pages=2250  首=0x21695000  末=0x23610000  连续=否
```

2250 页 × 4096 = 9216000 字节（正好是整块大小），但首尾 PFN 相距 33MB → **离散**。

**第二轮（`usagescan`，扫描 usage 组合，不调会崩的 `lock()`，直接用 handle `data[5]`）**：

| usage | 物理连续 | 首地址 | 所属 pmem 池 |
|---|---|---|---|
| `0x0` | 否 | — | 匿名页 |
| `0x3` SW_READ_OFTEN | 否 | — | 匿名页 |
| `0x100` HW_TEXTURE | 否 | — | 匿名页 |
| `0x200` HW_RENDER | 否 | — | 匿名页 |
| `0x800` HW_COMPOSER | 否 | — | 匿名页 |
| **`0xB00` TEX\|REND\|COMP（应用层实际）** | **否** | — | 匿名页 |
| **`0x1000` HW_FB** | **是** | 0x37300000 | GPU pmem |
| **`0x1A00` FB\|COMP\|REND（FB_TARGET 实际）** | **是** | 0x37300000 | GPU pmem |
| `0x1800` FB\|COMP | 是 | 0x37300000 | GPU pmem |
| `0xFFFF` | 是 | 0x37300000 | GPU pmem |
| **`0x10000000` bit28（厂商私有）** | **是** | 0x3c129000 | **gralloc_pmem** |
| `0x80000000` bit31 | 是 | 0x36300000 | GPU pmem |

**规律：只要带 `GRALLOC_USAGE_HW_FB`（0x1000）就走 pmem 连续分配；不带的全部是普通匿名页。**

内核启动日志印证了池子的来源与容量：

```
pmem allocating 91389952 bytes at 0x34f00000  for gpu pmem area      ← 91.4MB
pmem allocating 28311552 bytes at 0x3a628000  for codec area         ← 28.3MB
pmem allocating 61865984 bytes at 0x3c129000  for gralloc pmem area  ← 61.9MB
```

所以 EDC 可用的连续内存总量约 **153MB**（91.4 + 61.9），一块 1080p RGBA 是 8.8MB → 约 17 块。

**这是本轮最重要的突破**：之前认为"必须用 G2D 把图层搬进连续 buffer"，实际上**只要在 gralloc 分配时带上 `HW_FB`（或 bit28），拿到的就是连续内存**，根本不需要搬运。于是 HWC 可以直接把图层物理地址交给 EDC。

> 副作用待验证：HW_FB 的内存属性（cache/uncached）是否影响 GPU 渲染性能；以及 pmem 池容量能否同时容纳多层三缓冲。

### 9.3 EDC 叠加通道实测可用
用**连续 pmem**（`/dev/gralloc_pmem`）做色块，`K3FB_OVERLAY_SET/PLAY` 到 `EDC0_CH2`：
- 屏幕上确实出现色块，`bgr_fmt = EDC_RGB` 时颜色正确；
- 贴图期间回读 `fb0` 原始数据，均值 `(39,114,140)`，**不含叠加内容** → 证明是真叠加而非写 framebuffer。

### 9.4 我们的 HWC 1.1 试做结果与失败归因
| 现象 | 证据 | 归因 |
|---|---|---|
| 叠加层一开就花屏 | 探针 pagemap 离散 | 直接给 EDC 离散 buffer 的物理地址 |
| SF SIGSEGV / 反复重启 | `/data/tombstones/tombstone_00/02/03/04/06/07/08`：`surfaceflinger` `signal 11`，栈里 `handle_phys` 区域 + `gralloc_real.so → _MapBuffer → gcoOS_MemFill` | 用 `gralloc->lock()` 拿地址：厂商 map 会做 `gcoOS_MemFill`，且映射状态异常时崩溃 |
| 冷启动失败（HAL 存在即起不来） | 删掉 `.so` 能启动；`debug.hwc.ovl=0`、`blank=0` 仍失败 | 未定论（HAL 虽只做 fb 翻页，但 4.4 的 HWC 1.1 路径与厂商 gralloc 的 fb buffer 模型存在结构性冲突），列为待查 |
| 帧率数据不可信 | 之前测到 36.8 fps 时屏幕是花屏状态 | 花屏时的帧数没有意义，作废 |

> 注：`stop/start surfaceflinger` 多次导致整机重启。已确认与本 HAL 的叠加逻辑无关（最后一次是在 HAL `gated off` 的情况下发生的），更像是 EDC 被留在异常状态后需要冷启动恢复。**后续实验一律避免重启 SF**。

---

## 10. 复刻方案与工作量评估

### 方案 A（原"与原厂同构：G2D 搬运 + EDC 叠加"）—— **前提已推翻，降级为备选**

> **更正**：这一节原本写的是"照原厂做法：用 G2D 把图层 blit 进连续 buffer 再交给 EDC"。经 §3.2 / §3.3 的全量反汇编验证，**原厂并不是这么串的**：
> `set()` 是按 `ctx+0x1d34` 二选一 —— `==2` 才做 G2D 合成，其余直接走 liboverlay。而 `==2` 依赖 OVC 创建成功，1GB 版建不起来。
> 所以"G2D 搬运 + EDC 叠加"是本机**进不去**的那条路，不能作为主线。

如果仍要走 G2D，实际条件是：
1. 用 `libGAL` 的 `gco2D_*`，源 = 图层 buffer 的 gcoSURF，目标 = 一块**连续** overlay buffer；
2. 把这块连续 buffer 用 `K3FB_OVERLAY_PLAY` 交给 `EDC0_CH2`；
3. SF 那边把该图层标记为 `HWC_OVERLAY`，不再用 GLES 画它。

收益机理：把最大的一层从 3D 核挪到 2D 核，3D 核只算剩下的层 —— 在 3D 是瓶颈时是实打实的并行收益。

前置条件（必须先验证，否则白干）：
- (a) 能否通过 gralloc 分配一块**物理连续**的 buffer（测 usage 组合：`HW_FB` / `HW_COMPOSER` / 厂商私有位）；
- (b) `gco2D` 能否以 gralloc 的 gcoSURF 作为源（`gcoSURF_ConstructWrapper/SetBuffer/SetWindow` 这套我们能不能自己调通）；
- (c) G2D blit 一帧 1920×1200 的实际耗时。

### 方案 B：CPU( NEON) 拷贝 + EDC 叠加
不需要 gco API，但每帧 9MB 读 + 9MB 写，A9 上约 10–15ms，**基本不划算**，仅作为兜底。

### 方案 C：只做视频叠加
视频解码器的 buffer 通常是连续的（且 `libgralloc` 自带视频叠加路径 `0x4f3c`），这条路可行性最高、收益也真实（视频播放时省掉一次 1080p 纹理采样+混合）。**建议作为第一个落地目标。**

### 方案 D：放弃叠加，优化 GPU 合成路径
先搞清 66ms/帧（桌面 15fps）到底花在哪 —— 这个数字远超"多合一层"的解释，说明还有别的问题（例如每帧的 `gcoSURF`/cache 操作、EGL 交换、或 buffer 队列阻塞）。

---

## 11. 未确认 / 待验证清单

1. ~~`ctx->ovl_flag[i]`（ctx+0x1d1c）由谁置位~~ —— **已有方向**：它是 `Overlay*` 槽位，由 `0x7b00` 在 `setPipeId` / `createOverlayCompose` 成功后填充；1GB 版因 OVC 失败不会被填。
2. ~~`ctx+0x1d34` 的取值来源与含义~~ —— **已确认**：三个写点 `0x7ace`(=0) / `0x8010`(=2) / `0x818e`(=1)，见 §3.3。
3. **还缺的一步（需要真机）**：在原厂 4.1.2 上抓 SF/HWC 日志，确认 1GB 版实际落在 `mode=0` 还是 `mode=1`（两者都走 `0x830c`，但 `mode=1` 会先跑一遍 G2D）。日志关键词：`overlay channel is not up!`、`Layer[%d](%s)`（`%s` 会是 `FRAMEBUFFER/OVERLAY/BLITTER/DIM/CLEAR_HOLE`）。
4. `surface+0x2c` 给出的 `phy_addr` 对**离散** buffer 是否仍然"看起来合法"（若合法，说明原厂在这种情况下靠上层保证连续，而非靠 surface）。
5. 哪种 gralloc usage 组合能拿到连续 buffer（需上机做 usage 扫描）。
6. 4.4 下 HWC 1.1 冷启动失败的真正原因（与叠加无关，需单独定位）。

---

## 12. 一句话总结

> 原厂 4.1.2 **有**硬件合成：`hwcomposer.hws10101u.so` 里同时实现了 `OVERLAY`（liboverlay → EDC）和 `BLITTER`（G2D `gco2D_*`）两套，由 `ctx+0x1d34` 在运行时二选一。
> 但这台 **1GB 版**的 OVC 建不起来（内核只对 2GB 返回可用），所以走不到 `mode=2` 的 G2D 合成，实际落在 `0x830c` 的 liboverlay 单层叠加。
> 也就是说：**"G2D 搬运 + EDC 叠加"不是本机的方法** —— 那是我之前只凭"导入了 20 多个 `gco2D_*`"就下的结论，属于能力证据当成了使用证据。
> 另外 Huawei 把 SF 和 HWC 的 ABI 一起改了（`set()` 4 参数、自带 `eglSwapBuffers`），那个 blob 在 AOSP 系上永远用不了。
