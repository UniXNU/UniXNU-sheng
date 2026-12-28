# UniXNU-sheng_new 项目总纲（架构地图与导航路由）

> 定位：将 XNU（macOS/iPadOS 内核）移植到高通骁龙平台（"sheng" 板）的移植工程。
> 核心形态：XNU 内核 + IOKit 驱动（C/C++/ObjC++）+ Linux 源码 shim 适配层 + Python 宿主构建/校验工具链。

## 🏗️ 一、技术栈、架构分层与全局编码红线

**技术栈**
- 内核/驱动：C（内核态、Linux 源码适配）、C++/Objective-C++（IOKit kext、Metal/GPU、VideoToolbox）。
- 宿主工具链：Python 3（构建、校验、打包、ABI 生成），少量 Shell。
- 配置：`board.toml` / `feeds.toml` / `porting.toml` / `package/unixnu.toml`；固件清单 `firmware/*/manifest.json`。

**目录分层规律**
- `drivers/<模块>/`：独立驱动，内部固定分层 `include/`（对外头文件）、`src/`（C 实现）、`kernel/`（IOKit 绑定）、`shim/`（Linux 头/源码垫片）、`userspace/`（用户态前端）、`tools/`（构建/校验脚本）、`Test/`。
- `package/`：内核内建服务与探针（Probe/Diagnostic/Export），高通平台基础设施。
- `scripts/`：`build-*`（构建）、`check-*`（宿主校验）、`package-*`/`make-*`（打包镜像）、`gen-*`（ABI 生成）、`stage-*`/`probe-*`（缓存与探针）。
- `hal/`：音频 HAL 插件；`reports/`：移植调研报告；`scripts/policies/`：各系统版本验证策略。

**全局编码红线**
1. 内核态代码禁止随意引入动态分配/异常路径；寄存器访问必须走 `QcomRscLayout`/`GeniIo` 等既有抽象。
2. 上游 Linux 源码不直接改：通过 `shim/` 头文件垫片 + `tools/prepare-*.py` 补丁脚本适配，源码版本由 `tools/source-lock.json` 锁定。
3. 涉及安全/信任链（UFS vroot、DevAuth、FairPlay、充电鉴权）的改动必须与 `scripts/policies/*/verification.json` 策略保持一致。
4. 宿主校验脚本（`check-*.py`）是行为契约：改动内核逻辑后必须同步更新对应 check 脚本期望值。
5. ABI 相关（HID/USB/显示/网络）以 `scripts/*-26C5035r.json`、`*-24A446.json` 设备描述文件为准，禁止硬编码绕过。

## 🧰 二、公共基础设施与可复用轮子索引（防重复造轮子）

| 路径 | 关键符号 | 用途 |
|---|---|---|
| `package/QcomGlink.c/.h` | `QcomGlinkClient`, `QcomGlinkFifo` | GLINK 跨核通道客户端（ADSP/CDSP 通信首选） |
| `package/QcomRpmh.c/.h` | `QcomRpmhResource`, `QcomRscLayout` | RPMh 资源/寄存器布局访问 |
| `package/QcomSmem.c/.h` | `QcomSmem`, `QcomSmemPartition` | 共享内存分区管理 |
| `package/QcomQrtr.c/.h` | `QcomQrtr`, `QcomQmiMessage`, `QcomPdDomain` | QRTR/QMI 消息路由 |
| `package/QcomTeeMsg.c/.h`, `QcomTeeWire.h` | — | QTEE（TrustZone）消息封装 |
| `package/ShengScm.c/.h`, `QcomScm.h` | — | SCM 安全调用封装 |
| `package/QcomMdt.c/.h` | `QcomMdtImage`, `QcomMdtSegment` | MDT 加载器镜像解析 |
| `package/ShengAdsp.h`, `ShengFastRpc.cpp`, `QcomFastrpcProto.h` | `ShengAdspClient` | ADSP FastRPC 客户端 |
| `package/GeniI2c.c/.h` | `GeniI2c` | GENI I2C 总线访问 |
| `package/MhiBoot.c/.h` | `MhiIo` | MHI 总线引导 |
| `package/FatVolume.c/.h` | `FatVolume`, `FatFile` | FAT 卷读写 |
| `package/BootLog.c`, `BootLatencyTrace.h` | — | 启动日志与延迟追踪 |
| `drivers/Ath12kWifi/shim/include/linux/**` | — | Linux 内核头垫片（WiFi 专用，勿复用给其他模块） |
| `scripts/stage_firmware.py` | `stage()` | 固件统一 staging 入口 |
| `scripts/ios_cache_evidence.py` | `require/sha/load/validate` | 缓存证据校验公共库 |

⚠️ 新增跨核通信、寄存器访问、TEE 调用时，优先复用上述模块，禁止另起炉灶。

## 🗺️ 三、业务功能模块与专属思路本导航表（Router）

| 模块目录 | 一句话职责 | 思路本 |
|---|---|---|
| `drivers/QcomCamera/` | 高通相机链路（CCI/CSID/CSIPHY/ISP/VFE/Sensor）Darwin 驱动 | `.specs/QcomCamera.md`（待建） |
| `drivers/ShengUfs/` | UFS 存储驱动，含 vroot 验证根、SMMU 接管、WriteBooster | `.specs/ShengUfs.md`（待建） |
| `drivers/ShengHidInput/` | HID 输入（键盘/触控板/电源键）原生驱动 | `.specs/ShengHidInput.md`（待建） |
| `drivers/ShengPreflight/` | 启动前环境自检 | `.specs/ShengPreflight.md`（待建） |
| `drivers/QcomIris/` | Iris VPU 视频编解码 + VideoToolbox 半虚拟化 | `.specs/QcomIris.md`（待建） |
| `drivers/Ath12kWifi/` | ath12k WiFi 主线源码适配（MHI/PCIe、supplicant、AWDL） | `.specs/Ath12kWifi.md`（待建） |
| `drivers/QcomDwc3/` | DWC3 USB 控制器（XHCI/USBC/UCSI） | `.specs/QcomDwc3.md`（待建） |
| `drivers/QcaBluetooth/` | QCA 蓝牙（GENI 传输、原生 iOS/macOS 补丁） | `.specs/QcaBluetooth.md`（待建） |
| `drivers/ShengNovatekTouch/` | Novatek 触控协议与核心 | `.specs/ShengNovatekTouch.md`（待建） |
| `hal/` | 音频 HAL 插件（音量/麦克风） | `.specs/hal.md`（待建） |
| `package/` | 内核内建服务：显示(DPU/DP)、GPU(Adreno/GMU)、音频(ADSP/CS35)、电源/热/电池、指纹、Wi-Fi 桥接、探针诊断 | `.specs/package.md`（待建） |
| `scripts/` | 构建/校验/打包/ABI 工具链；`scripts/fp/` 指纹 App；`scripts/macos-lab/` macOS 实验 | `.specs/scripts.md`（待建） |
| `firmware/` | 固件清单（wcn7850/fingerprint/bluetooth） | — |
| `reports/` | 移植调研与验证报告（只读参考） | — |

当前已存在的思路本：`[]`（均为待建，首次触碰对应模块时创建）。

## ⚙️ 四、协作与输出约定

1. 日常讨论代码修改时，默认仅输出**局部修改片段 + 上下文锚点**，不整文件重写。
2. 模块级细节演进（设计决策、坑点、验证方法）写入对应 `.specs/<模块名>.md`。
3. 宏观架构演进（新模块、新公共轮子、红线变更）更新本总纲。
4. 任何改动需说明对应的 `check-*` 校验脚本影响面；涉及策略文件的改动需同步 `scripts/policies/`。