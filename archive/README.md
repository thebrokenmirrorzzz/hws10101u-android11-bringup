# archive/ — 完整归档（Release `archive-2026-12-23`）

2026-12-23 本地工作区/WSL 清理前，把**非公开、不可重新下载**的原厂材料与工作树打成了 tar.gz，
放在同一个仓库的第二个 Release 里（体积原因不进 git）：

**https://github.com/thebrokenmirrorzzz/hws10101u-android11-bringup/releases/tag/archive-2026-12-23**

## 资产清单

| 资产 | 大小 | 解压后 | 内容 |
| --- | --- | --- | --- |
| `vendor-kernel-3.0.8-s10-101x.tar.gz` | 213 MB | `android_kernel_huawei_s10-101x/` | 华为开源 3.0.8 内核（s10-101x，含 `.git`） |
| `vendor-kernel-3.0.8-s10fhd.tar.gz` | 99 MB | `s10fhd/` | 华为开源 3.0.8 内核（mediapad10fhd） |
| `stock-rom-extract.tar.gz` | 772 MB | `Extract Rom/` | 原厂固件包提取物：system/cust/boot/recovery/cache/oeminfo/… `.img` + header |
| `stock-device-dumps-and-blobs.tar.gz` | 8 MB | 根目录 | `oeminfo_dump.img`、`xloader.img`、`boot0/1.img`、`recovery2.img`、`reserve1-3.img`、`misc/nvme/round/vrcb`、GPT dump、`HuaweiUpdateExtractor_0.9.7.9`、`vendor-blobs/` |
| `ack54-kack54-full-tree.tar.gz` | 178 MB | `kack54/` | 改过的 ACK 5.4.301 完整内核树 |
| `ack54-out-artifacts.tar.gz` | 25 MB | `kack54-out-v73/` | `.config`、`System.map`、`vmlinux`、`ramdisk.cpio`、`payload/`、`usr/`、`init/` |
| `s10-101x-built-artifacts-and-refs.tar.gz` | 6.2 MB | `~/kbuild/` | s10 构建产物（vmlinux/System.map/.config/-OUT/-initrd）+ etnaviv-5.10/5.4.301/latest + k319-port-orig + psi-fetch |
| `port-reference-cm11-cm13.tar.gz` | 243 MB | `port-reference/` | CM11/CM13 移植参考产物 |
| `kbuild-top-files.tar.gz` | 26 MB | `~/kbuild/` 顶层 | 全部脚本 / 日志 / py helper（不含大镜像；`build-ack54-los18-v*.sh` 等） |
| `platform-tool-legacy.tar.gz` | 858 MB | `platform-tool/`（除 k319、los18.1-early-boot） | 3.18/CM13 时代镜像、`cm13/`、`dev_backup_tmp/`、`gfx-payload/`、`vendor/`、`adb/fastboot/apktool` 等 |
| `k319-text-logs.tar.gz` | 1.5 MB | `k319/` | k319 README、SHA256SUMS、各版本 boot log（`*.txt` / `*.log`） |
| `workspace-logs-and-misc.tar.gz` | 21 MB | 三部分 | 工作区根目录非镜像文件（`capture-*.txt`、`logcat_*.txt`、anr、截图等 199 个）+ `los18.1-early-boot` 文本/patches + 家目录构建日志 |
| `ARCHIVE-SHA256SUMS.txt` | — | — | 以上全部 tar.gz 的 SHA256（同 `archive/ARCHIVE-SHA256SUMS.txt`） |

## 未上传（公开或可重建）

- LineageOS 18.1 源码树（`repo sync` 重拉 + 本仓 `lineage/` 补丁）
- ACK 5.4.301 上游（完整改动树在 `ack54-kack54-full-tree.tar.gz`）
- `linux-3.18.140.tar.xz` / `linux-4.19.tar.xz`（公开）
- `platform-tool/k319` 里 280+ 个中间 boot 镜像与旧 cache payload、`los18.1-early-boot`（7.7G 的 4.19 早期镜像）、
  `kack54-out-v67..72`、`early-boot-v30` 构建目录
- `~/lineage18.1/out` 与 `~/kbuild/kack54-out-v73` 的 `.o` 目标文件

还原步骤见 [`../docs/RESTORE.md`](../docs/RESTORE.md)。
