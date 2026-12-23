# hws10101u Android 11 移植（MediaPad 10 FHD s10-101u）

华为 MediaPad 10 FHD（`s10-101u` / `hws10101u`，Hi3620 / K3V2，4×Cortex-A9，bootloader 给 `mem=768M`，1920×1200 EDC 面板）上的
**ACK 5.4.301 内核 + LineageOS 18.1（Android 11）** 移植工作存档。

这个仓库**不是**完整源码树：只放了我们改动过的源文件、补丁、我们自己的设备树 / 脚本 / 文档，以及我们自己构建的镜像。
完整内核树（ACK 5.4.301）和 LineageOS 18.1 源码树在本地，体积太大没有上传。

> 状态（2026-12-06，暂停时）：内核侧串口 / eMMC / 触摸 / 按键 / GPU(etnaviv) / 零拷贝显示 / HWC 叠加都已打通；
> Android 11 能启动到开机动画，但框架在 ~120s 后主线程停摆 → Watchdog 杀 `system_server` → `zygote` 重启，桌面 UI 还没稳定出来。
> 详见 [docs/STATUS-2026-12.md](docs/STATUS-2026-12.md)。

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `docs/` | 逆向分析报告、总体方案、当前状态与下一步（含 4.19 早期路线的 README） |
| `kernel/` | ACK 5.4.301 内核里**改过的文件**（70 个，保持原路径）+ 内核 `.config` |
| `lineage/patches/` | LineageOS 18.1 各 project 相对上游的 `git diff` 补丁（9 个 project） |
| `lineage/new-files/` | 新增的未跟踪文件（`hws10101u_p16_ro.cpp`、`hws10101u_serial_log.cpp`、mapper service 等） |
| `lineage/device/huawei/hws10101u/` | 我们自己写的设备树（BoardConfig / device.mk / overlay / rootdir / tests / prebuilt kernel） |
| `kbuild/` | 构建脚本：最新 `build-ack54-los18-v372.sh`、全部历史构建脚本（tar.gz）、探针、刷机脚本、构建 helper |
| `tools/` | Windows 侧工具脚本：串口监听、镜像构建/修改脚本、flash 脚本、`make-v*.py` 等 |
| `images/` | 镜像清单与 SHA256（镜像本体放在 GitHub Release：见下） |
| `archive/` | 完整归档清单：原厂 3.0.8 内核、原厂包提取物、blob、工作树（Release `archive-2026-12-23`） |

## 完整归档（原厂材料 + 工作树）

本地工作区/WSL 在 2026-12-23 清理，全部非公开材料已归档到第二个 Release：

**https://github.com/thebrokenmirrorzzz/hws10101u-android11-bringup/releases/tag/archive-2026-12-23**

- 原厂开源 3.0.8 内核（s10-101x 含 .git、s10fhd）
- 原厂固件包提取物（Extract Rom）、设备分区 dump / GPT / `HuaweiUpdateExtractor`、`vendor-blobs`
- 改过的 ACK 5.4.301 完整内核树 + 构建产物、s10 构建产物、CM11/CM13 参考产物、kbuild 顶层脚本、platform-tool 遗留镜像
- 清单见 [`archive/README.md`](archive/README.md)，还原步骤见 [`docs/RESTORE.md`](docs/RESTORE.md)

## 镜像成果

可刷镜像通过 **GitHub Release** 发布，不放进 git 历史：

- `boot-ack54-los18-v372.img` — 最新构建（2026-12-06，含诊断探针；未实机验证）
- `boot-ack54-los18-v370.img` — 加 `dalvik.vm.extra-opts=-Xverify:none`
- `boot-ack54-los18-v366.img` — HWC 底平面 + `CH12_OVLY` 混合位修正
- `boot-ack54-los18-v345.img` — GEM UAF 修复后的稳定基线
- `boot-ack54-los18-v320.img` — VINTF 修复，能进 UI
- `boot-ack54-los18-v298.img` — zram 320MB + low_ram
- `boot-ack54-los18-v287.img` — HWC 叠加不花屏（停靠帧缓冲修复）
- `boot-ack54-los18-v240.img` — 零拷贝上屏 + 颜色正常
- `cache-payload17.img` — p15 cache payload（gfx overlay 源）
- `system-raw-v343.img` — p16 system 原始 ext4 镜像（1.5 GiB，2026-12-04 构建，最后刷入 p16 的版本）

各镜像的说明和 SHA256 见 [`images/README.md`](images/README.md) 与 `images/SHA256SUMS.txt`。

## 刷机注意（务必遵守）

- 只写 **boot 分区（p11）**；用 fastboot：`fastboot flash boot .\boot-ack54-los18-v372.img`。
- **四条绝对禁止的 fastboot 命令**：`erase fastboot`、`erase xloader`、`oem erase_embc`、`flash efuse`。
- `cache`（p15）仅用于 payload 暂存；刷 cache payload 走 Recovery adb（`flash-p15-payload17.sh` 里有分块写入流程）。
- 绝不把模拟镜像写入设备；刷 boot 前确认 payload 不被清掉。
- `system`（p16）已扩到 2 GiB；大镜像只能走 Recovery adb 分块写，fastboot 会按旧尺寸拒绝。

## 目录导航

- 当前进展与下一步：`docs/STATUS-2026-12.md`
- 图形栈总体方案：`docs/GRAPHICS_PLAN.md`
- 显示/黑屏调试日志：`docs/debug-display-black-screen.md`
- HWC 逆向：`docs/HWC_逆向分析.md`
- BL 解锁逆向：`docs/BL解锁逆向分析报告.md`
- 内核固件逆向重建：`docs/逆向华为平板内核固件重建工作.md`
- 4.19 早期路线（已停）：`docs/k319-4.19-README.md`
