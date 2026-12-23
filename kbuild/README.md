# kbuild/ — 构建与调试脚本

构建在 WSL（Ubuntu 20.04）里跑，约定路径：内核源码 `~/kbuild/kack54`（ACK 5.4.301），
O= `~/kbuild/kack54-out-v73`，LineageOS 18.1 在 `~/lineage18.1`，产物在 `/mnt/c/.../platform-tool/k319/`。

## 文件说明

| 文件 | 说明 |
| --- | --- |
| `build-ack54-los18-v372.sh` | 最新构建脚本：打内核 → 组 payload（/hws_payload）→ 打包 boot 镜像 → 校验 SHA256。含一路以来的全部 payload 注入逻辑（v1–v372 的注释都在里面） |
| `build-ack54-los18-history.tar.gz` | 全部 290 个历史版本构建脚本（v1 → v372），记录每次改动的意图和判据 |
| `helper-python.tar.gz` | 所有辅助 Python 脚本（`make-v*.py`、`mk-v*.py`、`add-*.py`、`patch-*.py`、`fix-*.py` 等） |
| `hws-crash-probe.sh` | 设备侧诊断探针（/system/bin/，late-init 启动）：crash/anr/dropbox/logcat 采样、sysrq、`<hwshwc>` 配合、`<hwsart>`/`<hwsdbg>` 等 |
| `hws-anr-probe.sh`, `hws-load-probe.sh`, `hws-sui-probe.sh` | 其它设备侧探针（ANR / 负载 / SystemUI） |
| `hws-zram.sh` | 启动时建 zram（320MB lz4，v367 起由 `post-fs-data` 触发） |
| `build-hwc.sh`, `build-gralloc.sh`, `build-services.sh`, `build-init.sh`, `build-init-diag.sh`, `build-audio*.sh`, `build-keymaster.sh`, `build-lights.sh`, `build-libaudiohal.sh`, `build-health*.sh` | `m <module>` 增量编译各 HAL / 服务的脚本 |
| `flash-p15-payload17.sh` | 通过 Recovery adb 分块写 cache（p15）payload + 刷 boot（p11），含 md5 回读校验 |
| `flash-raw-p16.sh`, `flash-system-p16.sh` | 写 p16 system 分区（Recovery adb 分块写，simg2img 处理 sparse） |
| `los18-firststage-ramdisk.py` | 组装 Android 11 first-stage ramdisk（含 `hws10101u_p16_ro` / serial log） |
| `gen-mcu-fw.py`, `extract-ipps.py` | IPPS MCU 固件生成/提取 |
| `pack-419-boot.py` | 4.19 早期路线的 boot 打包（已停用，保留） |

## 历史构建脚本里的关键里程碑

- v1–v180：早期启动 / 串口 / eMMC / 触摸 / 按键
- v208–v240：EDC 驱动、etnaviv + Mesa、gralloc、零拷贝 CMA fbheap
- v286–v298：HWC 叠加不花屏、zram + low_ram
- v320：VINTF 修复；v345：GEM UAF 修复
- v352–v366：HWC 日志 / 底平面方案 / CH12_OVLY 位修正
- v367–v372：zram 提前、`-Xverify:none`、ART/线程诊断探针（当前死点的定位）

刷机安全约束见根目录 README。
