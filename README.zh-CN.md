# UniXNU sheng

[English](README.md)

属于 [UniXNU](https://github.com/UniXNU/UniXNU)。小米平板 6S Pro 12.4 (`sheng`, SM8550)，基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common)。

主力目标：**macOS 27.3 (`26C5035r`)** (16K CPU / 4K GPU 混合页，`NativeMetal`)。
iPadOS (`27` / `26` / `17`) 近期未维护，仍需测试。

## 硬件与特性状态 (macOS 27.3)

| 项目 | 状态 | 关键特性 |
| --- | --- | --- |
| CPU | ✅ 可用 | SM8550 8 核，16K/4K 混合页，Edge，DVFS，DDR BCM，温控 |
| GPU | ✅ 可用 | Adreno 740 (`NativeMetal`)，DCVS，LLCC |
| 内屏显示 | ✅ 可用 | 120 Hz 双 DSI，DPU 9.0 UBWC 4.0 直出，硬件 VSync，背光 |
| 外接显示器 | ✅ 可用 | USB-C DP Alt-Mode，DPU 9.0 UBWC 4.0，硬件 VSync，热插拔 |
| 视频硬解 | ✅ 可用 | `QcomIris` + VideoToolbox 硬解 (H.264 / HEVC / VP9 / AV1) |
| 存储 | ✅ 可用 | 原生 UFS 根分区，持久化 APFS Data |
| 触控 | ✅ 可用 | Novatek SPI 触控，防误触，唤醒恢复 |
| 键盘与输入 | ✅ 可用 | 磁吸 Pogo 键盘套，触控板，背光，霍尔合盖，外接 USB/蓝牙键鼠 |
| USB-C 与 OTG | ✅ 可用 | DWC3 Device + xHCI Host/OTG (硬盘/扩展坞)，UCSI，PS5169 |
| Wi-Fi 与网络 | ✅ 可用 | WCN7850 2.4/5 GHz，AWDL，USB 有线网卡 |
| AirDrop | ✅ 可用 | 仅所有人 |
| 蓝牙 | ✅ 可用 | WCN7850 HCI，音频与 HID |
| 音频与麦克风 | ✅ 可用 | 8 扬声器 Dolby/CS35L43 HAL，4 麦 SoundWire |
| 电池与充电 | ✅ 可用 | 双电量计，PD/MiPPS，官方温控与旁路，Pogo 协同 |
| 休眠与唤醒 | ✅ 可用 | 息屏待机，合盖/电源键休眠唤醒，核级 PSCI 休眠 |
| 光线传感器 | ✅ 可用 | QMI/SNS ALS 自动亮度 |
| 指纹 | ✅ 可用 | FPC1020 TA，`Xiaomi Fingerprint.app`，`sudo` PAM (自备 TA) |
| 按键与指示灯 | ✅ 可用 | 电源/音量键，状态 LED |
| 摄像头 | ✅ 可用 | Virtual UVC 1.1 (物理 `QcomCamera` 需 `cam=1`) |
| Apple 服务 | ✅ 可用 | Apple ID / iCloud，App Store，AirPlay，Apple Music |

### 核对内屏实际图层数

在 macOS 27.3（`26C5035r`）内屏播放原生视频时，间隔几秒运行两次
`sysctl -n kern.unixnu_disp_diag`，比较 `[dpu9 layers]` 中 **latched**
从零层到四层的各项增量。四层是上限，合成器可能把多个窗口合成一张表面。

`[dpu9 video]` 统计视频提交和退出视频的过渡帧。提交后，只有 CTL 刷新位清零、
左右两路 DSI 计数都推进，`done` 才会增加。`wait_left` 和 `wait_right`
分别统计单独等待左路和右路的提交次数。`catchup` 记录较慢一路追赶、另一路未动的情况。
若停显替换了待确认的刷新，可查看 `superseded`。

在 `26C5035r` 上，sheng 构建脚本会校验固定版本 GopFramebuffer
`9c23b508` 的两个源文件，只在构建目录内为副本应用补丁。
升级依赖时，请一并复核补丁和 `scripts/sheng_dpu9_frontend.py` 中的两组摘要。
iPadOS 继续使用共享前端。可用 `dpu-layers=1` 对照单层模式。

**待实机复测。** 关闭录屏和镜像，使用两路不同的原生视频，分别测试并排和画中画。
每段测试时移动光标，对比前后计数。

- `[planes in]` 显示各槽位的表面更新与 YUV 请求接收情况。若 YUV 计数没有增加，
  视频可能已被应用或合成器合并。
- `[planes out] desktop_pair_cursor` 只在同一帧确认显示覆盖内屏的 RGB 层、两块独立
  视频缓冲区和第 3 号槽位的小型顶层 RGB 表面后增加。掩码记录最后确认的一帧，
  `active=f yuv=6` 是其中一种布局。
- `[video store]` 记录等待生产者完成后对更新的 NV12、P010 视频平面的写回。
  检查 `fail`、`stale` 的增量和高分辨率播放时的 `max_us`。

在平板上为每个场景各采集一对样本。首行包含本次启动的标识，请勿公开原始文件。

```sh
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > before.txt
# 完成本段测试后再运行下一行。
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > after.txt
```

在主机上运行 `python3 scripts/read-dpu9-frames.py before.txt after.txt`。
退出码 0 表示 `latched4`、`four_dual` 和 `desktop_pair_cursor` 均有增加。
退出码 1 表示本段没有确认这一组合，2 表示样本不可比较。
即使确认了层数，也要检查 `store_fail`、`stale` 和实际画面。

[主机检查命令](README.md#checking-internal-display-layers)使用相邻目录中的固定版本依赖。
也可用 `--gop` 和 `--kit` 指定前端测试的依赖路径。

## 构建、CI 与刷入教程

### 1. Fork 并选择 Release

Fork [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)。**必须**从 **`v1.0.1`** Release Tag 运行 CI（`main` 分支仍在开发中，暂不能刷入）。

> **`v1.0.1+` 说明**：[configs/companion-pins.toml](configs/companion-pins.toml) 已自动固定 `UniXNU`、`NativeMetal` 与 `uefi-sheng` 提交，`unixnu_ref` 和 `nativemetal_ref` 留空即可。（旧版 `v1.0.0` 需手动填入 `unixnu_ref=24d4779e28a6536f18d42bdcb1ea5ce8f5a09009`。）

### 2. 账号、Seed 与 Data 大小

- **用户名 / 密码**：默认管理员 `unixnu` (自动登录、跳过 OOBE)。在仓库 Secret 添加 `UNIXNU_LAB_PASSWORD` (未设置则默认 `password`，首次登录后请修改)。本地构建可用 `make-macos-data-seed.py --user NAME:PASSWORD`。
- **Seed (可选)**：输入 `unique_chip_id` 或 Secret `UNIXNU_UNIQUE_CHIP_ID` (8 位十六进制，默认 `00000001`)。首次初始化 Data (`aks-data-identity=2`) 会为每台设备生成独立 AKS 身份，日常启动/升级默认 `aks-data-identity=1` 以保留现有钥匙串与 Apple ID 登录；自定义 Seed 同时分配独立 Wi-Fi/蓝牙 MAC。
- **Data 大小 (`data_size_gib`)**：默认 `210` GiB (iPadOS 27 为 `215` GiB)。双系统或分区小于 210 GiB 时按需填写 (仅 `init_data=true` 时生效)。

### 3. 可选专有文件 (Apple Music)

- **Apple Music FairPlay (可选)**：默认通过 `MusicBridge` (EME) 播放。如需原生 FairPlay，从 `arm64-v8a` Android 版 Apple Music APK 提取 `libCoreFP.so`、`libFPDIFor3P.so`、`libCoreADI.so`、`libCoreLSKD.so`、`libstoreapi.so` 到平板 `/private/var/db/unixnu-corefp/lib/` 并重载 `org.unixnu.corefp-helper`。

### 4. 下载 Apple 官方固件并构建根镜像 (首次安装)

1. 下载官方 `UniversalMac_27.3_26C5035r_Restore.ipsw` (链接见 `UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml`)。
2. 按 [双系统分区指南](https://unixnu.com/porting/dual-system-partition) 分区 (或独占 `userdata`)。
3. 将 `UniXNU` 检出到 `configs/companion-pins.toml` 中固定的提交（旧版 `v1.0.0` 为 `24d4779e28a6536f18d42bdcb1ea5ce8f5a09009`），并生成 `userdata-root.img`：

```sh
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw --dry-run
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw
```

### 5. 运行 CI

在 Fork 中进入 **Actions -> `package` -> Run workflow**，选择 **`v1.0.1`** Tag（不要选仍在开发中、暂不能刷入的 `main`），`unixnu_ref` 和 `nativemetal_ref` 留空即可（由 `configs/companion-pins.toml` 自动固定；旧版 `v1.0.0` 需填 `unixnu_ref=24d4779e28a6536f18d42bdcb1ea5ce8f5a09009`），设置 `os=macos`、`page_size=16k`、`ram` (`8gb`/`12gb`/`16gb`/`all`)、`init_data=true` 及 `data_size_gib` (按需)。下载 `images-macos-16k-*` (建议备份 `installation-seed-macos-16k`)。

### 6. 刷入 (按内存 SKU 匹配 Boot)

```sh
# 首次安装：刷入根镜像
fastboot flash userdata out/sheng/macos-27.3-26C5035r/sheng_macos/userdata/userdata-root.img
fastboot reboot bootloader

# 按内存选择 boot-8gb.img / boot-12gb.img / boot-16gb.img
fastboot boot boot-8gb.img
# 或刷入当前槽位 (boot_a / boot_b)
fastboot flash boot_a boot-8gb.img
```

## 开发记录与许可证

子系统记录见 [porting.toml](porting.toml)。采用 [BSD-2-Clause-Patent](LICENSE) 许可证。
