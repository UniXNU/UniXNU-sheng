#!/usr/bin/env python3
"""
UniXNU-sheng (Xiaomi Pad 6S Pro 12G+256G 单系统 macOS 27.3) 一键本地构建总控脚本
放置位置: /Volumes/extend/unixnu-work/build_my_boot.py
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import threading
import time
from datetime import datetime
from pathlib import Path

# ======================== 基础路径与固定配置 ========================
WORK_ROOT = Path("/Volumes/extend/unixnu-work")
SALVAGE_ROOT = Path("/Volumes/extend/unixnu-salvage")

DEVICE_DIR = WORK_ROOT / "UniXNU-sheng"
UNIXNU_DIR = WORK_ROOT / "UniXNU"
NATIVEMETAL_DIR = WORK_ROOT / "NativeMetal"
UEFI_DIR = WORK_ROOT / "uefi-sheng"

OUT_ROOT = UNIXNU_DIR / "out/sheng/macos-27.3-26C5035r/sheng_macos"
BOOT_IMG = OUT_ROOT / "boot/boot-12gb.img"
KERNEL_MACHO = OUT_ROOT / "kernel/kernel.macho"
DATA_SEED = OUT_ROOT / "runtime/data.dbr"
RUNTIME_INPUTS = OUT_ROOT / "runtime/inputs.json"
XNU_INPUTS = OUT_ROOT / "xnu-inputs.json"
UEFI_FD = UEFI_DIR / "Build/shengPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"

ARCHIVE_DIR = WORK_ROOT / "builds"
STATE_FILE = WORK_ROOT / ".last_build_state.json"
SUDO_FILE = WORK_ROOT / ".local_sudo"

# 你的固定设备身份与密码（单系统独占 userdata，默认 210 GiB）
UNIQUE_CHIP_ID = "86595f67"
LAB_PASSWORD = "123456"
RAM_TARGET = "12gb"
MAX_BOOT_BYTES = 202375168  # board.toml 中的 max_image_bytes

# 需要追踪改动的 4 大正式仓库
TRACKED_REPOS = {
    "device": DEVICE_DIR,
    "unixnu": UNIXNU_DIR,
    "nativemetal": NATIVEMETAL_DIR,
    "uefi": UEFI_DIR,
}

IGNORE_DIRS = {".git", ".cache", "out", "Build", "build", "__pycache__", "target", ".cargo-target"}


# ======================== 工具函数 ========================
def log(msg: str, level: str = "INFO"):
    colors = {"INFO": "\033[36m", "OK": "\033[32m", "WARN": "\033[33m", "ERR": "\033[31m"}
    reset = "\033[0m"
    print(f"{colors.get(level, '')}[{datetime.now().strftime('%H:%M:%S')}] [{level}] {msg}{reset}", flush=True)


def run(cmd, cwd=None, env=None, capture=False, check=True):
    return subprocess.run(
        [str(c) for c in cmd],
        cwd=str(cwd) if cwd else None,
        env=env,
        text=True,
        capture_output=capture,
        check=check,
    )


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


# ======================== 1. 环境与空间隔离 ========================
def build_isolated_env() -> dict:
    env = os.environ.copy()

    # 强制把 Rust 与临时缓存锁定在外置盘，不占 MacBook 内置硬盘
    cache_host = WORK_ROOT / ".cache-host"
    cargo_home = WORK_ROOT / ".cargo-home"
    cargo_target = WORK_ROOT / ".cargo-target"
    tmp_dir = cache_host / "tmp"
    for d in (cache_host, cargo_home, cargo_target, tmp_dir):
        d.mkdir(parents=True, exist_ok=True)

    env["WORK_ROOT"] = str(WORK_ROOT)
    env["CARGO_HOME"] = str(cargo_home)
    env["CARGO_TARGET_DIR"] = str(cargo_target)
    env["TMPDIR"] = str(tmp_dir)

    # 强制指向外置盘 NativeMetal
    env["NATIVE_METAL_DIR"] = str(NATIVEMETAL_DIR)
    env["UNIXNU_NATIVEMETAL_DIR"] = str(NATIVEMETAL_DIR)
    env["UNIXNU_UEFI"] = str(UEFI_DIR)

    # 固定身份与密码（单系统不覆盖 UNIXNU_DATA_GIB，默认 210 GiB）
    env["UNIXNU_UNIQUE_CHIP_ID"] = UNIQUE_CHIP_ID
    env["UNIXNU_LAB_PASSWORD"] = LAB_PASSWORD
    # 默认使用清华 PyPI 镜像，防止 mesa-venv 直连 pypi.org 触发 SSL EOF 错误
    env.setdefault("PIP_INDEX_URL", "https://pypi.tuna.tsinghua.edu.cn/simple")
    # 1. 拉满 MacBook 全部 CPU 核心加速编译（覆盖原库默认的 JOBS=4）
    cpu_cores = str(os.cpu_count() or 8)
    env["JOBS"] = cpu_cores
    env["CARGO_BUILD_JOBS"] = cpu_cores
    env["CMAKE_BUILD_PARALLEL_LEVEL"] = cpu_cores

    # 2. 注入 Python 全局 urllib 自动重试与并发节流钩子（零侵入原库，彻底免疫 GitHub/CDN 503 max_conn 报错）
    py_hook_dir = cache_host / "py-hooks"
    py_hook_dir.mkdir(parents=True, exist_ok=True)
    (py_hook_dir / "sitecustomize.py").write_text(
        'import io, re, subprocess, threading, time, urllib.error, urllib.request\n'
        '_orig_urlopen = urllib.request.urlopen\n'
        '_sem = threading.Semaphore(3)\n'
        '_RAW_RE = re.compile(r"^https://raw\\.githubusercontent\\.com/([^/]+)/([^/]+)/([^/]+)/(.+)$")\n'
        'class _BytesResp(io.BytesIO):\n'
        '    status = 200\n'
        '    headers = {}\n'
        'def _resilient_urlopen(url, *args, **kwargs):\n'
        '    raw_url = url if isinstance(url, str) else url.full_url\n'
        '    req = urllib.request.Request(raw_url, headers={"User-Agent": "UniXNU-Builder/1.0"}) if isinstance(url, str) else url\n'
        '    for attempt in range(4):\n'
        '        try:\n'
        '            with _sem:\n'
        '                return _orig_urlopen(req, *args, **kwargs)\n'
        '        except (urllib.error.HTTPError, urllib.error.URLError, TimeoutError) as e:\n'
        '            code = getattr(e, "code", None)\n'
        '            if code is not None and code not in (408, 429, 500, 502, 503, 504):\n'
        '                raise\n'
        '            m = _RAW_RE.match(raw_url)\n'
        '            if m:\n'
        '                owner, repo, ref, rel = m.groups()\n'
        '                cdn = f"https://cdn.jsdelivr.net/gh/{owner}/{repo}@{ref}/{rel}"\n'
        '                r = subprocess.run(["curl", "-fsSL", "--max-time", "25", cdn], capture_output=True)\n'
        '                if r.returncode == 0 and r.stdout:\n'
        '                    return _BytesResp(r.stdout)\n'
        '            if attempt == 3:\n'
        '                raise\n'
        '            time.sleep(1.5 * (attempt + 1))\n'
        'urllib.request.urlopen = _resilient_urlopen\n'
    )
    existing_pypath = env.get("PYTHONPATH", "")
    env["PYTHONPATH"] = f"{py_hook_dir}:{existing_pypath}" if existing_pypath else str(py_hook_dir)
    # 自动选择 Xcode 26 供 XNU / macOS 使用
    xcode_dev = ""
    if Path("/Applications/Xcode_26.6.app/Contents/Developer").is_dir():
        xcode_dev = "/Applications/Xcode_26.6.app/Contents/Developer"
    else:
        candidates = sorted(Path("/Applications").glob("Xcode_26.*.app"))
        if candidates and (candidates[-1] / "Contents/Developer").is_dir():
            xcode_dev = str(candidates[-1] / "Contents/Developer")
        elif Path("/Applications/Xcode.app/Contents/Developer").is_dir():
            xcode_dev = "/Applications/Xcode.app/Contents/Developer"
    if xcode_dev:
        env["DEVELOPER_DIR"] = xcode_dev

    # 组装 UEFI 专用 LLVM 软链接目录（不放进全局 PATH，避免干扰 Xcode clang）
    try:
        llvm_prefix = Path(run(["brew", "--prefix", "llvm"], capture=True).stdout.strip())
        lld_prefix = Path(run(["brew", "--prefix", "lld"], capture=True).stdout.strip())
        bison_prefix = Path(run(["brew", "--prefix", "bison"], capture=True).stdout.strip())
    except Exception as e:
        log(f"无法获取 Homebrew llvm/lld/bison 路径: {e}", "ERR")
        sys.exit(1)

    toolchain_dir = WORK_ROOT / "uefi-toolchain"
    toolchain_dir.mkdir(parents=True, exist_ok=True)
    for tool in ("clang", "llvm-lib", "llvm-rc", "llvm-nm", "llvm-objcopy"):
        link = toolchain_dir / tool
        target = llvm_prefix / "bin" / tool
        if not link.is_symlink() or link.resolve() != target.resolve():
            link.unlink(missing_ok=True)
            link.symlink_to(target)
    lld_link = toolchain_dir / "lld-link"
    lld_target = lld_prefix / "bin/lld-link"
    if not lld_link.is_symlink() or lld_link.resolve() != lld_target.resolve():
        lld_link.unlink(missing_ok=True)
        lld_link.symlink_to(lld_target)

    env["CLANG_BIN"] = f"{toolchain_dir}/"
    env["PATH"] = f"{cargo_home}/bin:{bison_prefix}/bin:{env.get('PATH', '')}"
    return env


# ======================== 2. 离线缓存守卫 ========================
def check_offline_caches() -> bool:
    """检查小米固件缓存与 Apple 29G IPSW 缓存，返回是否可以安全开启 --no-deps。"""
    log("检查离线固件与 IPSW 缓存...")

    # 小米底包提取缓存
    sheng_porting = DEVICE_DIR / ".cache/firmware/sheng/porting-inputs.json"
    if not sheng_porting.is_file():
        salvage_fw = SALVAGE_ROOT / "device-cache/firmware"
        if salvage_fw.is_dir():
            log("从 unixnu-salvage 自动归位小米固件缓存...", "WARN")
            (DEVICE_DIR / ".cache").mkdir(parents=True, exist_ok=True)
            shutil.copytree(salvage_fw, DEVICE_DIR / ".cache/firmware", dirs_exist_ok=True)
        else:
            log(f"缺少小米固件缓存: {sheng_porting}，构建可能会触发 7.6GB 下载", "WARN")
    else:
        log("小米 7.6G 固件提取缓存就绪", "OK")

    # Apple 29G IPSW 缓存
    ipsw_cache = UNIXNU_DIR / "out/ipsw/26C5035r"
    if not (ipsw_cache / "kernelcache.decompressed").is_file():
        salvage_ipsw = SALVAGE_ROOT / "ipsw-cache/26C5035r"
        if salvage_ipsw.is_dir():
            log("从 unixnu-salvage 自动归位 29G IPSW 缓存...", "WARN")
            ipsw_cache.parent.mkdir(parents=True, exist_ok=True)
            shutil.copytree(salvage_ipsw, ipsw_cache, dirs_exist_ok=True)
        else:
            log(f"缺少 IPSW 缓存: {ipsw_cache}，请确认位置", "ERR")
            sys.exit(1)
    else:
        log("Apple macOS 27.3 (26C5035r) 29G IPSW 缓存就绪", "OK")

    # 检查是否已经拉过 Ath12kWifi 等上游源码依赖
    wifi_linux = DEVICE_DIR / "drivers/Ath12kWifi/deps/linux"
    can_no_deps = wifi_linux.is_dir()
    if can_no_deps:
        log("上游驱动源码依赖已就绪，将自动启用 --no-deps 避免联网检查", "OK")
    else:
        log("未检测到 Ath12kWifi/deps/linux，本次将允许联网拉取轻量依赖", "WARN")
    return can_no_deps


# ======================== 3. sudo 提权与保活 ========================
class SudoKeeper:
    def __init__(self):
        self._stop = threading.Event()
        self._thread = None

    def acquire(self):
        password = None
        if SUDO_FILE.is_file():
            password = SUDO_FILE.read_text().strip()
        elif os.environ.get("MAC_SUDO_PASSWORD"):
            password = os.environ["MAC_SUDO_PASSWORD"].strip()

        if password:
            res = subprocess.run(
                ["sudo", "-S", "-v"],
                input=password + "\n",
                text=True,
                capture_output=True,
            )
            if res.returncode != 0:
                log("sudo 密码验证失败，请检查 .local_sudo 文件内容", "ERR")
                sys.exit(1)
        else:
            log("未找到 .local_sudo，请手动输入本机 sudo 密码（用于制作 Data 种子）：", "WARN")
            run(["sudo", "-v"])

        # 后台每 50 秒刷新一次 sudo 时间戳，避免制作种子时超时中断
        def _keepalive():
            while not self._stop.wait(50):
                subprocess.run(["sudo", "-n", "-v"], capture_output=True)

        self._thread = threading.Thread(target=_keepalive, daemon=True)
        self._thread.start()
        log("sudo 凭据已激活并开启后台保活", "OK")

    def stop(self):
        self._stop.set()


# ======================== 4. 仓库指纹快照与精准清缓存 ========================
def repo_fingerprint(repo_path: Path) -> dict:
    if not repo_path.is_dir():
        return {"exists": False}

    def git_out(*args):
        r = run(["git", *args], cwd=repo_path, capture=True, check=False)
        return r.stdout if r.returncode == 0 else ""

    head = git_out("rev-parse", "HEAD").strip()
    diff_hash = hashlib.sha256(git_out("diff", "HEAD").encode("utf-8", errors="replace")).hexdigest()
    untracked_raw = git_out("ls-files", "--others", "--exclude-standard")
    untracked = {}
    for rel in untracked_raw.splitlines():
        p = repo_path / rel
        if p.is_file():
            try:
                untracked[rel] = round(p.stat().st_mtime, 2)
            except OSError:
                pass
    sub_status = git_out("submodule", "status")
    sub_hash = hashlib.sha256(sub_status.encode("utf-8", errors="replace")).hexdigest()

    return {
        "exists": True,
        "head": head,
        "diff": diff_hash,
        "submodules": sub_hash,
        "untracked": untracked,
    }


def latest_source_mtime(repo_path: Path) -> float:
    latest = 0.0
    for root, dirs, files in os.walk(repo_path):
        dirs[:] = [d for d in dirs if d not in IGNORE_DIRS]
        for name in files:
            p = Path(root) / name
            try:
                mt = p.stat().st_mtime
                if mt > latest:
                    latest = mt
            except OSError:
                pass
    return latest


def detect_changes_and_invalidate(args):
    is_first_build = not STATE_FILE.is_file() and not BOOT_IMG.is_file()
    old_state = json.loads(STATE_FILE.read_text()) if STATE_FILE.is_file() else {}
    new_state = {name: repo_fingerprint(path) for name, path in TRACKED_REPOS.items()}

    if is_first_build and not (args.dirty_all or args.dirty_xnu or args.dirty_uefi):
        log("首次在全新工作区构建，跳过旧缓存失效清理", "INFO")
        return new_state

    changed = set()
    boot_mtime = BOOT_IMG.stat().st_mtime if BOOT_IMG.is_file() else 0.0

    for name, path in TRACKED_REPOS.items():
        if name not in old_state or old_state[name] != new_state[name]:
            changed.add(name)
        elif boot_mtime > 0 and latest_source_mtime(path) > boot_mtime:
            changed.add(name)

    if args.dirty_all:
        changed.update(TRACKED_REPOS.keys())
    if args.dirty_xnu:
        changed.update({"device", "unixnu"})
    if args.dirty_uefi:
        changed.add("uefi")

    if not changed:
        log("未检测到外层 4 大仓库有新改动（沿用增量缓存）", "OK")
        return new_state

    if args.dry_run:
        log(f"[Dry-Run] 检测到改动仓库: {', '.join(sorted(changed))}（正式运行时将清理对应指纹）", "INFO")
        return new_state

    log(f"检测到以下仓库有改动: {', '.join(sorted(changed))}，开始精准清理指纹（保留 .o 中间文件）...", "WARN")

    def rm_file(p: Path):
        if p.is_file():
            p.unlink()
            log(f"  已失效: {p.relative_to(WORK_ROOT)}")

    def rm_tree(p: Path):
        if p.is_symlink() or p.is_file():
            p.unlink()
            log(f"  已失效: {p.relative_to(WORK_ROOT)}")
        elif p.is_dir():
            shutil.rmtree(p)
            log(f"  已清理目录缓存: {p.relative_to(WORK_ROOT)}")

    if "device" in changed or "unixnu" in changed:
        rm_file(XNU_INPUTS)
        rm_file(KERNEL_MACHO)
        rm_file(RUNTIME_INPUTS)
        # 清理蓝牙用户态构建缓存，确保 Type0.c / BlueTool 修改重新打进 runtime addon（保留 data.dbr 种子！）
        # 注意：macOS 上 pathlib.glob 大小写敏感，目录可能叫 QcaBluetooth，故用 lower() 匹配；
        # 仅命中 runtime 下含 bluetooth 的条目，data.dbr 种子不受影响
        for bt_cache in OUT_ROOT.glob("runtime/*"):
            if "bluetooth" in bt_cache.name.lower():
                rm_tree(bt_cache)
        # 注意：不删除 tree/.cache（保护 mesa-venv / mesa-work / IONetworkingFamily 等离线缓存，杜绝联网报错）
        # runtime/inputs.json 可以安全失效：native-metal/mesa 构建目录已在下方 keep_build_dirs 白名单中，
        # 不会触发 Mesa 重编或 GPU 插件重联网，但能保证改动 hal/、蓝牙用户态、scripts/fp 等用户态组件时
        # build-boot-runtime.py 会重新打包 runtime 镜像，实现内核态 + 用户态全栈通吃
        tree_dir = OUT_ROOT / "tree"
        for sub in ("drivers", "package", "hal", "kits/sheng"):
            rm_tree(tree_dir / sub)
        tree_build = tree_dir / "build"
        if tree_build.is_dir():
            keep_build_dirs = {
                "xnu", "sheng", "sheng-source-storage", "original-static-system-trust",
                "mesa-compiler-host", "mesa-tu-macos27", "mesa-tu-macos27.cross",
                "native-metal-plugin-macos27", "native-metal-air-seed-macos27", "native-metal-v2-work",
            }
            for item in tree_build.iterdir():
                if item.name in keep_build_dirs:
                    continue
                rm_tree(item)
        # 仅清理驱动编译生成的 raw .o 缓存，保留 drivers/*/out（避免重复运行 prepare.sh）与 deps
        for pattern in ("*inputs*.json", "kernel/.prelink-*"):
            for matched in OUT_ROOT.glob(pattern):
                rm_tree(matched)
    if "nativemetal" in changed:
        rm_file(RUNTIME_INPUTS)
    if "uefi" in changed:
        rm_file(UEFI_FD)

    return new_state


# ======================== 5. 编译前/后原库自检 ========================
def pre_build_checks(env: dict):
    log("执行编译前工具链与环境预检...")
    required_tools = [
        "clang", "xcodebuild", "make", "git", "ninja", "cmake",
        "dtc", "fdtget", "fdtput", "aea", "compression_tool",
        "mformat", "mcopy", "ipsw", "unifdef", "zstd",
    ]
    missing = [t for t in required_tools if shutil.which(t, path=env.get("PATH")) is None]
    if missing:
        log(f"缺少构建工具: {', '.join(missing)}，请先通过 brew 安装", "ERR")
        sys.exit(1)

    toolchain_dir = Path(env["CLANG_BIN"])
    missing_llvm = [
        t for t in ("lld-link", "llvm-lib", "llvm-rc", "llvm-nm", "llvm-objcopy")
        if not (toolchain_dir / t).exists()
    ]
    if missing_llvm:
        log(f"UEFI 工具链缺少组件: {', '.join(missing_llvm)}", "ERR")
        sys.exit(1)

    log("全部编译工具链 (Xcode + Homebrew LLVM + 打包工具) 预检通过", "OK")

    # check-sheng.py 依赖编译期生成的 sheng.dtb，仅在已有构建工作树 DTB 时提前校验；首次构建由 unixnu preflight 自动按序执行
    tree_dtb = OUT_ROOT / "tree/build/sheng/sheng.dtb"
    local_dtb = DEVICE_DIR / "build/sheng/sheng.dtb"
    check_sheng = DEVICE_DIR / "scripts/check-sheng.py"
    if check_sheng.is_file() and (local_dtb.is_file() or tree_dtb.is_file()):
        target_cwd = DEVICE_DIR if local_dtb.is_file() else (OUT_ROOT / "tree")
        res = run([sys.executable, str(check_sheng)], cwd=target_cwd, env=env, check=False)
        if res.returncode == 0:
            log("scripts/check-sheng.py 板级 DTB 预检通过", "OK")
        else:
            log("scripts/check-sheng.py 预检存在告警，请留意上方输出", "WARN")

def post_build_checks(verify_symbol: str = None):
    log("执行编译后产物与原库脚本验包...")
    if not BOOT_IMG.is_file():
        log(f"未找到产物: {BOOT_IMG}", "ERR")
        sys.exit(1)

    size = BOOT_IMG.stat().st_size
    if size > MAX_BOOT_BYTES:
        log(f"boot-12gb.img 超出大小上限! 当前 {size} > 最大 {MAX_BOOT_BYTES}", "ERR")
        sys.exit(1)

    boot_sha = sha256_file(BOOT_IMG)
    log(f"boot-12gb.img 校验通过: {size / (1024*1024):.2f} MiB | SHA-256: {boot_sha[:16]}...", "OK")

    if KERNEL_MACHO.is_file():
        k_mtime = datetime.fromtimestamp(KERNEL_MACHO.stat().st_mtime).strftime("%Y-%m-%d %H:%M:%S")
        log(f"kernel.macho 时间戳: {k_mtime} | SHA-256: {sha256_file(KERNEL_MACHO)[:16]}...", "OK")
        if verify_symbol:
            nm_out = run(["nm", str(KERNEL_MACHO)], capture=True, check=False).stdout
            str_out = run(["strings", str(KERNEL_MACHO)], capture=True, check=False).stdout
            if verify_symbol in nm_out or verify_symbol in str_out:
                log(f"符号/字符串验证命中: '{verify_symbol}' 已进入新 kernel.macho！", "OK")
            else:
                log(f"符号/字符串验证未命中: '{verify_symbol}' 不在 kernel.macho 中！", "WARN")


def archive_boot_img():
    ARCHIVE_DIR.mkdir(parents=True, exist_ok=True)
    ts = datetime.now().strftime("%Y%m%d-%H%M%S")
    dst = ARCHIVE_DIR / f"boot-{RAM_TARGET}-{ts}.img"
    shutil.copy2(BOOT_IMG, dst)
    latest_link = ARCHIVE_DIR / f"boot-{RAM_TARGET}-latest.img"
    latest_link.unlink(missing_ok=True)
    latest_link.symlink_to(dst)
    log(f"已归档镜像到: {dst}", "OK")


# ======================== 主流程 ========================
def main():
    parser = argparse.ArgumentParser(description="UniXNU-sheng 一键构建 12G macOS 27 boot 工具")
    parser.add_argument("--dry-run", action="store_true", help="仅预检并打印将要执行的命令，不实际编译")
    parser.add_argument("--only-check", action="store_true", help="仅运行环境与缓存检查")
    parser.add_argument("--rebuild-seed", action="store_true", help="强制重新制作 data.dbr 种子")
    parser.add_argument("--dirty-xnu", action="store_true", help="强制失效内核与 XnuPrelink 指纹")
    parser.add_argument("--dirty-uefi", action="store_true", help="强制失效 UEFI 固件产物")
    parser.add_argument("--dirty-all", action="store_true", help="强制失效全部指纹")
    parser.add_argument("--verify-symbol", type=str, default=None, help="编译后验证某个函数名/日志字符串是否在 kernel.macho 中")
    parser.add_argument("--boot-pad", action="store_true", help="编译完成后执行 fastboot boot 临时引导测试（不刷分区）")
    parser.add_argument("--flash-pad", action="store_true", help="编译完成后直接 fastboot flash 当前槽位 boot_a")
    args = parser.parse_args()

    t0 = time.time()
    env = build_isolated_env()
    can_no_deps = check_offline_caches()
    pre_build_checks(env)

    if args.only_check:
        log("自检完成 (--only-check)。", "OK")
        return

    new_state = detect_changes_and_invalidate(args)

    # 判断是否需要初始化 Data 种子
    need_init_data = args.rebuild_seed or not DATA_SEED.is_file()
    if need_init_data:
        log("未检测到 data.dbr 种子（或指定了 --rebuild-seed），本次将自动制作新种子", "WARN")
    else:
        log(f"检测到已有种子 {DATA_SEED.name}，本次直接复用", "OK")

    cmd = [
        str(DEVICE_DIR / "scripts/package.sh"),
        "--os", "macos",
        "--page-size", "16k",
        "--ram", RAM_TARGET,
        "--gpu-backend", "native",
        "--unixnu", str(UNIXNU_DIR),
        "--uefi", str(UEFI_DIR),
    ]
    if need_init_data:
        cmd.append("--init-data")
    if can_no_deps:
        cmd.append("--no-deps")
    if args.dry_run:
        cmd.append("--dry-run")

    # 自动检测 unixnu release 是否支持 --local-module，强制优先使用本地 UniXNU-sheng/drivers/* 源码
    help_out = run([sys.executable, str(UNIXNU_DIR / "unixnu"), "release", "--help"], capture=True, check=False).stdout
    if "--local-module" in help_out and (DEVICE_DIR / "drivers").is_dir():
        for drv_dir in sorted((DEVICE_DIR / "drivers").iterdir()):
            if drv_dir.is_dir() and not drv_dir.name.startswith("."):
                cmd.extend(["--local-module", f"driver:{drv_dir.name}={drv_dir}"])

    log(f"执行命令: {' '.join(cmd)}")
    sudo_keeper = SudoKeeper()
    try:
        if need_init_data and not args.dry_run:
            sudo_keeper.acquire()
        run(cmd, cwd=DEVICE_DIR, env=env)
    finally:
        sudo_keeper.stop()

    if args.dry_run:
        return

    # 备份新生成的干净种子
    if need_init_data and DATA_SEED.is_file():
        seed_bak = SALVAGE_ROOT / "my-clean-seed"
        seed_bak.mkdir(parents=True, exist_ok=True)
        shutil.copy2(DATA_SEED, seed_bak / "data.dbr")
        if RUNTIME_INPUTS.is_file():
            shutil.copy2(RUNTIME_INPUTS, seed_bak / "inputs.json")
        log(f"已将新生成的干净种子备份到: {seed_bak}", "OK")

    post_build_checks(verify_symbol=args.verify_symbol)
    archive_boot_img()

    # 写入本次构建成功快照
    STATE_FILE.write_text(json.dumps(new_state, indent=2) + "\n")
    log(f"全部完成！总耗时: {(time.time() - t0)/60:.1f} 分钟", "OK")

    if args.boot_pad:
        log("正在通过 fastboot boot 临时引导测试（不覆写分区）...")
        run(["fastboot", "boot", str(BOOT_IMG)])
    elif args.flash_pad:
        log("正在刷入 boot_a 分区...", "WARN")
        run(["fastboot", "flash", "boot_a", str(BOOT_IMG)])


if __name__ == "__main__":
    main()