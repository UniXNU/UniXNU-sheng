# iPadOS 27 构建修复方案

## 问题

1. `CONFIG_XNU_OPTIMIZE_FOR_SIZE=y` 从未被读取（issue #143 确认）
2. prelink 报 `Native code would collide with collection data`（体积超限）
3. 改用 expanded-layout patch 后又报 `Root mappings overlap`（布局冲突）

## 修复

### 1. 正确的 -Os 配置
- `configs/sheng_ipados27_defconfig`: `CONFIG_XNU_OPTIMIZE_FOR_SIZE` → `CONFIG_XNU_EXTRA_CFLAGS="-Os"`

### 2. 移除冲突的布局补丁
- 不再应用 `patches/prelink-expanded-native-layout.patch`
- 该补丁与 8-DTB 模板路线冲突，导致 `Root mappings overlap`

### 3. 8-DTB 模板封装
- `board.toml`: 添加 iPadOS 27 的 `bootimg.template` 配置
- 使用已验证的 CrossDarwin 模板

### 4. USB prelink 回归基线
- `scripts/policies/ipados-27.0.1-24A446/prelink-regression.json`

### 5. 运行时分配
- `drivers/QcomIris/kernel/IrisMedia.cpp`: 静态表改为 `IOMallocZero`
- `package/BootUiTraceProbe.c`: trace 工作区改为 `IOMallocAligned`

### 6. macOS-only 符号守卫
- `package/BootLog.c`, `KeyboardProbe.cpp`, `LegacyDisplayProbe.cpp`, `ShengSleep.cpp`
- `scripts/guard-adreno-pager-close.py`

### 7. UEFI 12 GiB 内存图修复
- workflow 固定 `uefi-sheng` 到 PR #10 的 `addfb9e4`

### 8. packed-seed-memory-release.patch
- 包含 `ml_static_mfree_prepare` 实现

## CI 修复
- Actions 全部固定到完整 SHA
- 使用绝对路径定位补丁
- runner 改为 `macos-15`

## 验证
- 本地通过 TOML/JSON/YAML 语法检查
- 固定核心的 13 个 boot template 单元测试通过
- **请在 PR 分支上手动运行 package workflow 验证构建**
