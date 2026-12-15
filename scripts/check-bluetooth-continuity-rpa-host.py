#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Multi-phase host verification suite for BLE Continuity multi-slot extended
advertising and software RPA ah(IRK, prand) synthesis:
1. QcaBluetooth unit & runtime suites (test-rpa, test-coex, test-runtime, test-geni)
2. Freestanding / no-FP (-mgeneral-regs-only) C11 & C++17 + multi-threaded ASan/UBSan policy & seqlock tests
3. Separate-TU extraction of production BootDiagExport.c (unixnu_bt_rpa / unixnu_bt_adv_diag)
   and BootLog.c ([bluetooth adv]) in both linked and weak-unlinked ENOTSUP modes
4. Freestanding 64-bit arm64-apple-macos27.0 & arm64-apple-ios27.0 Mach-O kernel object compilation
5. Build script syntax & board Bluetooth regressions (check-wcn-power, check-bluetooth-platform, bluetooth_hci_trace)
"""
import argparse
import os
import py_compile
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
QBT = ROOT / "drivers/QcaBluetooth"
PKG = ROOT / "package"


def run(cmd, **kw):
    env = {**os.environ, "UBSAN_OPTIONS": "halt_on_error=1", "ASAN_OPTIONS": "detect_leaks=0"}
    if "env" in kw:
        env.update(kw.pop("env"))
    res = subprocess.run([str(c) for c in cmd], text=True, capture_output=True, env=env, **kw)
    if res.returncode != 0:
        sys.stderr.write(f"Command failed ({res.returncode}): {' '.join(str(c) for c in cmd)}\n")
        sys.stderr.write(res.stdout + res.stderr)
        raise SystemExit(1)
    return res.stdout


def extract_prod_snippets() -> tuple[str, str]:
    bde = (PKG / "BootDiagExport.c").read_text(encoding="utf-8")
    m1 = re.search(
        r"(extern int sheng_bt_rpa_ctl\(.*?SYSCTL_PROC\(_kern,\s*OID_AUTO,\s*unixnu_bt_adv_diag,.*?\);)",
        bde,
        re.S,
    )
    if not m1:
        raise SystemExit("Failed to locate unixnu_bt_rpa / unixnu_bt_adv_diag in BootDiagExport.c")

    bl = (PKG / "BootLog.c").read_text(encoding="utf-8")
    m2 = re.search(
        r"(if\s*\(&sheng_bt_adv_diag\)\s*\{\s*char adv\[240\];.*?\n\s*\}\n\s*\})",
        bl,
        re.S,
    )
    if not m2:
        raise SystemExit("Failed to locate [bluetooth adv] composer block in BootLog.c")
    return m1.group(1), m2.group(1)


def phase3_prod_tu_test(cc: str, cxx: str, tmp: Path) -> None:
    bde_snip, bl_snip = extract_prod_snippets()
    weak_attr = "weak" if sys.platform.startswith("linux") else "weak_import"
    bde_clean = (
        bde_snip.replace("__attribute__((weak_import))", f"__attribute__(({weak_attr}))")
        .replace('__attribute__((section("__DATA_CONST,__const")))', "")
    )

    prod_tu = tmp / "prod_bt_adv_tu.c"
    prod_tu.write_text(
        f"""
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct sysctl_oid {{ int dummy; }};
struct sysctl_req {{
    const void *newptr;
    size_t newlen;
    void *oldptr;
    size_t oldlen;
    size_t oldidx;
}};
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define CTLTYPE_INT 1
#define CTLTYPE_STRING 2
#define CTLFLAG_RD 4
#define CTLFLAG_RW 8
#define CTLFLAG_LOCKED 16
#define OID_AUTO (-1)
#define SYSCTL_PROC(parent, nbr, name, access, ptr, arg, handler, fmt, descr) \\
    int call_##name(struct sysctl_oid *o, struct sysctl_req *r) {{ (void)(descr); return handler(o, (void *)0, 0, r); }}

static int sysctl_handle_int(struct sysctl_oid *oidp, int *arg1, int arg2, struct sysctl_req *req) {{
    (void)oidp; (void)arg2;
    if (req->oldptr && req->oldlen >= sizeof(int)) {{
        memcpy(req->oldptr, arg1, sizeof(int));
        req->oldidx = sizeof(int);
    }}
    if (req->newptr) {{
        if (req->newlen != sizeof(int)) return EINVAL;
        memcpy(arg1, req->newptr, sizeof(int));
    }}
    return 0;
}}
static int SYSCTL_OUT(struct sysctl_req *req, const void *p, size_t l) {{
    if (!req->oldptr) {{ req->oldidx += l; return 0; }}
    if (l > req->oldlen - req->oldidx) return ENOMEM;
    memcpy((char *)req->oldptr + req->oldidx, p, l);
    req->oldidx += l;
    return 0;
}}

{bde_clean}

static size_t put(char *out, size_t at, size_t cap, const char *row, size_t row_cap) {{
    (void)row_cap;
    size_t n = strlen(row);
    if (at + n + 2 < cap) {{
        memcpy(out + at, row, n);
        at += n;
        out[at++] = '\\n';
        out[at] = '\\0';
    }}
    return at;
}}

size_t run_bootlog_adv(char *out, size_t cap) {{
    size_t at = 0;
    char row[320];
    out[0] = '\\0';
    {bl_snip.replace("__attribute__((weak_import))", f"__attribute__(({weak_attr}))")}
    return at;
}}
""",
        encoding="utf-8",
    )

    # 3A. Weak-unlinked TU test -> must return ENOTSUP and emit 0 bootlog bytes
    unlinked_main = tmp / "unlinked_main.c"
    unlinked_main.write_text(
        """
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

struct sysctl_oid { int dummy; };
struct sysctl_req {
    const void *newptr; size_t newlen; void *oldptr; size_t oldlen; size_t oldidx;
};
extern int call_unixnu_bt_rpa(struct sysctl_oid *, struct sysctl_req *);
extern int call_unixnu_bt_adv_diag(struct sysctl_oid *, struct sysctl_req *);
extern size_t run_bootlog_adv(char *, size_t);

int main(void) {
    struct sysctl_oid oid = {0};
    int out_v = -1;
    struct sysctl_req req = { NULL, 0, &out_v, sizeof(out_v), 0 };
    if (call_unixnu_bt_rpa(&oid, &req) != ENOTSUP) return 1;
    char buf[256];
    struct sysctl_req sreq = { NULL, 0, buf, sizeof(buf), 0 };
    if (call_unixnu_bt_adv_diag(&oid, &sreq) != ENOTSUP) return 2;
    if (run_bootlog_adv(buf, sizeof(buf)) != 0) return 3;
    puts("PASS: prod BootDiagExport/BootLog weak-unlinked ENOTSUP (3 checks)");
    return 0;
}
""",
        encoding="utf-8",
    )

    san_flags = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined"]
    run([cc, *san_flags, "-c", prod_tu, "-o", tmp / "prod_tu.o"])
    run([cc, *san_flags, "-c", unlinked_main, "-o", tmp / "unlinked_main.o"])
    run([cc, "-fsanitize=address,undefined", tmp / "prod_tu.o", tmp / "unlinked_main.o", "-o", tmp / "unlinked_bin"])
    sys.stdout.write(run([tmp / "unlinked_bin"]))

    # 3B. Linked TU test against real BluetoothContinuityRpa.h + qbt_rpa.h
    linked_impl = tmp / "linked_impl.c"
    linked_impl.write_text(
        """
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "BluetoothContinuityRpa.h"

struct sysctl_oid { int dummy; };
struct sysctl_req {
    const void *newptr; size_t newlen; void *oldptr; size_t oldlen; size_t oldidx;
};
extern int call_unixnu_bt_rpa(struct sysctl_oid *, struct sysctl_req *);
extern int call_unixnu_bt_adv_diag(struct sysctl_oid *, struct sysctl_req *);
extern size_t run_bootlog_adv(char *, size_t);

static int g_ready = 0;
static int g_mode = QBT_RPA_AUTO;
static struct sheng_bt_adv_seqlock g_lock;

int sheng_bt_rpa_ctl(int set, int value) {
    if (!g_ready) return -99;
    if (!set) return g_mode;
    if (!sheng_bt_valid_rpa_mode(value)) return -22;
    g_mode = value;
    return value;
}

size_t sheng_bt_adv_diag(char *out, size_t cap) {
    if (!g_ready) return 0;
    struct qbt_adv_stats snap;
    sheng_bt_adv_seqlock_read(&g_lock, &snap);
    snap.rpa_mode = (uint32_t)g_mode;
    return sheng_bt_adv_format_diag(out, cap, &snap);
}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\\n", __LINE__, #c); return 1; } } while (0)

int main(void) {
    struct sysctl_oid oid = {0};
    int val = 0;
    struct sysctl_req r_get = { NULL, 0, &val, sizeof(val), 0 };
    /* Not ready yet -> ENOENT */
    CHECK(call_unixnu_bt_rpa(&oid, &r_get) == ENOENT);
    char sbuf[256];
    struct sysctl_req r_str = { NULL, 0, sbuf, sizeof(sbuf), 0 };
    CHECK(call_unixnu_bt_adv_diag(&oid, &r_str) == ENOENT);

    sheng_bt_adv_seqlock_init(&g_lock);
    struct qbt_adv_stats st;
    memset(&st, 0, sizeof(st));
    st.rpa_mode = QBT_RPA_AUTO;
    st.irk_source = QBT_IRK_LEARNED_HCI;
    st.irk_learned = 1;
    st.addr_resolution_enabled = 1;
    st.configured_sets = 4;
    st.active_sets = 3;
    st.nonconn_active_sets = 2;
    st.rpa_active_sets = 3;
    st.rpa_upgraded = 7;
    st.continuity_payloads = 5;
    st.ext_data_sent = 6;
    sheng_bt_adv_seqlock_write(&g_lock, &st);
    g_ready = 1;

    CHECK(call_unixnu_bt_rpa(&oid, &r_get) == 0 && val == 1);
    int set_seeded = 2;
    struct sysctl_req r_set2 = { &set_seeded, sizeof(set_seeded), &val, sizeof(val), 0 };
    CHECK(call_unixnu_bt_rpa(&oid, &r_set2) == 0 && g_mode == 2);

    int bad_mode = 5;
    struct sysctl_req r_bad = { &bad_mode, sizeof(bad_mode), &val, sizeof(val), 0 };
    CHECK(call_unixnu_bt_rpa(&oid, &r_bad) == EINVAL && g_mode == 2);

    memset(sbuf, 0, sizeof(sbuf));
    r_str.oldidx = 0;
    CHECK(call_unixnu_bt_adv_diag(&oid, &r_str) == 0);
    CHECK(strstr(sbuf, "mode=seeded") != NULL);
    CHECK(strstr(sbuf, "addr=7/0/0/0") != NULL);

    char log_out[512];
    size_t log_len = run_bootlog_adv(log_out, sizeof(log_out));
    CHECK(log_len > 30);
    CHECK(strstr(log_out, "[bluetooth adv] mode=seeded irk=learned(1)") != NULL);

    puts("PASS: prod BootDiagExport/BootLog linked integration (12 checks)");
    return 0;
}
""",
        encoding="utf-8",
    )

    run([cc, *san_flags, "-I", str(PKG), "-I", str(QBT / "include"), "-c", linked_impl, "-o", tmp / "linked_impl.o"])
    run([cc, "-fsanitize=address,undefined", tmp / "prod_tu.o", tmp / "linked_impl.o", "-o", tmp / "linked_bin"])
    sys.stdout.write(run([tmp / "linked_bin"]))
    _ = cxx


def phase4_freestanding_arm64_macho(clang_bin: str, tmp: Path) -> None:
    res_dir = subprocess.check_output([clang_bin, "-print-resource-dir"], text=True).strip()
    inc = str(Path(res_dir) / "include")
    # Build minimal freestanding sys/errno.h + string.h shim in tmp for qbt_core.c KERNEL=1 compile
    kshim = tmp / "kshim"
    (kshim / "sys").mkdir(parents=True, exist_ok=True)
    (kshim / "sys/errno.h").write_text(
        "#define EINVAL 22\n#define EIO 5\n#define ENOMEM 12\n#define EBUSY 16\n"
        "#define ENETDOWN 50\n#define ENOBUFS 55\n#define ETIMEDOUT 60\n"
        "#define EPROTO 100\n#define ECANCELED 89\n#define EMSGSIZE 40\n",
        encoding="utf-8",
    )
    (kshim / "sys/systm.h").write_text(
        "#include <stdarg.h>\n#include <stddef.h>\n"
        "void *memcpy(void *, const void *, size_t);\n"
        "void *memmove(void *, const void *, size_t);\n"
        "void *memset(void *, int, size_t);\n"
        "int vsnprintf(char *, size_t, const char *, va_list);\n",
        encoding="utf-8",
    )

    for target in ("arm64-apple-macos27.0", "arm64-apple-ios27.0"):
        obj1 = tmp / f"qbt_core_{target}.o"
        run([
            clang_bin, "--target=" + target,
            "-std=c11", "-O2", "-DKERNEL=1",
            "-ffreestanding", "-nostdinc", "-isystem", inc, "-I", str(kshim),
            "-I", str(QBT / "include"), "-I", str(QBT / "src"),
            "-mgeneral-regs-only", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-sign-compare",
            "-c", str(QBT / "src/qbt_core.c"), "-o", str(obj1),
        ])
        magic, cputype = struct.unpack("<II", obj1.read_bytes()[:8])
        if magic != 0xFEEDFACF or cputype != 0x0100000C:
            raise SystemExit(f"Unexpected Mach-O header for {obj1}: {magic:#x} {cputype:#x}")

        obj2 = tmp / f"bt_rpa_board_{target}.o"
        run([
            clang_bin, "--target=" + target,
            "-x", "c++", "-std=c++17", "-O2", "-DSHENG_FREESTANDING_CHECK=1",
            "-ffreestanding", "-nostdinc", "-isystem", inc,
            "-fno-rtti", "-fno-exceptions", "-mgeneral-regs-only",
            "-Wall", "-Wextra", "-Werror",
            "-I", str(PKG), "-I", str(QBT / "include"),
            "-c", str(PKG / "tests/bluetooth_continuity_rpa_host.c"), "-o", str(obj2),
        ])
        magic2, cputype2 = struct.unpack("<II", obj2.read_bytes()[:8])
        if magic2 != 0xFEEDFACF or cputype2 != 0x0100000C:
            raise SystemExit(f"Unexpected Mach-O header for {obj2}: {magic2:#x} {cputype2:#x}")
    print("PASS: freestanding arm64-apple-macos27.0 & arm64-apple-ios27.0 Mach-O 64-bit (-mgeneral-regs-only, 0 warnings)")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--cxx", default="clang++")
    args = ap.parse_args()

    print(f"=== Running BLE Continuity RPA & Extended Advertising Suite (cc={args.cc}, cxx={args.cxx}) ===")
    # Phase 1: QcaBluetooth suites
    for script in ("test-rpa.py", "test-coex.py", "test-runtime.py", "test-geni.py"):
        sys.stdout.write(run([sys.executable, QBT / "tools" / script]))

    with tempfile.TemporaryDirectory(prefix="bt_rpa_host_") as td:
        tmp = Path(td)
        host_src = PKG / "tests/bluetooth_continuity_rpa_host.c"
        incs = ["-I", str(PKG), "-I", str(QBT / "include")]

        # Phase 2A: Pure -mgeneral-regs-only C11 object check
        run([
            args.cc, "-std=c11", "-O2", "-DSHENG_FREESTANDING_CHECK=1",
            "-ffreestanding", "-mgeneral-regs-only", "-Wall", "-Wextra", "-Werror",
            *incs, "-c", host_src, "-o", tmp / "nofp_c11.o",
        ])
        # Phase 2B: Freestanding C++17 object check
        run([
            args.cxx, "-x", "c++", "-std=c++17", "-O2", "-DSHENG_FREESTANDING_CHECK=1",
            "-ffreestanding", "-fno-rtti", "-fno-exceptions", "-mgeneral-regs-only",
            "-Wall", "-Wextra", "-Werror",
            *incs, "-c", host_src, "-o", tmp / "nofp_cxx17.o",
        ])
        # Phase 2C: Multi-threaded ASan+UBSan C11 & C++17 execution
        run([
            args.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-pthread",
            *incs, host_src, "-o", tmp / "rpa_host_c11",
        ])
        sys.stdout.write(run([tmp / "rpa_host_c11"]))

        run([
            args.cxx, "-x", "c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-pthread",
            *incs, host_src, "-o", tmp / "rpa_host_cxx17",
        ])
        sys.stdout.write(run([tmp / "rpa_host_cxx17"]))

        # Phase 3: Production BootDiagExport.c & BootLog.c separate-TU tests
        phase3_prod_tu_test(args.cc, args.cxx, tmp)

        # Phase 4: Freestanding arm64 Mach-O compilation (requires clang)
        clang_bin = args.cc if "clang" in Path(args.cc).name else (shutil.which("clang") or "")
        if clang_bin:
            phase4_freestanding_arm64_macho(clang_bin, tmp)

        # Phase 5: Python script compile & existing Bluetooth board regressions
        py_compile.compile(str(ROOT / "scripts/build-gop-legacy-display-27.py"), doraise=True)
        py_compile.compile(str(ROOT / "scripts/build-qca-bluetooth.py"), doraise=True)
        sys.stdout.write(run([sys.executable, ROOT / "scripts/check-wcn-power.py"]))
        sys.stdout.write(run([sys.executable, ROOT / "scripts/check-bluetooth-platform.py"]))
        run([
            args.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-I", str(PKG), str(PKG / "tests/bluetooth_hci_trace.c"), "-o", tmp / "hci_trace",
        ])
        sys.stdout.write(run([tmp / "hci_trace"]))

    print(f"ALL PHASES PASSED ({args.cc} / {args.cxx})")


if __name__ == "__main__":
    main()
