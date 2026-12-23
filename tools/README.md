# tools/ — Windows 侧工具脚本

这些脚本原来放在项目工作区根目录（`C:\Users\guduy\Documents\MyProject\MediaPad 10 FHD s10-101u\`），
这里只收录我们自己写的脚本；采集日志（`capture-*.txt` / `logcat_*.txt`）、提取的原厂镜像、
解包工具等没有上传。

## 串口 / 抓日志

| 文件 | 说明 |
| --- | --- |
| `listen-serial.ps1` | 健壮的 COM3 监听：端口消失后自动重开、永不 Close()（设备重启/USB 重枚举不丢口）；`-Out` 指定输出文件 |
| `capture-serial.ps1` | 早期一次性抓取脚本（追加模式） |

## 镜像修改 / 构建辅助（Windows 侧）

| 文件 | 说明 |
| --- | --- |
| `make-v*.py` | 由上一版 build 脚本生成下一版（改镜像名 + 打补丁）的脚本 |
| `patch-*.py` | 对 LineageOS 源码树做定点修改的脚本：`patch-batterymeter.py`（BatteryMeterView NPE）、`patch-navbar.py`（导航栏 overlay）、`patch-revert-963b.py`（GEM UAF 回退）、`patch-gem-instr.py`、`patch-etnaviv-510-*.py`、`patch-put-compat.py` |
| `config_navbar_overlay.xml` | `config_showNavigationBar=true` 的 overlay 资源 |
| `fix-devinfo.py` | 设备信息修补 |
| `decode-hwsdb.py` | 解码探针从 /data/system/dropbox 回传的 base64 报告 |

## 刷机

| 文件 | 说明 |
| --- | --- |
| `flash-system-p16.sh` / `flash-system-p16.py` / `flash-p16-resume.sh` | 写 system（p16）的 Recovery adb 分块流程（含断点续写） |
| `flash-v323-system-v325-boot.sh` | 一次组合刷 system + boot |
| `verify-p16-pieces.sh` | 校验 p16 写入片段 |
| `auto-flash-boot.sh` | fastboot 自动刷 boot 的小脚本（注意：只写 p11 boot 分区） |

刷机安全约束（四条绝对禁止的 fastboot 命令、只写 boot、不写模拟镜像等）见根目录 `README.md`。
