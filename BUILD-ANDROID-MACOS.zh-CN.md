# sheng 8GB+256GB 安卓/macOS 构建候选

配置以板级 v1.0.0（57c106525f340cb869d4f6f98501bc7a1fcbc054）为基础，
针对本次实机落盘并 verify PASS 的 unixnu 几何。尚未在 macOS runner 编译；
两个系统启动和开机选择菜单仍需验证。

## 当前验证与计划

OS4.0.4.0.XNXCNXM 下临时启动 peiyuesheng TWRP 20261205-1231 成功。
ADB root、六个 UFS LUN 的主备 GPT/CRC/范围已核对。
unixnu 已作为 /dev/block/sda30（GPT 第 30 项）落盘并 verify PASS，共 30408704 个
4096 字节扇区，精确容量 124554051584 字节（116.000000 GiB）。

| 区域 | First LBA | Last LBA | 字节数 |
|---|---:|---:|---:|
| 安卓 userdata | 3094592 | 33598207 | 124942811136 |
| macOS unixnu | 33598208 | 64006911 | 124554051584 |

逻辑扇区 4096 字节。macOS Data 为 96GiB。以上 unixnu 参数为真实落盘值。
安卓设置页的“128GB + EUA 8GB”还需单独的容量报告适配及实机验收。

## 修改内容

- board.toml 容量指向已验证的 unixnu，配置节仍名为 userdata。
- 在 CI checkout 中将固定 ShengUfs d9cdb02 的 RootLayout.h 改为查找 unixnu。
  原 git pin 不变，修改后文件 SHA-256 记录在 sheng-dualboot-build.json。
- boot 限制为 201326592 字节（192MiB），使用 8GB RAM SKU。
- 核心固定 1fdfbc52d9d3aa72e29ac7ff686a02887d22c1eb；NativeMetal 固定
  100be55dc19f8387753a0dee00e3eee9fc9fedf5；UEFI 沿用首发 f8cd5789。
- 独立 Data seed 缓存前缀避免复用原 210GiB 种子。
- Python 3.14 直接流式压缩 OS/SystemOS/App 与配套 vroot 表，不生成 17GiB
  原始中间文件。检查 RSA3072 签名、窗口哈希、每块哈希、内核 owner anchor，
  并确保根镜像、96GiB Data、1GiB 日志区及 4MiB 防护空间能同时放入分区。

## 在电脑应用到 Fork

先将 sheng-android-macos-build.patch 放在准备克隆仓库的目录。
使用首发 commit 建立新分支，保留现有 main。

    git clone --recurse-submodules https://github.com/LiuLiu-QAQ/UniXNU-sheng.git UniXNU-sheng
    cd UniXNU-sheng
    git fetch https://github.com/UniXNU/UniXNU-sheng.git 57c106525f340cb869d4f6f98501bc7a1fcbc054
    git switch -c android-macos-8gb-256gb FETCH_HEAD
    git submodule update --init --recursive
    git apply ../sheng-android-macos-build.patch
    git diff --check
    git add board.toml .gitignore .github/workflows/package.yml README.md README.zh-CN.md porting.toml BUILD-ANDROID-MACOS.md BUILD-ANDROID-MACOS.zh-CN.md scripts/prepare-sheng-dualboot.py scripts/build-sheng-root.py scripts/decompress-sheng-root.py
    git commit -m "Prepare sheng Android and macOS build"
    git push -u origin android-macos-8gb-256gb

最后两条提交并上传修改。这些代码不执行平板刷写。
若已有同名目录或分支，请使用另一个新名称，保留已有工作。

推送后，在 Fork 的 Actions 运行 package，选择新分支，填写：
os=macos、page_size=16k、ram=8gb、init_data=true、data_size_gib=96。
也可用已登录的 GitHub CLI：

    gh workflow run package.yml --repo LiuLiu-QAQ/UniXNU-sheng --ref android-macos-8gb-256gb -f os=macos -f page_size=16k -f ram=8gb -f init_data=true -f data_size_gib=96

可设置仓库 secret UNIXNU_LAB_PASSWORD；未设置时沿用项目默认 unixnu/password。
核心 pin 已固定，unixnu_ref 输入不覆盖它。

## 下载与核验

仅使用整个 job 成功后的三组 artifacts，并在 1 天保留期内下载：

- images-macos-16k-8gb：boot-8gb.img、payload.img、kernel.macho 和构建清单。
- root-macos-16k-8gb：userdata-root.img.zst、userdata-root.json、root-verification.json。
- installation-seed-macos-16k：原始 Data seed 和输入记录，后续升级需保留。

在 Python 3.14 的电脑上解压并校验根镜像：

    python scripts/decompress-sheng-root.py --input userdata-root.img.zst --report userdata-root.json --output userdata-root.img

脚本拒绝覆盖已有输出。解压需约 17GiB 额外磁盘空间。
编译成功不代表实机启动成功。boot-8gb.img 必须不超过 192MiB，根窗口及验证表必须配套。
该分支采用独立 unixnu，不使用原单系统的 fastboot flash userdata 命令。
分区、安卓文件系统准备、macOS 初始化和常驻双启动另行实施；保留原厂启动链，
先以临时启动验证。A/B 槽不能直接等同于两套完整系统。
