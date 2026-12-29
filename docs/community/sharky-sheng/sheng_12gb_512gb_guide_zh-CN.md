# 小米平板 6S Pro 12GB+512GB：把“电脑临时引导 macOS”升级成片上 Sharky 双系统菜单

> 适用：Xiaomi Pad 6S Pro 12.4（`sheng`、SM8550），12GB RAM + 512GB，Bootloader 已解锁；目前 HyperOS 与 macOS 已能通过电脑 `fastboot boot` 进入，但平板上还没有系统选择菜单。
>
> 本文给兄弟的是**在现有可用系统上增量安装 Sharky 启动菜单**的流程，不要求重装 macOS。核心思路：把原厂 Android 内核 + BootShim + Sharky/UEFI/DarwinBoot 打成一个 boot 镜像；把当前 macOS 的 FAT32 载荷放进一个可备份的未用诊断分区。之后同一活动槽内同时能启动 HyperOS 和 macOS，**日常不再需要电脑切系统**。
>
> ⚠️ 本文由一台 16GB+1TB 同型号实机完整验证后整理；12GB+512GB 必须使用它自己的 `12gb` 构建产物、自己的原厂 boot 和自己的备份，**不要直接刷 16GB 机器的成品 boot/rawdump 备份**。流程相同，文件不通用。

---

## 1. 最终效果

安装完成后，正常开机先显示新的 Sharky 图形菜单，能看到 **HyperOS** 和 **macOS 27.3**：

- 默认倒计时 → macOS。
- 在菜单出现时用**音量键**选 **HyperOS**，短按**电源键**确认 → Android。
- 在 Android 正常重启 → 回到同一个 Sharky 菜单，再选/等倒计时进 macOS。
- 在 macOS 正常重启 → 回到菜单，再选 HyperOS 进 Android。
- **不需要电脑、数据线、Fastboot 或 9008 来切换。**
- 两个系统在同一个已修补的活动槽里，不再依赖来回切换 A/B 槽；Android 报 `ro.boot.slot_suffix=_b` 或 `_a` 与该槽一致是正常的。

重要区别：视频 `BV1cCSuzzEwn` 和 YF-97 的 `dual/` 演示主要是 **macOS + Windows 11**，不保留 HyperOS，而且那台是 12GB+256GB；不能照抄它的分区号或整盘备份。本文结合了更直接的 **Sharky 单槽多启动** 源码、官方 CI 产物以及实机结果。

---

## 2. 引用项目与资料

| 项目/资料 | 用途 | 链接 |
|---|---|---|
| UniXNU-sheng | sheng 设备适配、macOS 27.3 root/boot | https://github.com/UniXNU/UniXNU-sheng |
| UniXNU 核心 | DarwinBoot、XNU、payload | https://github.com/UniXNU/UniXNU |
| uefi-sheng | 上游 UEFI | https://github.com/UniXNU/uefi-sheng |
| 幻梦 OuO：Sharky UEFI-sheng | **本次实际使用的 Sharky Boot Menu、单槽双启动、DarwinBoot、16GB/动态内存支持** | https://github.com/zus12873/SharkyWoA-UEFI-sheng/tree/feat/macos-hyperos-dualboot |
| Sharky 实机成功 CI 产物 | 下文具体的 `BootShim.Dualboot.bin`、`SILICIUM_UEFI_12GB.fd` 等 | https://github.com/zus12873/SharkyWoA-UEFI-sheng/actions/runs/51300427174 |
| SharkyWoA-sheng 单槽安装分支 | 官方离线补丁器 `patch_dualboot.py` | https://github.com/SharkyWoA/SharkyWoA-sheng/tree/feat/single-slot-multiboot |
| 补丁器源码 | 本次用它对原厂 boot 做离线补丁并自检 | https://raw.githubusercontent.com/SharkyWoA/SharkyWoA-sheng/feat/single-slot-multiboot/installer/patch_dualboot.py |
| YF-97 双系统实录 | 菜单外观、按键方式、实际踩坑；仅作参考，不等同于 Android+macOS | https://github.com/YF-97/sheng-macos-cn306-guide/tree/main/dual |
| 幻梦 OuO UniXNU 工作区 | 12GiB 适配、驱动、macOS 资料 | https://github.com/zus12873/unixnu-huanmeng |
| Sheng-MultiBoot | 多系统分区的交互式**模拟盘**演练；目前不写真机，不要把它当刷机包 | https://github.com/zus12873/Sheng-MultiBoot |
| 12GB sheng 的 dsh 双根分支 | 我们验证过的 package fork/分支；12GB 需以 `ram=12gb` 重新构建自己的产物 | https://github.com/2020sandor/UniXNU-sheng-multiboot-dsh/tree/dsh-dual-oclike |
| 参考视频 | 星空米兔双系统演示 | https://www.bilibili.com/video/BV1cCSuzzEwn/ |

---

## 3. 先理解：为什么要换 `boot` 和借 `rawdump`

### 3.1 原来的电脑引导

`fastboot boot boot-12gb.img` 是 RAM 临时启动，不改任何分区，所以手机离开电脑就无法再次自动进菜单。macOS 的 root 和 Data 已在独立分区里，这是好事；本次不重装它们。

### 3.2 Sharky 单槽多启动

Sharky 的 `BootShim.Dualboot` 会变成一个“二合一”的 Android boot：

1. 保留原厂 Android 的内核，并在入口处加一个跳转；
2. 正常冷启动先进入 `SILICIUM_UEFI.fd`，显示 Sharky 菜单；
3. 菜单选择 HyperOS：向 PMK8550 SDAM2 写一次性 `SHKY` 标记并冷复位；BootShim 看到标记后跳回**同一个槽的原厂 Android 内核**；
4. 菜单选择 macOS：直接由同一 UEFI 里的 DarwinBoot 加载 macOS；
5. Android 或 macOS 再次重启：又回到菜单。

因此只改当前能启动 Android 的槽的 `boot`，不需要改 GPT、不需要改另一个槽。补丁器还能无损保留原厂内核，并可 `unpatch` 还原。

### 3.3 菜单如何找到 macOS

Sharky 的菜单会扫描 UEFI 能读取的 FAT32 分区，找 `\EFI\UniXNU\unixnu.toml` 及同目录的 `Payloads/*`。12GB 机器当前通过电脑进 macOS 的 **package 工作流产物**里，已经有现成的 `payload/payload.img`：它是一个 256MiB FAT32 镜像，里面有 `kernel.macho`、GPU addon、`scratch-data.img` 等，不需要自己重做 FAT。

本机没有空闲 ESP，所以实机验证采用：**把它写到一个至少 256MiB、正常系统不用的诊断分区 `rawdump` 起始处**。它不会动 Android `userdata`、不会动 macOS `unixnu`、不会动 GPT。原始 rawdump 必须先整段备份。

---

## 4. 开始前的硬性检查

### 4.1 先确认他的“电脑引导 macOS”是哪一种

在能成功通过电脑进入 macOS 的那台电脑上，找到他平时 `fastboot boot` 的 `boot-12gb.img` 及同一构建产物 zip。

- 推荐形态：`package.yml` 生成的 `images-macos-16k-12gb.zip`（名字可能略有差异），解压后应有：
  - `boot/boot-12gb.img`：约 70MB，不是 1MB 的旧 split-v4 引导文件；
  - `payload/payload.img`：**恰好 268,435,456 字节**，FAT32 卷标 `SHENGESP`；
  - `kernel/kernel.macho`；
  - `package.manifest.json`。
- 我们先验证过的分支是 `2020sandor/UniXNU-sheng-multiboot-dsh` 的 `dsh-dual-oclike`，package 构建参数 `os=macos`、`page_size=16k`、`ram=12gb`、`init_data=true`、`data_size_gib` 按该机分区、core `6a8a3639b16b2bae452034e3701b03d8d9a4b111`。如果他的工作产物里只有 `boot-12gb.img`、没有 `payload/payload.img`，不要猜；在 GitHub Actions 用自己的 fork 以 `ram=12gb` 重新跑 `package.yml` 取得完整产物。
- **只取 12GB 的 boot。绝对不要把我们的 `boot-16gb.img`、我们的 `payload.img` 或我们的备份写到他机器上。**

> 若他目前用的是很老的“1MB v4 boot + 100MB vendor_boot_b payload”临时方式，磁盘上的 FAT 布局可能不同。应先确认他的完整 package 产物是否有上面的 `payload.img`；没有就按自己的 fork/CI 构建一轮，再继续。

### 4.2 必备工具

- Windows 电脑一台，USB 数据线能稳定传大文件。
- Google Android Platform-Tools **r34.0.5**（不要用 37 版刷大分区）。
- 官方 TWRP：`TWRP-peiyuesheng-sheng-20261205-1231.img`
  - 发布页：https://github.com/peiyuesheng666/twrp_device_xiaomi_sheng/releases/tag/20261205-1231
  - SHA-256：`7a0dc24e2e15410d65257484f6f0b56882ac64b060961ad96fee137471c2b273`
- Python **3.9+**（只在电脑上处理镜像，不在平板上运行）。
- 官方原厂 OS3.0.306 的 `boot.img`：100,663,296 字节，SHA-256 `d76b763a949a1a6664418d027c5a89305bb27e9262775624a4d6fc8a92220fb6`。他必须确认自己机器当前 Android 构建也是对应 OS3.0.306；不同版本要从自己的线刷包取匹配的 stock `boot.img`，不要用别版本。
- 手机电量建议 50% 以上，最好插电。

### 4.3 建立电脑工作目录

下面示例在 Windows PowerShell 中执行，可自行改路径；全程不要用管理员权限运行无关程序。

```powershell
$Root = "D:\sheng12_menu"
New-Item -ItemType Directory -Force -Path $Root,"$Root\sharky","$Root\backup","$Root\work" | Out-Null
$Tools = "$Root\platform-tools"     # 解压 r34.0.5 到这里，里面有 adb.exe / fastboot.exe
$Adb = "$Tools\adb.exe"
$Fastboot = "$Tools\fastboot.exe"
$Serial = "他的设备序列号"          # 用 fastboot devices -l / adb devices -l 查，不要照抄我们的 1a5d44d1
```

---

## 5. 阶段 A：确认现状并整段备份

### 5.1 记录 Android 的活动槽和构建

先用电脑正常重启进 Android，打开 USB 调试并授权电脑，然后：

```powershell
& $Adb devices -l
& $Adb -s $Serial shell getprop sys.boot_completed
& $Adb -s $Serial shell getprop ro.build.display.id
& $Adb -s $Serial shell getprop ro.boot.slot_suffix
& $Adb -s $Serial shell getprop ro.boot.flash.locked
```

记录 `ro.build.display.id` 与 `ro.boot.slot_suffix`。后者通常是 `_a` 或 `_b`。

重启到 Fastboot：

```powershell
& $Adb -s $Serial reboot bootloader
Start-Sleep 5
& $Fastboot devices -l
& $Fastboot -s $Serial getvar product
& $Fastboot -s $Serial getvar unlocked
& $Fastboot -s $Serial getvar current-slot
& $Fastboot -s $Serial getvar slot-successful:a
& $Fastboot -s $Serial getvar slot-successful:b
& $Fastboot -s $Serial getvar partition-size:rawdump
```

要求：`product=sheng`、`unlocked=yes`、当前槽能正常启动 Android。令：

```powershell
$Slot = "a"   # 这里改成 getvar current-slot 实际输出；若实际是 b 就写 b
```

后面写的都是 `boot_$Slot`，即当前 Android 所在的槽。**不要切换活动槽。**

### 5.2 临时启动 TWRP（只 `boot`，不 `flash recovery`）

```powershell
$Twrp = "$Root\TWRP-peiyuesheng-sheng-20261205-1231.img"
(Get-FileHash $Twrp -Algorithm SHA256).Hash   # 必须是 7A0DC24E...71C2B273
& $Fastboot -s $Serial boot $Twrp
```

等平板出现 TWRP、电脑枚举为 `recovery`：

```powershell
& $Adb devices -l
& $Adb -s $Serial shell id      # 应为 uid=0(root)，否则先不要继续
& $Adb -s $Serial shell "ls -l /dev/block/by-name/boot_$Slot /dev/block/by-name/rawdump"
& $Adb -s $Serial shell "blockdev --getsize64 /dev/block/by-name/rawdump"
```

`rawdump` 需求：≥268,435,456 字节；我们验证的机器实际为 314,572,800 字节。若他的机器没有 rawdump 或更小，**停下，不要写别的分区**，另找专用未用分区/空闲空间。

### 5.3 备份当前 Android boot 与 rawdump

先看当前 `boot_$Slot` 是否原厂 Android boot（当前 Android 正常就大概率是；`dd` 读头 16 字节应 `ANDROID!`）。然后完整备份：

```powershell
# 当前启动槽完整 boot（例如 boot_a 的 192MiB）
& $Adb -s $Serial shell "rm -f /tmp/boot_current.bak; dd if=/dev/block/by-name/boot_$Slot of=/tmp/boot_current.bak bs=1M 2>/dev/null; sync; sha256sum /tmp/boot_current.bak"
& $Adb -s $Serial pull /tmp/boot_current.bak "$Root\backup\boot_${Slot}_before_sharky.bin"

# rawdump 整段（300MiB）
& $Adb -s $Serial shell "rm -f /tmp/rawdump_before.bak; dd if=/dev/block/by-name/rawdump of=/tmp/rawdump_before.bak bs=1M 2>/dev/null; sync; sha256sum /tmp/rawdump_before.bak"
& $Adb -s $Serial pull /tmp/rawdump_before.bak "$Root\backup\rawdump_before_sharky.bin"

# 电脑端独立核对
Get-FileHash "$Root\backup\boot_${Slot}_before_sharky.bin" -Algorithm SHA256
Get-FileHash "$Root\backup\rawdump_before_sharky.bin" -Algorithm SHA256
& $Adb -s $Serial shell "rm -f /tmp/boot_current.bak /tmp/rawdump_before.bak"
```

两边的 SHA-256 必须各自相同，且备份文件大小正常。**没有完成备份不要进下一阶段。**

---

## 6. 阶段 B：下载 Sharky 12GB 产物并离线生成自己的修补 boot

### 6.1 下载官方构建

登录 GitHub，打开我们实际验证的 Actions：

https://github.com/zus12873/SharkyWoA-UEFI-sheng/actions/runs/51300427174

下载 artifact `uefi-sheng-artifacts`（zip，约 7.6MB）。若网页下载不可用，登录后可用 GitHub CLI：

```powershell
gh run download 51300427174 --repo zus12873/SharkyWoA-UEFI-sheng --name uefi-sheng-artifacts --dir "$Root\sharky"
```

解压后应有 `out_uefi\`。核对我们记录的上游产物（同一 run、同一动态 8/12/16/24GB 构建）：

| 文件 | 大小 | SHA-256 |
|---|---:|---|
| `BootShim.Dualboot.bin` | 512 | `bdce7741283ea1cd50be2fd7390ef49fcac28014d26d3af1e34fae50146e04bd` |
| `SILICIUM_UEFI_12GB.fd` | 3,145,728 | `7dc0cdcab0d062d7130c63de1a1dbd68371a3249ec3a4ad0765b42e49c9cdf35` |
| `SILICIUM_UEFI.fd` | 3,145,728 | 同上（该版是动态内存，别名同哈希） |
| `UEFI-sheng-12gb.img` | 1,085,440 | `59eb13b81b0f9d19bfcc7eeb6bb490e6981008d2991139332995544938a3e787` |
| `UEFI-sheng-test.img` | 1,093,632 | 仅诊断测试版，普通安装不要用 |

12GB 机器使用 **`SILICIUM_UEFI_12GB.fd`**（该官方 run 与动态 FD 同哈希）。如果以后 run 过期或文件哈希不同，以相同分支/提交重新构建，并在自己的机器上先备份；不要混用别的机型 FD。

### 6.2 下载官方离线补丁器

```powershell
$Patch = "$Root\patch_dualboot.py"
curl.exe -L -o $Patch "https://raw.githubusercontent.com/SharkyWoA/SharkyWoA-sheng/feat/single-slot-multiboot/installer/patch_dualboot.py"
python --version     # 3.9+
python $Patch --self-test --shim "$Root\sharky\out_uefi\BootShim.Dualboot.bin"
```

最后应看到 `[PASS] patch_dualboot.py self-test: stock -> v1 -> v2 -> unpatch + gzip reject ALL PASSED!`。

### 6.3 检查自己的原厂 stock boot

设官方原厂 `boot.img` 位于 `$StockBoot`。先确认它确实是未修补的 HyperOS boot：

```powershell
$StockBoot = "$Root\official\boot.img"
(Get-FileHash $StockBoot -Algorithm SHA256).Hash
python $Patch inspect $StockBoot
```

OS3.0.306 的已知原厂哈希应为 `D76B763A949A1A6664418D027C5A89305BB27E9262775624A4D6FC8A92220FB6`。`inspect` 应显示类似：

```text
header_version: 4
kernel_size: ...
ramdisk_size: 0x0
arm64_magic: True
kind: stock-hyperos
```

如果 `kind` 不是 `stock-hyperos`、内核是压缩的、或版本不匹配，停在这里。不要强行改旧 boot，也不要用我们16GB机器的成品 boot。

### 6.4 打补丁并检查输出

```powershell
$Fd = "$Root\sharky\out_uefi\SILICIUM_UEFI_12GB.fd"
$Shim = "$Root\sharky\out_uefi\BootShim.Dualboot.bin"
$PatchedBoot = "$Root\work\boot12_dualboot.img"

python $Patch patch --boot $StockBoot --shim $Shim --fd $Fd --out $PatchedBoot
(Get-FileHash $PatchedBoot -Algorithm SHA256).Hash
python $Patch inspect $PatchedBoot
```

成功的输出应类似：

```text
[OK] Patched single-slot dualboot image: ...\boot12_dualboot.img (about 50 MB)
kind: single-slot-dualboot
fd_base: 0xa7100000
fd_size: 0x300000
has_lossless_meta: True
```

输出大小/哈希会因原厂 boot 版本和路径不同而不同，不需要等于我们的 `71d022aa…`（那是16GB机器用原厂16GB构建 FD 得到的测试文件）。**关键是他的输出 inspect 为 `single-slot-dualboot` 且有 `has_lossless_meta: True`。**

---

## 7. 阶段 C：准备 macOS 12GB FAT32 载荷

从他自己当前能工作的 package 产物取 `payload/payload.img`，设 `$Payload` 指向它：

```powershell
$Payload = "$Root\macos12\payload\payload.img"
$pi = Get-Item $Payload
"bytes=$($pi.Length)"
(Get-FileHash $Payload -Algorithm SHA256).Hash
```

必须：

- 大小恰好 `268435456` 字节；
- 是我们说的 FAT32 镜像（卷标 `SHENGESP`）；
- 来自**他自己的12GB macOS package 产物**。其哈希可能因构建/设备种子不同，不必等于我们的 `80e3a1ac…`。

先确认平板还在 TWRP（如果不在，再 `fastboot boot TWRP...`）。把载荷推进 TWRP 的 `/tmp`（内存）并写到 `rawdump` 起始处：

```powershell
& $Adb devices -l
& $Adb -s $Serial push $Payload /tmp/sharky_payload.img
& $Adb -s $Serial shell "dd if=/tmp/sharky_payload.img of=/dev/block/by-name/rawdump bs=1M count=256 2>/dev/null; sync; echo VERIFY; dd if=/dev/block/by-name/rawdump bs=1M count=256 2>/dev/null | sha256sum; rm -f /tmp/sharky_payload.img"
```

`VERIFY` 后的哈希必须与电脑上 `$Payload` 的 SHA-256 完全相同。这里只是实验性复用 `rawdump` 诊断区；不改 GPT，不碰 userdata/unixnu。

---

## 8. 阶段 D：写入修补 boot 并首次启动

仍在 TWRP 时回到 Fastboot：

```powershell
& $Adb -s $Serial reboot bootloader
Start-Sleep 6
& $Fastboot devices -l
& $Fastboot -s $Serial getvar current-slot     # 必须仍等于 $Slot
& $Fastboot -s $Serial getvar slot-unbootable:a
& $Fastboot -s $Serial getvar slot-unbootable:b
```

写入当前 Android 槽（**只写 `boot_$Slot`，不要写 `boot_ab`，不要写另一个槽**）：

```powershell
& $Fastboot -s $Serial flash boot_$Slot $PatchedBoot
Start-Sleep 2
& $Fastboot -s $Serial reboot
```

之后**不要再输入命令**，看平板屏幕：

1. 应出现新的 Sharky 菜单，通常有 **HyperOS** 和 **macOS 27.3** 卡片，并有倒计时。
2. 等待默认进入 macOS；检查他原来的桌面、文件、Wi‑Fi、触摸是否正常。可提前在桌面放一个 `验收文件.txt`，重启后再确认还在。
3. 从 macOS 正常重新启动，看菜单是否再次出现；在倒计时结束前用**音量键**切到 HyperOS，短按**电源键**确认。应进入 Android，原来的应用/数据保留。
4. Android 进入后 `adb devices` 应重新出现。可以检查：

   ```powershell
   & $Adb -s $Serial shell getprop sys.boot_completed
   & $Adb -s $Serial shell getprop ro.boot.slot_suffix
   ```

   应分别为 `1` 和 `_$Slot`（现在 Android 与该槽修补 boot 同槽运行）。
5. 再从 Android 正常重启，菜单应再次出现并默认/选择 macOS。至此双向验收完成，日常无需电脑。

### 菜单按键参考

- 我们在 16GB 实机确认：**音量键移动选择，短按电源确认**。
- 也看到过默认倒计时自动进 macOS；想进 Android 必须赶在倒计时前选 HyperOS。若常驻默认想改，可后续研究 `sharky-boot.cfg` 的默认项；未改之前按当前默认用即可。

---

## 9. 失败时怎么判断、怎么回退

### 9.1 常见现象

| 现象 | 含义 | 处置 |
|---|---|---|
| 刷完重启新的 Sharky 菜单出现，但有 HyperOS 没 macOS | FAT 卷未被识别/载荷不完整 | 可从菜单进 HyperOS；回 TWRP 重写并核对 `payload.img`。或从备份恢复 rawdump 和原 boot_$Slot，回到旧方案 |
| 菜单出现且能进 HyperOS，但选 macOS 花屏/返回 | 他的12GB macOS payload/UEFI 不匹配，或 Data 未按他自己的流程初始化 | 不要重复 Initialize；先用菜单回 HyperOS，恢复原 boot；检查是否确实用了自己的12GB package 产物 |
| 菜单选择 HyperOS 后回菜单/重启循环 | 修补内核与该槽 boot 不匹配，或写错槽 | 回 Fastboot/TWRP，恢复 `boot_$Slot` 备份；确认打补丁用的是该机同版本原厂 stock boot |
| 刷后黑屏、无菜单、无 USB 或回 Fastboot | 修补 boot 没被正确加载 | 尝试硬件键进 Fastboot/9008，用备份恢复；不要手改 GPT |
| `rawdump` 被覆盖后仍想还原诊断区 | 实验回退 | 用备份整段写回 rawdump |

### 9.2 回退方法（需要时）

进入 TWRP 临时启动（若还能进 Fastboot：`fastboot boot TWRP...`），然后：

```powershell
# 还原原始 rawdump（按整段原始大小，示例 300MiB）
& $Adb -s $Serial push "$Root\backup\rawdump_before_sharky.bin" /tmp/rawdump_restore.bin
& $Adb -s $Serial shell "dd if=/tmp/rawdump_restore.bin of=/dev/block/by-name/rawdump bs=1M 2>/dev/null; sync; sha256sum /dev/block/by-name/rawdump; rm -f /tmp/rawdump_restore.bin"

# 还原实验前的 boot 槽完整备份（示例写入 boot_a；按实际 $Slot 修改）
& $Adb -s $Serial push "$Root\backup\boot_${Slot}_before_sharky.bin" /tmp/boot_restore.bin
& $Adb -s $Serial shell "dd if=/tmp/boot_restore.bin of=/dev/block/by-name/boot_$Slot bs=1M 2>/dev/null; sync; rm -f /tmp/boot_restore.bin"
```

回读 rawdump 哈希应等于备份时的；boot 槽恢复后重启应回到实验前状态。若设备异常到连 TWRP/Fastboot 都进不去，才考虑之前的 9008 兜底；不要一开始就动 EDL/GPT。

---

## 10. 给 12GB+512GB 的特别提醒

1. **boot 用 12GB 产物**：`ram=12gb`、`SILICIUM_UEFI_12GB.fd`、`boot-12gb.img`/自己的修补 boot；绝不能用我们的 `boot-16gb.img` 或 `boot_b.bin` 备份。
2. **payload 用自己12GB产物**：`payload.img` 是 FAT32，不是 root 镜像；不要把 `userdata-root.img` 写进 rawdump。
3. **槽按他自己的实际值**：如果他的 Android 正常启动时 `current-slot=a`，修补的是 `boot_a`；不要为了照抄本文改成 b。若他当前是 b，就写 `boot_b`；全程活动槽不变。
4. **备份按自己的分区**：我们的 rawdump/boot 备份哈希不是他的，不能互刷。文件经 TWRP 从他自己机器整段读出并核对。
5. **512GB 的分区几何不一样**：绝不要照搬我们16GB+1TB的 LBA、rawdump 偏移/内容或整盘 GPT。本文写入只按 `/dev/block/by-name/rawdump` 和 `boot_$Slot`，不写固定偏移。
6. **不重装 macOS**：这套菜单复用他现有的 `unixnu` root/Data；只要 payload 对应他当前工作构建，无需 Initialize。万一他的电脑引导来自很旧的非嵌入 payload 架构，则先在 fork 以12GB重新得到完整 package 产物，别混版本。

---

## 11. 一页速查

```text
1. 确认他的 boot-12gb.img 能用 fastboot boot 正常到 macOS，并找到同包 payload/payload.img（恰好256MiB、FAT32 SHENGESP）。
2. 取他自己的 stock boot.img（OS3.0.306 / 对应构建）。
3. 下官方 Sharky artifact run 51300427174：
   BootShim.Dualboot.bin sha bdce7741…e04bd
   SILICIUM_UEFI_12GB.fd sha 7dc0cdca…cdf35
4. python patch_dualboot.py patch --boot stock_boot.img --shim BootShim.Dualboot.bin --fd SILICIUM_UEFI_12GB.fd --out boot12_dualboot.img
   inspect 必须 kind=single-slot-dualboot。
5. fastboot boot TWRP；完整备份 boot_<他的活动槽> 和 rawdump；核对哈希。
6. TWRP 下把 payload.img dd 到 rawdump 起始256MiB，回读哈希。
7. fastboot flash boot_<同一槽> boot12_dualboot.img；reboot。
8. 新 Sharky 菜单出现 HyperOS + macOS 27.3；默认 mac、音量键选HyperOS+短按电源进Android；
   从 Android/macOS 正常重启都回菜单。验收文件仍在。
```

最终形态：**一台自己的平板，自带菜单，Android 和 macOS 都能用，日常不再依赖电脑。**
