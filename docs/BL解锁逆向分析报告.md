# 华为 MediaPad 10 FHD (S10-101u / HiSilicon K3V2) 固件逆向与 Bootloader 解锁可行性分析

> 分析对象：`Extract Rom/` 下 HuaweiUpdateExtractor 解出的全部分区镜像（bootloader `FASTBOOT.img` 版本 `S10-10XuV100R002C001B011SP01_FASTBOOT`，构建时间 2013.04.11）。
> 结论以静态逆向（ARM32 反汇编 + 交叉引用重建）为依据，未在真机上执行任何写操作。

---

## 0. 结论速览

| 问题 | 结论 |
|---|---|
| 有没有硬编码“万能解锁码”？ | **没有**。`oem unlock <code>` 的 `code` 会与设备侧由 NV + OTP 派生出的 16 字节密钥做 `memcmp`，比对逻辑里不存在后门分支。 |
| 能不能离线把解锁码算出来？ | **不能**。密钥材料 `RSAKEY1/RSAKEY2` 存在 NV 分区且被 OTP 中的密钥加密，破解需要芯片内 OTP。 |
| 有没有可直接绕过签名校验的静态漏洞？ | 本轮审计**未发现**可用于绕过 RSA 校验/锁状态的漏洞。 |
| 那还有救吗？ | **有，而且是最现实的一条路**：老 Kirin 设备的解锁码在 `nvme` 分区的 `WVLOCK` 记录里常有明文副本。拿到 Android root 后直接读分区取出 16 位码即可。这与本固件逆向出的 NV 记录名完全对应。 |
| 顺带发现的缺陷 | `fastboot flash efuse` 写入路径**没有锁状态/签名检查**（但只能烧 HDCP/HDMI 一次性 efuse，误用=永久变砖，不能用来解 BL）。 |

---

## 1. 镜像结构与启动链

`Extract Rom/` 共 16 个分区镜像（每个 `.img` 旁边是 HuaweiUpdateExtractor 分离出的 98 字节升级包头，`55 AA 5A A5 ...`）：

| 镜像 | 大小 | 格式 |
|---|---|---|
| FASTBOOT.img | 284,892 | 裸 ARM 镜像（fastboot 应用 + 安全启动库） |
| boot.img / recovery.img | 4.87 MB / 6.30 MB | **裸 ARM zImage**（首字 `FE 01 00 EA`，非 Android bootimg） |
| system.img / cust.img / cache.img / userdata.img | 508 MB / 520 MB / ... | Android sparse image（magic `3A FF 26 ED`） |
| PTABLE.img | 17,408 | GPT（`EFI PART` @0x200） |
| MODEMIMAGE / MODEMNV | 49.9 MB / 4.9 MB | Balong 调制解调器镜像 |
| oeminfo.img | 11 MB | 无明文字符串，压缩/加密的 OEM 数据 |
| md5rsa.img / crc.img / round.img | 128 B / 68 KB / 512 B | 校验与签名块 |

`FASTBOOT.img` 内部布局（通过交叉引用与函数序言对齐推断）：

- `0x0000-0x0800`：安全启动头（`SecVRLTableV1.1` 签名表 + 0x80 起的 RSA 签名块）
- `0x0800`：K3V2 启动向量表 + `BOOTMAGICNUMBER!`
- `0x0000-0x10800`：**fastboot 应用本体**（载入地址推断为 `0xF6010000`）
- `0x10800-末尾`：**安全启动/密码学库**（载入地址 `0x02000000`；应用通过 `0xD884` 起的 22 条 veneer 桩 `ldr pc,[pc,#-4]` 调用它）

> 基址推断依据：桩表 22 个目标里 14 个在 `目标-0x02000000+0x10800` 处正好是标准 ARM 函数序言 `push {..., lr}`；且库内字符串指针恒为 `0xF6010000+文件偏移`，与应用段一致。

---

## 2. Fastboot 命令面（命令 → 处理代码偏移）

普通命令（`0x1A30` 起的分发器）：

| 命令 | 处理位置 | 说明 |
|---|---|---|
| `getvar:` version / product / serialno / eyetest / recovery | `0x1CC0`–`0x1D80` | product 返回 `hws10101u` |
| `download:` | `0x1C84` | 上限 `0x20000000`（512 MB） |
| `flash:` | `0x1E38` | 见第 4 节校验门 |
| `erase:` | `0x1B38` | 显式禁止 `erase fastboot`（提示改用 flash） |
| `oem` | `0x256C` | 见下表 |

`oem` 子命令（`0x256C`–`0x2670`）：

| 子命令 | 匹配处 | 处理 |
|---|---|---|
| `oem erase_emmc` | `0x256C` | 抹 `efi` / `xloader` / `fastboot` → **几乎必砖** |
| `oem unlock <code>` | `0x25D4` → `0x289C` | 需要 16 位解锁码 |
| `oem relock <code>` | `0x25F0` → `0x276C` | 重新上锁 |
| `oem get-lockstate` | `0x260C` → `0x2738` | 返回 `lockstate`：0=locked / 1=unlocked / 2=relocked |
| `oem resecure` | `0x2624` → `0x263C` | 重新建立安全状态 |

---

## 3. 解锁逻辑完整逆向（核心）

### 3.1 调用链

```
fastboot 收到 "oem unlock <code>"
  0x25D4  strncmp(cmd+4, "unlock ", 7) == 0
  0x289C  A()                      ; 清 token 区（0x80000 逐块写 0xFF）
          if (A() != 0) -> "FAILunlock failure, ErrnNo:1"
  0x28AC  B(mode = 1, code = cmd+11)
          if (B() != 0) -> "FAILunlock failure, ErrNo:2"
          else -> "OKAY"
```

`B()` 即安全库导出函数 `secure_boot_set_lockstate`：
veneer `0xD924` → `0x02006780` → **文件偏移 `0x16F80`**。

### 3.2 `secure_boot_set_lockstate` 伪代码（0x16F80）

```c
int secure_boot_set_lockstate(int mode /*1=unlock,2=relock*/, const char *code)
{
    uint8_t key[16];
    uint8_t lockinfo[0x80];

    if (!code) return 1;

    if (get_aes_key(key) != 0) {  // 0x16C1C
        printk("secure_boot get_aes_key failed!");
        return 1;
    }

    if (memcmp(code, key, 16) != 0) {         // 0x16FB8，关键比较
        printk("secure_boot_set_lockstate: the passwd is wrong ,please check it again!");
        return 1;                              // 0x17050
    }

    aes_encrypt_block(lockinfo, 0x80, key, mode);  // 0x21D10
    ...
    nv_write_item("WVLOCK", lockinfo, ...);
    return 0;
}
```

**即：解锁码 == 设备内部的 16 字节密钥，逐字节 `memcmp`。** 没有 `strcmp` 长度问题、没有“空码通过”的短路分支。

### 3.3 `get_aes_key`（0x16C1C）

1. 通过 `nve_direct_access()` 读取 NV 记录 **`RSAKEY1`**（0xAB64）与 **`RSAKEY2`**（0xABA4）；
2. `0x16ADC` 做 CRC 校验；失败 → `CRC check failed !`
3. `0x263D8` 调 **SSDMA 加密引擎**做 AES 解密，密钥来自 **OTP/eFuse**（失败信息：`secureboot get_aes_key: get otp public key failed` / `Aes key decrypt failed !`）；
4. 校验解密结果长度必须为 `0x12`（18 字节）、版本号 `0x16A74(...,2)`；
5. 返回其中 **16 字节**。

> 结论：密钥是**出厂按机写入**的，且由 OTP 保护。仅凭固件包无法反推出某台具体机器的解锁码。

### 3.4 `secure_boot_get_lockstate`（0x16E04）

```
读 NV 记录 "WVLOCK"（0xAC40，0x44 字节）
→ get_aes_key()
→ AES 解密 0x80 字节
→ 取 16 字节 token
→ memcmp(token, TOKEN_UNLOCKED)  == 0 -> 返回 1
→ memcmp(token, TOKEN_RELOCKED)  == 0 -> 返回 2
→ 否则返回 0（locked）
```

即锁状态是 `WVLOCK` 记录里的一段加密 token，而不是一个明文布尔位。

### 3.5 和社区“WVLOCK 取码法”的关系

社区在老 Kirin（Android ≤5）设备上验证过：

```sh
su -c "grep -m1 -aoE 'WVLOCK.{14}[0-9]{16}' /dev/block/.../by-name/nvme | grep -aoE '[0-9]{16}'"
```

即 `WVLOCK` 记录附近存在 16 位明文解锁码。本固件的 NV 记录名（`WVLOCK` / `RSAKEY1` / `RSAKEY2`）与该做法**完全一致**，说明：

- NV 记录结构：`name[16] + ... + value`，`WVLOCK` 记录紧邻/包含解锁码字段；
- 2013 年 B011 这一版很可能已经把比对的码换成 OTP 加密的 `RSAKEY1/2` 派生密钥（即“后来被 patch 掉”的那批）；
- 但**仍值得先试一次**：若该机 NV 里还留着明文码，直接就能解锁，成本极低。

---

## 4. 刷写与校验路径

### 4.1 安全启动总开关

`0x7E08 → 0x8158 → 0x8294`：

```asm
movw r3, #0x9000 ; movt r3, #0xfca0   ; 0xFCA09000
ldr  r0, [r3, #0x64]                  ; 0xFCA09064
and  r0, r0, #1                       ; bit0 = SecureBoot 使能（由 OTP 锁定）
```

- bit0 = 0 → 安全启动关闭，`flash` 只对 `sec_vtab_*` 做名字过滤，其余分区**不验签**（理论上可随便刷）；
- bit0 = 1 → 进入下面的锁状态分支。

### 4.2 锁定时（本机状态）

`0x1E5C` 起：

1. `secure_boot_get_lockstate()` == 1（unlocked）→ 走 `0x2668` 的“已解锁”分支（才允许写 `sec_vtab_p/m`，且仍需签名）；
2. 分区名 `fastboot` → 走特殊路径（`0x1F2C`，按镜像内嵌 `SecVRLTableV1.1` 校验 fastboot2）；
3. 分区名 `sec_vtab_p` / `sec_vtab_m` → 直接 `INFOSkip sec partition` + `OKAY`（**静默不写**，即无法篡改校验表）；
4. 其余分区 → `0x2808` → `0xD90C`（安全库 `secure_boot_verify_flashimg`，文件 `0x1A494`）：拷贝镜像头 0x800 字节 → 取该分区 VRL 表 → RSA 验签 + SHA 校验。失败 = `FAILflash failure, ErrNo:3`。

`secure_boot_verify_flashimg` 会检查：`SecVRLTableV1.1` magic、表长度 `0x700`、项长度 `0x100`、头长度 `0x800`、块序号连续性，并对每个数据块算 SHA 与签名表里的 `phash` 比对（`decrypt_cmp_phash`）。

**结论：锁定时任何 boot/recovery/system 的自制镜像都无法刷入，且 `sec_vtab` 篡改路径被显式屏蔽。**

### 4.3 Sparse 解析器（0x6960）

校验点：magic `0xED26FF3A`、major=1、file_hdr_sz=0x1C、chunk 类型 `0xCAC1/0xCAC3`、`chunk_sz*blk_sz+12 == total_sz`、累计块数 ≤ 目标分区块数。

**不足**：未校验 `chunk_sz*blk_sz` 是否超出“本次 download 的缓冲区长度”，只能造成从缓冲区尾部**越界读**并写入 flash（数据污染），不构成控制流劫持，也没有发现可覆盖返回地址的写操作。

---

## 5. 发现的缺陷 / 可疑点（按可利用性排序）

| # | 位置 | 问题 | 能否用于解 BL |
|---|---|---|---|
| 1 | `flash efuse`（0x1C04 → 0x1E0C → 0x714C） | 写入 576 字节 efuse **完全没有锁状态/签名门禁**，直接操作 `0xFC80xxxx` eFuse 控制器；仅检查 `size == 0x240` | **不能**。目标区是 HDMI/HDCP key 区（`0xFCA0B804` bit4 已编程则拒绝）。写错 = 永久变砖 |
| 2 | `fastboot erase fastboot`（0x1B58 → 0x2308） | 该分支在锁状态检查（0x2364）**之前**就跳走，锁定时同样可用；且 `0x2314` 处第二个分区名字符串是 **`xloader`**，即一次 `erase fastboot` 会同时擦掉 `fastboot` + `xloader` | **不能**，直接硬砖（虽然 “erase fastboot” 这个名字看起来像无害操作） |
| 3 | sparse 解析器 0x6960 | 原始块长度未与下载缓冲长度比对（越界读） | 不能（只污染 flash） |
| 4 | `oem erase_emmc`（0x28D0） | 会顺序擦除 `efi`/`xloader`/`fastboot`，`xloader` 被擦 = 硬砖 | 不能，且极度危险 |
| 5 | 解锁码比对 0x16FB8 | 无后门/短路/弱比较；16 字节 `memcmp` | 不能 |

**总评：这套 2013 年的 K3V2 安全启动（RSA-2048 + OTP 保护的 NV 密钥 + VRL 表）在静态层面是自洽的，没有“一键解锁”的软件后门。**

---

## 6. 可执行方案（按优先级）

### 方案 A（首选，成本最低）：Root 后从 nvme 取解锁码

> 依据：`WVLOCK` 是解锁/锁状态唯一的 NV 记录名，社区已在同类老 Kirin 机型上验证过明文码。

1. **确认当前锁状态**（只读，安全）：
   ```bash
   fastboot oem get-lockstate     # 返回 locked / unlocked / relocked
   fastboot getvar version        # S10-10XuV100R002C001B011SP01_FASTBOOT
   fastboot getvar serialno       # 记下 SN（申请/计算码时要用）
   ```
2. **拿 root**（本机大概率 Android 4.0.4 / 4.1，内核 3.0.8）：
   - Android 4.0.x：`zergRush`（CVE-2011-3874）/ `Mempodroid`（CVE-2012-0056）成功率很高；
   - Android 4.1–4.3：`CVE-2013-6282`（put_user/get_user，经 ashmem/kgsl）或 Framaroot 对应漏洞；
   - 这一步**不需要解锁 BL**，改动只在 `/data`。
3. **定位 nvme 分区并取证**：
   ```bash
   adb shell su -c 'ls -l /dev/block/platform/*/by-name/ | grep -i -E "nvme|oeminfo"'
   # 常见为 mmcblk0p7 一类；先整分区 dd 备份：
   adb shell su -c 'dd if=/dev/block/mmcblk0pX of=/sdcard/nvme.img'
   adb pull /sdcard/nvme.img
   ```
4. **在 dump 里找码**：
   ```bash
   # 直接按社区正则
   grep -m1 -aoE 'WVLOCK.{14}[0-9]{16}' nvme.img | grep -aoE '[0-9]{16}'
   # 兜底：看 WVLOCK 记录附近 64 字节
   python - <<'PY'
   d=open('nvme.img','rb').read(); i=d.find(b'WVLOCK')
   print(i, d[i:i+96].hex(), d[i:i+96])
   PY
   ```
5. **解锁**：
   ```bash
   fastboot oem unlock <16位码>
   fastboot oem get-lockstate     # 期望 unlocked
   ```
   解锁成功后 **才** 允许：`fastboot flash boot/recovery ...`、写 `sec_vtab_*`（带签名）等。

> 如果 dump 里 `WVLOCK` 附近是 16 字节**不可读二进制**（本固件 `get_aes_key` 的加密形态），说明该版已 patch，转方案 B/C。

### 方案 B：降级到更老的官方固件

- 官方 `UPDATE.APP` 是华为签名的，**锁状态下依旧可以刷**（dload：`/dload/update.app`，fastboot 里有 `UPDATE:SD`、`force_update`、`/dload/once.cfg`、`/dload/unlmt.cfg` 等路径）。
- 目标：找 2012 年首发版本（`V100R001C00B0xx`）。更老的 fastboot 有可能：
  - 解锁码在 NV 里是明文（配合方案 A 更容易）；
  - 或 `oem unlock` 的参数处理更宽松（部分早期版本接受无参数解锁）。
- 风险：降级后仍需同样的 RSA 校验；若失败可在刷回官方最新包恢复（属于可逆操作）。

### 方案 C：底层手段（最后手段）

- **eMMC/ISP 直读直写**（拆机接 eMMC 或通过 K3V2 的 BOOTROM 下载模式）：可以整体备份/还原，但镜像仍受 RSA 校验，只能用来“改 NV 后回写”——前提是 NV 里存的是可复用的密文；
- **电压/时钟毛刺（glitch）**：跳过 `memcmp`/验签分支，成功率取决于硬件功底；
- **JTAG**：K3V2 部分封装引出 JTAG，可直接改 RAM/寄存器。

### ⚠️ 禁止操作清单（无锁保护，执行即不可逆）

| 命令 | 后果 | 机制 |
|---|---|---|
| `fastboot erase fastboot` | **硬砖**（xloader 被删，进不了 fastboot/恢复） | `0x1B58` 命中 `strncmp(name,"fastboot",8)` 后直接跳到 `0x2308`，**绕过 `0x2364` 的锁状态检查**；`0x2308` 先查 `fastboot` 分区（`0x230C`），再查 `0x2314` 指向的 **`xloader`** 分区，两个依次 `bl 0x5C54` 擦除 |
| `fastboot oem erase_emmc` | **硬砖** | `0x28D0` 顺序擦 `efi` / `xloader` / `fastboot`；前置只有 `0x6224` 的 misc 状态读取，与锁状态无关 |
| `fastboot erase xloader` | **硬砖** | 与上两条等价（`erase` 在解锁后对任意分区开放） |
| `fastboot flash efuse <file>` | **永久变砖** | `0x1C04` 只校验 `size == 0x240` 就进 `0x1E0C → 0x714C` 写 `0xFC80xxxx` eFuse 控制器；目标为 HDMI/HDCP key 区，`0xFCA0B804` bit4 已编程则拒绝，其余情况不可逆 |

> 这四条的共同点：**都不检查锁状态，所以“锁着也执行得了”**——恰恰是这类固件最容易被误操作报废的地方。备份 `nvme`/`oeminfo` 之前，不要碰任何 erase 类命令。

---

## 7. 附录

### 7.1 关键地址表（FASTBOOT.img 文件偏移）

| 偏移 | 作用 |
|---|---|
| 0x0800 | K3V2 启动向量 / `BOOTMAGICNUMBER!` |
| 0x1888 | 十六进制字符串解析 |
| 0x1960 / 0x19CC | 十六进制解析 / 整数转 hex 字符串 |
| 0x1A30 | fastboot 主命令分发 |
| 0x1C84 | `download:` |
| 0x1CC0 | `getvar:` |
| 0x1E38 | `flash:`（含安全启动/锁状态门） |
| 0x256C | `oem` 子命令分发 |
| 0x2738 | `oem get-lockstate` |
| 0x276C | `oem relock` |
| 0x289C | `oem unlock` |
| 0x28D0 | `oem erase_emmc` |
| 0x6960 | sparse 镜像解析 |
| 0x714C | efuse 写入（HDCP/HDMI，无门禁） |
| 0x8158→0x8294 | 读 `0xFCA09064` bit0 = SecureBoot 使能 |
| 0x1A494（库） | `secure_boot_verify_flashimg` |
| 0x16C1C（库） | `secure_boot_get_aes_key`（NV `RSAKEY1/2` + OTP） |
| 0x16E04（库） | `secure_boot_get_lockstate`（NV `WVLOCK`） |
| **0x16F80（库）** | **`secure_boot_set_lockstate`（解锁码比对在此）** |

### 7.2 逆向方法

1. 用 HuaweiUpdateExtractor 的 98 字节 `.header` 确认镜像类型（`K3S10` / 版本 / 大小）。
2. 逐 4 字节线性扫描 ARM `LDR rX,[pc,#imm]` + `ADD rX,pc,rX` 组合，重建“代码 → 字符串”交叉引用（PIC 代码的字符串寻址方式）。
3. 通过 veneer 桩表（`0xD884` 起，每 8 字节 `ldr pc,[pc,#-4]` + 目标地址）确定应用 / 安全库两段的载入基址与边界。
4. capstone 线性反汇编 + `skipdata`，人工核对函数序言与调用约定。
5. 关键路径人工还原伪代码（解锁、锁状态、刷写校验、sparse、efuse）。

### 7.3 参考

- Huawei 解锁码历史与 `WVLOCK` / nvme 明文取码法：bootloader-unlock-wall-of-shame（Huawei 章节）
- 老华为设备解锁码计算（IMEI + SN 派生）相关公开资料（仅适用于更早期、无 OTP 派生密钥的机型）

---

## 8. 实测结果：从本机 `nvme.img` 提取解锁码（2026-10-28）

root 后 dd 出 `nvme.img`（4 MB，`/dev/block/mmcblk0p3`），按第 3 节的逆向结果离线复算，**成功解出解锁码**。

### 8.1 NV 分区结构（`Hisi-K3v200-NV-Partition`）

- 分区起始 `0x20000` 起是 **7 个 128 KB 的 NV bank**，bank `k` 占 `[0x20000+k*0x20000, 0x3FFFF+k*0x20000]`；
- 每个 bank 末尾 `-0x80` 处是头：`magic[24] + 00000000 00000000 00000001 00000001 00000001 00000135 ... + 序列号@+0x7C`；
- 记录格式（槽 0x80 字节）：`id(u32) | name[8] | flag(u32=1) | len(u32) | pad[4] | value[len]`。

实测 7 个 bank 的序列号与内容：

| bank | 偏移 | 序列号 | RSAKEY1/2 | 解出的码 |
|---|---|---|---|---|
| 6 | 0x0E… | 21 | 旧 | 8285148188212156 |
| 0 | 0x02… | 22 | 旧 | 8285148188212156 |
| 1 | 0x04… | 23 | 旧 | 8285148188212156 |
| 2 | 0x06… | 24 | 旧 | 8285148188212156 |
| 3 | 0x08… | 25 | 混合（写入中断） | 填充非法 |
| 4 | 0x0A… | 26 | 新 | 1461752311321325 |
| **5** | **0x0C…** | **27（最新）** | **新** | **1461752311321325** |

### 8.2 复算链（与固件逻辑一一对应）

```
ctx = OTP3[0x34:0x68] (52B) ‖ OTP4[0:0x68] (104B) ‖ OTP5[0:0x68] (104B)   // 0x16ADC
bits = LE32(ctx[0:4]) = 1024
n = ctx[4:0x84]        // 1024 位模数
e = ctx[0x84:0x104]    // = 0x10001
C = RSAKEY1 ‖ RSAKEY2  // 128 字节，按大端
M = C^e mod n          // 0x261B0，RSA 公钥运算
→ 00 01 FF…FF 00 ‖ 16 字符码 ‖ CRC16   // 0x263D8 的 PKCS#1 v1.5 去填充
→ 0x16A74 校验尾 2 字节 = CRC16/X-25(前 16 字节)
```

校验自洽性（决定性证据）：

- `CRC16/X-25("8285148188212156") = 0xC30E`，密文尾两字节正是 `0E C3`；
- `CRC16/X-25("1461752311321325") = 0xB177`，密文尾两字节正是 `77 B1`。

### 8.3 结论

- **当前有效解锁码：`1461752311321325`**（最新 bank，序列号 27）；
- 旧码 `8285148188212156` 属于更早的出厂/返修批次写入，仅作备用；
- `WVLOCK` 记录 68 字节全 0 → 设备从未解锁/重锁过，仍处于 locked。

> 注意：`oem unlock` 会先清 token 区再校验码，**解锁会清空用户数据**；码错只会返回 `FAILunlock failure, ErrNo:2`，不会变砖，但仍建议先试最新那个。

---

## 9. 后续实测：boot 分区可以跑未签名镜像（2026-10-28，已通机）

### 9.1 关键发现：设备里的 boot 分区**没有**华为安全头

把设备真实分区 dump 出来对比：

| 镜像 | 开头 | 结构 |
|---|---|---|
| 升级包 `boot.img` | `FE 01 00 EA` | `[0x800 安全头: RSA 签名@0x80 + SecVRLTable@0x624][Android 镜像 @0x800]` |
| **设备 `mmcblk0p11`（boot）** | `ANDROID!` @0x0 | **纯 Android boot image**（kernel 4,680,536 B + ramdisk 183,865 B + page 2048） |

即：BL 在刷写带安全头的镜像时会把前 0x800 字节剥掉，分区里只存纯 Android 镜像。

### 9.2 实测：改过的纯 Android 镜像可直接启动

1. 取设备上的 `mmcblk0p11` 原始内容存为 `boot_raw_stock.img`；
2. 只把 Android header 的 `name[16]`（偏移 0x30）改一个字节 → `boot_raw_mod.img`（其余 8,388,607 字节完全一致）；
3. `fastboot flash boot boot_raw_mod.img` → **OKAY**；
4. 重启 → **正常进系统**（`ro.product.model=MediaPad 10 FHD`，Android 4.1.2），再 dump 分区确认 0x30 处已是 `X`。

**结论：boot 分区的启动链路不做签名校验，任意自制 kernel/ramdisk 都能启动。**

### 9.3 刷写规则（重要）

| 输入 | 解锁状态下的结果 |
|---|---|
| **纯 Android 镜像**（`ANDROID!` @0） | 原样写入 → **能启动** ✅ |
| 带 0x800 华为安全头的镜像（升级包里的那种） | 解锁后不验签，**原样整段写入**（含安全头）→ 分区里就是无效的 boot image → 卡 logo ❌ |

> 这解释了之前"刷 `boot_mod.img` 卡 logo"：不是启动验签拦的，而是**把带头的镜像整段写进去，成了非法 boot image**。
> 以后自制镜像一律做成**纯 Android 格式**再刷。

### 9.4 已定位/已排除的存储位置

| 区域 | 内容 |
|---|---|
| `mmcblk0boot0` | 前 67,335 字节与升级包 `FASTBOOT.img[0:0x10706]` **逐字节一致**（fastboot 应用本体），其后全 `0xFF` |
| `mmcblk0boot1` | 全 `0xFF`（空） |
| `vrcb` / `reserve2` / `reserve3` / `recovery2` | 基本全 `0xFF`（空） |
| `reserve1` | 工厂跑分固件（`HIBENCH`，PLL/WDT/USB 测试代码） |
| `nvme` | 7 bank NV，含 `WVLOCK`/`RSAKEY1/2`/`OTP3-5`/`HIBENCH` 等 188 项 |
| 磁盘前 128 MB | **找不到** `secure_boot_set_lockstate` 字符串 → 安全库（FASTBOOT.img 0x10800 起 218 KB）加载源仍未定位 |

### 9.5 下一步可行方向

1. **自制 boot（最快验证）**：解开 ramdisk（gzip+cpio）→ 改 `default.prop`（`ro.debuggable=1`、`ro.secure=0`）、塞 busybox → 重打包成纯 Android 镜像 → `fastboot flash boot`；
2. **自制 recovery**：用内核源码 `android_kernel_huawei_s10-101x`（自带 `-OUT/.config`）编 zImage，套 stock ramdisk 的页对齐格式，做 CWM/TWRP；
3. **编内核**：源码树完整，可先验证能否复现官方 zImage，再谈 4.4/5.x 移植；
4. ⚠️ 仍不要碰 `fastboot` / `xloader` / `boot0` 这三个，其它分区（boot/recovery/system）现在都可自由刷。
