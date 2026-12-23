# images/ — 镜像成果

镜像本体放在 GitHub Release（体积原因，不进 git 历史）。本目录只有清单和校验值。

## Boot 镜像（p11，7.2MB 左右，fastboot flash boot 写入）

| 文件 | 版本说明 |
| --- | --- |
| `boot-ack54-los18-v372.img` | 最新（2026-12-06）。v371 + probe 修正：多 pid 线程 dump + `debuggerd -b`。**已构建，未实机验证** |
| `boot-ack54-los18-v370.img` | 加 `dalvik.vm.extra-opts=-Xverify:none`，去掉 watchdog 干预（v368/v369 的教训：STOP 冻结进程，kill -9 会让 ART 带走 system_server） |
| `boot-ack54-los18-v366.img` | HWC 底平面方案 + `CH12_OVLY` 位修正 + acquire fence 250ms（桌面尚未验证——之前“动画后黑屏”是框架在 ~345s 死掉） |
| `boot-ack54-los18-v345.img` | GEM UAF 修复（回退 backport 963b2e8c）+ 重复 `drm_gem_free_mmap_offset` 修复；稳定基线 |
| `boot-ack54-los18-v320.img` | VINTF 冲突修复（lights HAL 重复声明），能进 UI/欢迎页 |
| `boot-ack54-los18-v298.img` | zram 320MB + `ro.config.low_ram` + CMA 96MB/128MB |
| `boot-ack54-los18-v287.img` | HWC 叠加不花屏（无层时停靠 fbdev 帧缓冲）；之后 v289 起带卡顿画像探针 |
| `boot-ack54-los18-v240.img` | 零拷贝上屏 + 颜色正常（EDC `bgr=1`） |

每个版本的完整历史脚本见 `../kbuild/build-ack54-los18-history.tar.gz`（v1 → v372）。

## Cache payload（p15，96 MiB）

| 文件 | 说明 |
| --- | --- |
| `cache-payload17.img` | 2026-12-04 构建的 p15 payload（gfx overlay 源，含 Mesa/etnaviv/gralloc/mapper 等）。走 Recovery adb 分块写，见 `../kbuild/flash-p15-payload17.sh` |

## 系统镜像（p16，2 GiB 分区）

| 文件 | 说明 |
| --- | --- |
| `system-raw-v343.img` | 2026-12-04 构建的 LineageOS 18.1 system 原始 ext4 镜像（1.5 GiB，1,610,612,736 B）。这是最后一次刷入 p16 的版本，走 Recovery adb 分块写（`../kbuild/flash-raw-p16.sh`） |

## 未上传的镜像

- `out/target/product/hws10101u/system.img`（1.08 GiB，Android sparse 格式，即上面 system-raw-v343.img 的 sparse 版本）——本地已有，可用 `simg2img` 互相转换。
- 其余 v1–v372 的 280 多个 boot 镜像（共约 2 GiB）：只挑了里程碑，其余在本地
  `platform-tool/k319/` 与 `~/kbuild/kack54-out-v73/`。
