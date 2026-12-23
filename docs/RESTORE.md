# 还原开发环境（WSL 清空 / 本地目录删除后）

本地工作区在 2026-12-23 之后被删除并格式化了 WSL，这里记录怎么把环境从 GitHub 拉回来。
分成两部分：**本仓库 + 两个 Release**。

- 仓：https://github.com/thebrokenmirrorzzz/hws10101u-android11-bringup
- Release 1 `v372-bringup-2026-12-06`：可刷镜像（boot / cache payload / system raw）
- Release 2 `archive-2026-12-23`：原厂 3.0.8 内核、原厂包提取物、blob、设备分区 dump、工作树归档

## 1. 系统依赖（Ubuntu 20.04 WSL）

Android 11 / LineageOS 18.1 编译所需（LineageOS wiki 的 `lineage-18.1` 依赖列表）：
`bc bison build-essential ccache curl flex g++-multilib gcc-multilib git gnupg gperf imagemagick
lib32ncurses5-dev lib32readline-dev lib32z1-dev liblz4-tool libncurses5 libncurses5-dev libsdl1.2-dev
libssl-dev libxml2 libxml2-utils lzop pngcrush rsync schedtool squashfs-tools xsltproc zip zlib1g-dev
openjdk-11-jdk python2 python3`（外加 `libelf-dev`、`libdw-dev`、`device-tree-compiler` 等内核/工具链依赖）。
工具链 / prebuilts 由 LineageOS `repo sync` 带入；内核用 `~/kbuild` 里记录过的 GCC 4.9 / 4.8 交叉工具链路径。

## 2. LineageOS 18.1 源码 + 我们的改动

```bash
mkdir -p ~/lineage18.1 && cd ~/lineage18.1
repo init -u https://github.com/LineageOS/android.git -b lineage-18.1
repo sync -c -j8
```

然后应用本仓库 `lineage/`：

```bash
# 9 个 git project 的补丁
for p in bionic build/soong external/mesa3d external/swiftshader frameworks/av \
         frameworks/base hardware/interfaces hardware/libhardware system/core; do
  f=$(echo "$p" | tr '/' '_')
  git -C "$p" apply /path/to/hws10101u-android11-bringup/lineage/patches/${f}.patch
done
# 新增文件（含 hws10101u_p16_ro.cpp / serial_log / mapper service）
cp -a /path/to/hws10101u-android11-bringup/lineage/new-files/. .
# 设备树
cp -a /path/to/hws10101u-android11-bringup/lineage/device/huawei/hws10101u device/huawei/
```

## 3. ACK 5.4.301 内核树

```bash
mkdir -p ~/kbuild && cd ~/kbuild
# 从 Release archive-2026-12-23 下载后解压：
#   ack54-kack54-full-tree.tar.gz  -> ~/kbuild/kack54
#   ack54-out-artifacts.tar.gz     -> ~/kbuild/kack54-out-v73 （.config/System.map/vmlinux/ramdisk.cpio/payload）
tar -xzf ack54-kack54-full-tree.tar.gz -C ~/kbuild
tar -xzf ack54-out-artifacts.tar.gz   -C ~/kbuild/kack54-out-v73
```

`kack54` 是带全部改动的 ACK 5.4.301 树；`kack54-out-v73/.config` 是最终内核配置
（仓库 `kernel/config/ack54-5.4.301-hws10101u.config` 同内容）。

## 4. 构建 / 调试脚本

仓库 `kbuild/` 里：最新 `build-ack54-los18-v372.sh`、全部历史构建脚本 tar.gz、探针、zram、flash 脚本，
以及 `helper-python.tar.gz`（各种 `make-v*.py` / `add-*.py` / `patch-*.py`）。

```bash
cd ~/kbuild
tar -xzf /path/to/helper-python.tar.gz
cp /path/to/hws10101u-android11-bringup/kbuild/*.sh .
cp /path/to/hws10101u-android11-bringup/kbuild/build-ack54-los18-v372.sh .
bash build-ack54-los18-v372.sh
```

脚本假定的路径：内核 `~/kbuild/kack54`，O= `~/kbuild/kack54-out-v73`，LineageOS `~/lineage18.1`，
产物输出到 Windows 工作区的 `platform-tool/k319/`（脚本里 `destination` 变量）。

## 5. 图标镜像

从 Release `v372-bringup-2026-12-06` 下载需要的文件：

- `boot-ack54-los18-v372.img`（最新）等 8 个 boot 镜像 → `fastboot flash boot ...`（只写 p11）
- `cache-payload17.img` → p15（Recovery adb，`kbuild/flash-p15-payload17.sh`）
- `system-raw-v343.img` → p16（Recovery adb，`kbuild/flash-raw-p16.sh`）
- `SHA256SUMS.txt` 校验

## 6. 原厂材料（Release `archive-2026-12-23`）

| 资产 | 解压后 | 说明 |
| --- | --- | --- |
| `vendor-kernel-3.0.8-s10-101x.tar.gz` | `android_kernel_huawei_s10-101x/` | 华为开源 3.0.8 内核（s10-101x，带 .git） |
| `vendor-kernel-3.0.8-s10fhd.tar.gz` | `s10fhd/` | 华为开源 3.0.8 内核（mediapad10fhd） |
| `stock-rom-extract.tar.gz` | `Extract Rom/` | 原厂固件包提取物（system/cust/boot/recovery…） |
| `stock-device-dumps-and-blobs.tar.gz` | 根目录各 .img / gpt / extractor / vendor-blobs | 设备分区 dump、GPT、`HuaweiUpdateExtractor`、vendor blob |
| `ack54-kack54-full-tree.tar.gz` | `kack54/` | 改过的 ACK 5.4.301 完整树 |
| `ack54-out-artifacts.tar.gz` | `kack54-out-v73/` 关键产物 | `.config` / `System.map` / `vmlinux` / `ramdisk.cpio` / `payload/` |
| `s10-101x-built-artifacts-and-refs.tar.gz` | `~/kbuild/` 参考 | s10 构建产物 + etnaviv 参考 + k319-port-orig + psi-fetch |
| `port-reference-cm11-cm13.tar.gz` | `~/port-reference/` | CM11/CM13 移植参考产物 |
| `kbuild-top-files.tar.gz` | `~/kbuild/` 顶层文件 | 所有脚本 / 日志 / py helper（不含大镜像） |
| `platform-tool-legacy.tar.gz` | `platform-tool/`（除 k319 / los18.1-early-boot） | 3.18/CM13 时代镜像、cm13/、dev_backup_tmp/、gfx-payload/、vendor/ |
| `k319-text-logs.tar.gz` | `k319/` 文本 | k319 README、SHA256SUMS、各版本 boot log |
| `workspace-logs-and-misc.tar.gz` | 根目录日志/截图 + early-boot 文本 + 家目录构建日志 | 串口抓包 `capture-*.txt`、logcat、anr、截图等 199 个文件 + patches |
| `ARCHIVE-SHA256SUMS.txt` | — | 校验 |

## 7. 没有上传、需要重新获取的

- **LineageOS 18.1 完整源码树**：公开，`repo sync` 重新拉（见第 2 步），我们的改动都在 `lineage/` 补丁里。
- **ACK 5.4.301 上游**：改动后的完整树已在 `ack54-kack54-full-tree.tar.gz`。
- `linux-3.18.140.tar.xz`、`linux-4.19.tar.xz`：公开内核包（可从 kernel.org 重新下载）。
- `platform-tool/k319/` 里 280+ 个中间版本 boot 镜像、`los18.1-early-boot/`（7.7G 的 4.19 早期镜像）、
  `kack54-out-v67..72`、`early-boot-v30` 构建目录：可重编或已过时；里程碑版本在 Release 1。
- `capture-*.txt` 串口抓包日志、`logcat_*.txt`：诊断用，未上传。

## 8. 刷机安全约束（与根 README 相同）

- 只写 boot（p11）；**禁止** `erase fastboot` / `erase xloader` / `oem erase_embc` / `flash efuse`。
- cache（p15）只作 payload 暂存；system（p16）走 Recovery adb。
- 绝不把模拟镜像写入设备。
