#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host behavioral and contract tests for opt-in QcomIris VideoToolbox encoder build wiring."""
import ast
import json
import os
import pathlib
import re
import stat
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD_IRIS = ROOT / "scripts/build-qcom-iris.py"
BUILD_DISP = ROOT / "scripts/build-gop-legacy-display-27.py"
BOOT_DIAG = ROOT / "package/BootDiagExport.c"
BOOT_LOG = ROOT / "package/BootLog.c"
VT_MM = ROOT / "tools/vt_hw_enc_verify.mm"
VT_SH = ROOT / "tools/vt_hw_enc_verify.sh"

# 1. Syntax-check modified build scripts
for script in (BUILD_IRIS, BUILD_DISP):
    ast.parse(script.read_text(encoding="utf-8"), filename=str(script))

# 2. Behavioral test of scripts/build-qcom-iris.py under unset, 0, 1, and invalid typo env values
with tempfile.TemporaryDirectory(prefix="qcom_iris_optin_") as td:
    tmp = pathlib.Path(td)
    comp = tmp / "QcomIris"
    (comp / "tools").mkdir(parents=True)
    (comp / "src").mkdir(parents=True)
    (comp / "include").mkdir(parents=True)
    (comp / "shim").mkdir(parents=True)
    iris_lin = comp / "deps/linux/drivers/media/platform/qcom/iris"
    iris_lin.mkdir(parents=True)
    (comp / "tools/fetch-sources.py").write_text("print('ok')\n", encoding="utf-8")
    (comp / "src/IrisSession.c").write_text("int iris_stub(void) { return 0; }\n", encoding="utf-8")
    (iris_lin / "iris_vpu_buffer.c").write_text("int vpu_buf_stub(void) { return 0; }\n", encoding="utf-8")

    fake_cc = tmp / "fake_cc.py"
    fake_cc.write_text(
        "import sys, pathlib\n"
        "args = sys.argv[1:]\n"
        "out = args[args.index('-o') + 1]\n"
        "pathlib.Path(out).write_bytes(b'OBJ')\n",
        encoding="utf-8",
    )
    tree = tmp / "tree"
    recipe_dir = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
    recipe_dir.mkdir(parents=True)
    (tree / "kits/ArmSmmu4K").mkdir(parents=True)
    (tree / ".cache/xnu-work/osfmk").mkdir(parents=True)
    recipe = {
        "directory": str(tmp),
        "file": "startup.c",
        "arguments": [sys.executable, str(fake_cc), "-c", "startup.c", "-o", "startup.o"],
    }
    (recipe_dir / "startup.o.json").write_text(json.dumps(recipe) + ",\n", encoding="utf-8")

    def run_build(env_val):
        out_dir = tmp / f"out_{'unset' if env_val is None else env_val}"
        env = dict(os.environ)
        if env_val is None:
            env.pop("UNIXNU_QCOM_IRIS_ENABLE_ENCODER", None)
        else:
            env["UNIXNU_QCOM_IRIS_ENABLE_ENCODER"] = env_val
        res = subprocess.run(
            [sys.executable, str(BUILD_IRIS), str(comp), str(out_dir), "--tree", str(tree)],
            env=env,
            text=True,
            capture_output=True,
        )
        return res, out_dir

    # Default (unset) and explicit 0 MUST omit -DQCOM_IRIS_ENABLE_ENCODER=1 and set encoder_enabled=False
    for val in (None, "0"):
        res, out_dir = run_build(val)
        assert res.returncode == 0, f"build-qcom-iris.py failed for {val!r}: {res.stderr}"
        rep = json.loads((out_dir / "report.json").read_text(encoding="utf-8"))
        assert rep["encoder_enabled"] is False, f"Expected encoder_enabled=False for {val!r}"
        for cmd_file in out_dir.glob("*.command.json"):
            cmd = json.loads(cmd_file.read_text(encoding="utf-8"))
            assert "-DQCOM_IRIS_ENABLE_ENCODER=1" not in cmd, f"Flag leaked for {val!r} in {cmd_file.name}"

    # Opt-in =1 MUST pass -DQCOM_IRIS_ENABLE_ENCODER=1 to every C unit and set encoder_enabled=True
    res, out_dir = run_build("1")
    assert res.returncode == 0, f"build-qcom-iris.py failed for '1': {res.stderr}"
    rep = json.loads((out_dir / "report.json").read_text(encoding="utf-8"))
    assert rep["encoder_enabled"] is True, "Expected encoder_enabled=True for '1'"
    cmd_files = list(out_dir.glob("*.command.json"))
    assert len(cmd_files) == 2
    for cmd_file in cmd_files:
        cmd = json.loads(cmd_file.read_text(encoding="utf-8"))
        assert "-DQCOM_IRIS_ENABLE_ENCODER=1" in cmd, f"Missing flag for '1' in {cmd_file.name}"

    # Negative control: invalid typo value ('true') MUST fail loudly
    res, _ = run_build("true")
    assert res.returncode != 0, "Invalid UNIXNU_QCOM_IRIS_ENABLE_ENCODER='true' must fail"

# 3. Verify build-gop-legacy-display-27.py strict mismatch guard & build-report provenance
disp_src = BUILD_DISP.read_text(encoding="utf-8")
assert "require(_raw_iris_enc in ('', '0', '1')" in disp_src
assert "iris_c_report.get('encoder_enabled') is QCOM_IRIS_ENABLE_ENCODER" in disp_src
assert "iris_enc_flags = ('-DQCOM_IRIS_ENABLE_ENCODER=1',) if QCOM_IRIS_ENABLE_ENCODER else ()" in disp_src
assert "iris_flags + iris_enc_flags + ('-Os',)" in disp_src
assert "qcom_iris_encoder_enabled=QCOM_IRIS_ENABLE_ENCODER" in disp_src

# 4. Verify EVERY vt_host_enc_* declaration carries weak_import AND null-address guard in BootDiagExport.c / BootLog.c
ENC_SYMS = (
    "vt_host_enc_sessions",
    "vt_host_enc_frames_in",
    "vt_host_enc_frames_out",
    "vt_host_enc_lowlat_frames",
    "vt_host_enc_errors",
    "vt_host_enc_dropped",
)
for path in (BOOT_DIAG, BOOT_LOG):
    src = path.read_text(encoding="utf-8")
    for sym in ENC_SYMS:
        decl_pat = rf"\b{sym}\s+__attribute__\(\(weak_import\)\)"
        assert re.search(decl_pat, src), f"Missing weak_import declaration for {sym} in {path.name}"
        if sym == "vt_host_enc_sessions":
            assert f"if (&{sym})" in src, f"Missing if (&{sym}) guard in {path.name}"
        else:
            assert f"&{sym} ? __atomic_load_n(&{sym}" in src, f"Missing null-address guard for {sym} in {path.name}"
    assert "[video vt enc]" in src, f"Missing [video vt enc] row in {path.name}"
assert "[video vt enc] sessions=%u in=%u out=%u lowlat=%u err=%u drop=%u" in BOOT_DIAG.read_text(encoding="utf-8")

# 5. Behavioral tests of tools/vt_hw_enc_verify.sh kernel counter delta checker (full matrix + negative controls!)
sh_src = VT_SH.read_text(encoding="utf-8")
m_py = re.search(r"python3 - .*?<<'PY'\n(.*?)\nPY", sh_src, re.S)
assert m_py, "Could not locate embedded counter cross-check script in vt_hw_enc_verify.sh"
checker_code = m_py.group(1)

def run_delta_check(has_diag, before, after, extra_args=()):
    return subprocess.run(
        [sys.executable, "-c", checker_code, has_diag, before, after, *extra_args],
        text=True,
        capture_output=True,
    )

row0 = "[video vt enc] sessions=0 in=0 out=0 lowlat=0 err=0 drop=0"
row_ok = "[video vt enc] sessions=4 in=480 out=480 lowlat=240 err=0 drop=0"
row_p010_ok = "[video vt enc] sessions=6 in=720 out=720 lowlat=360 err=0 drop=0"
row_soak_ok = "[video vt enc] sessions=4 in=1200 out=1200 lowlat=600 err=0 drop=0"
row_err = "[video vt enc] sessions=4 in=480 out=480 lowlat=240 err=1 drop=0"
row_drop = "[video vt enc] sessions=4 in=480 out=480 lowlat=240 err=0 drop=1"
row_no_out = "[video vt enc] sessions=4 in=480 out=0 lowlat=0 err=0 drop=0"
row_loss = "[video vt enc] sessions=4 in=481 out=480 lowlat=240 err=0 drop=0"
row_no_ll = "[video vt enc] sessions=4 in=480 out=480 lowlat=0 err=0 drop=0"
row_low_sess = "[video vt enc] sessions=3 in=480 out=480 lowlat=240 err=0 drop=0"
row_low_in = "[video vt enc] sessions=4 in=479 out=479 lowlat=240 err=0 drop=0"
row_trailing = row_ok + " EXTRA"

assert run_delta_check("1", row0, row_ok).returncode == 0
assert run_delta_check("1", row0, row_p010_ok, ("--p010",)).returncode == 0
assert run_delta_check("1", row0, row_ok, ("--p010",)).returncode == 2
assert run_delta_check("1", row0, row_soak_ok, ("--duration-sec", "10")).returncode == 0
assert run_delta_check("1", row0, row_ok, ("--duration-sec", "10")).returncode == 2
assert run_delta_check("1", row0, row_err).returncode == 2
assert run_delta_check("1", row0, row_drop).returncode == 2
assert run_delta_check("1", row0, row_no_out).returncode == 2
assert run_delta_check("1", row0, row_loss).returncode == 2
assert run_delta_check("1", row0, row_no_ll).returncode == 2
assert run_delta_check("1", row0, row_low_sess).returncode == 2
assert run_delta_check("1", row0, row_low_in).returncode == 2
assert run_delta_check("1", row0, row_trailing).returncode == 2
assert run_delta_check("1", row_ok, row0).returncode == 2
assert run_delta_check("1", row0, "").returncode == 2
assert run_delta_check("1", "", row_ok).returncode == 2
assert run_delta_check("1", "", "").returncode == 2
assert run_delta_check("0", "", "").returncode == 0

# 6. Verify standalone hardware verifier checks HW accel, P010 Main10/P010 decode sampling, per-frame autoreleasepool, and inline decode
mm_src = VT_MM.read_text(encoding="utf-8")
for tok in (
    "kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder",
    "kVTVideoEncoderSpecification_EnableLowLatencyRateControl",
    "kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder",
    "kVTProfileLevel_HEVC_Main10_AutoLevel",
    "CMTIME_IS_NUMERIC",
    "CMTimeCompare",
    "verifyHvccMain10",
    "VTDecompressionSessionCreate",
    "sampleLumaVaries",
    "code10",
    "@autoreleasepool",
    "h264_normal_720p60_nv12",
    "h264_lowlat_720p60_nv12",
    "hevc_normal_720p60_nv12",
    "hevc_lowlat_720p60_nv12",
):
    assert tok in mm_src, f"Missing required verifier check {tok} in {VT_MM.name}"

if os.name == "posix":
    for exe in (ROOT / "scripts/check-qcom-iris-encoder-optin.py", VT_SH):
        assert bool(exe.stat().st_mode & stat.S_IXUSR), f"{exe.name} missing +x bit"

print("PASS: qcom-iris opt-in encoder build wiring & behavioral negative-control checks")
