# hws10101u / LineageOS 18.1 bring-up

Huawei MediaPad 10 FHD (S10-101u)，HiSilicon K3V2 + Vivante GC4000。

## 当前状态

这是 Android 11 的**编译骨架**，目标是先让 `lunch lineage_hws10101u-userdebug`
和整系统编译跑通，方便后续增量开发。它不是可开机镜像：

- 内核使用 3.18.140 的 prebuilt（`prebuilt/kernel` = zImage + appended DTB）。
- 还没有 Android 11 版本的 HWC2、gralloc mapper、音频/传感器等 HAL。
- vendor blobs 暂未打包；原厂 4.1 的 32 位库需要逐个评估 ABI/命名空间兼容性。
- 实机 system 分区只有 512 MiB，而 Android 11 镜像约 1.2+ GiB；
  真机刷入前必须重新分区或裁剪系统。

## 编译与增量开发

在原生 `Ubuntu-20.04` WSL 的 `/home/thebrokenmirror/lineage18.1` 下执行：

```bash
# 整系统及镜像；重复运行会复用已有 out
bash device/huawei/hws10101u/build-local.sh

# 只重建指定模块及依赖
bash device/huawei/hws10101u/build-local.sh toolbox

# 只重新打包系统或 boot 镜像
bash device/huawei/hws10101u/build-local.sh systemimage
bash device/huawei/hws10101u/build-local.sh bootimage
```

脚本固定使用 `lineage_hws10101u-userdebug` 和 `out`，默认 `-j4`；内存紧张时可用 `JOBS=2`。不要在日常增量开发中执行 `m clean` 或删除 `out`。模块构建不会自动更新镜像；需要镜像时再运行对应打包目标。

产物目录：`out/target/product/hws10101u/`。这些是编译基线产物，不是已验证可刷的镜像。

## 后续顺序

1. 分区/镜像布局：确认 boot 8 MiB、appended DTB、system 扩容方案。
2. 最小开机：init/fstab/ueventd、SELinux、console 取证。
3. HWC2 composer HAL + gralloc mapper（替代 CM13 的 HWC 1.1/gralloc0）。
4. GPU：Vivante GC4000 的 32 位 EGL/GLES blobs 在 Android 11 linker namespace 下的适配。
5. 触摸/按键/背光/Wi-Fi/音频逐项迁移。
