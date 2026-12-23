# lineage/ — LineageOS 18.1 改动

LineageOS 18.1（Android 11）源码树里我们改过的 9 个 git project，以**相对上游的补丁**形式放在 `patches/`：

| 补丁 | project | 改动要点 |
| --- | --- | --- |
| `bionic.patch` | bionic | `libc/kernel/uapi/drm/etnaviv_drm.h` 与内核 uapi 对齐（+2/-1） |
| `build_soong.patch` | build/soong | `java/droiddoc.go` 1 行构建适配 |
| `external_mesa3d.patch` | external/mesa3d | etnaviv 驱动：线性扫描目标在 `etna_flush` 里 resolve（Android RenderEngine 不调 `flush_resource`）、`in_fence_fd` 关闭与 fdsan 保护（`etnaviv_fence.c`）、`etnaviv_cmd_stream.c` out-fence 支持、screen/context/resource/surface 等 15 个文件 |
| `external_swiftshader.patch` | external/swiftshader | SwiftShader 兜底：`FrameBuffer.cpp`/`Config.cpp` 空 blit 崩溃修复（egl 配置） |
| `frameworks_av.patch` | frameworks/av | audio HAL 加载适配（`FactoryHalHidl.cpp`、`DevicesFactoryHalInterface.cpp`） |
| `frameworks_base.patch` | frameworks/base | `BatteryMeterView.java` NPE 判空（无电池时）；`ActiveServices.java` ANR 行为调整 |
| `hardware_interfaces.patch` | hardware/interfaces | audio default service 适配；`HWC2OnFbAdapter.cpp` 适配；mapper 2.0 default `Android.bp` |
| `hardware_libhardware.patch` | hardware/libhardware | **HWC1 实现（`modules/hwcomposer/hwcomposer.cpp`，~1044 行改动）**：CH1/CH2、任意矩形叠加、停靠缓冲、CH12_OVLY 混合、release fence；gralloc（`modules/gralloc/*`）：fbheap 零拷贝、颜色 BGR |
| `system_core.patch` | system/core | init 改动：p16 只读 + overlay 注入（`first_stage_init.cpp`、`first_stage_mount.cpp`）、serial log、selinux/reboot 适配、`Android.mk`、`base/logging.cpp` |

`new-files/` 里是各 project 中新增的未跟踪文件（补丁里不包含）：

- `system/core/init/hws10101u_p16_ro.cpp` — 第一级 init 的 p16 只读校验 + overlay/payload 注入
- `system/core/init/hws10101u_serial_log.cpp` — 第一级 init 的 kmsg→ttyGS0 转发
- `hardware/interfaces/graphics/mapper/2.0/default/{service.cpp,android.hardware.graphics.mapper@2.0-service.rc}` — mapper passthrough service

`device/huawei/hws10101u/` — 我们自己写的设备树（非 repo project）：
`BoardConfig.mk`, `device.mk`, `lineage_hws10101u.mk`, `AndroidProducts.mk`, `manifest.xml`, `recovery.fstab`,
`rootdir/{init,ueventd,fstab}.hws10101u.*`, `overlay/frameworks/base/core/res/res/values/config.xml`（导航栏等）,
`tests/`（etnaviv/gpu 冒烟与压测），`prebuilt/kernel`（预编译内核镜像），`build-*.sh`。

## 应用方式

```bash
# 在 LineageOS 18.1 源码树根目录
cd external/mesa3d && git apply /path/to/patches/external_mesa3d.patch && cd ../..
# 其余同理；new-files 直接拷到对应 project 路径下
cp -a new-files/. <lineage18.1>/
cp -a device/huawei/hws10101u <lineage18.1>/device/huawei/
```

注意：补丁基于本地 LineageOS 18.1 检出（分支/基线由各 project 的 git 历史决定），若上游已更新可能需要
`git apply --3way` 或人工对齐。
