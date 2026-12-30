#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run the standalone macOS VideoToolbox hardware encoder verifier (tools/vt_hw_enc_verify.mm)
# and cross-check live kernel QcomIris encoder counters via `sysctl -n kern.unixnu_disp_diag`.
#
# Usage on physical Sheng macOS (or Apple Silicon macOS for host harness check):
#   bash tools/vt_hw_enc_verify.sh [--frames 120] [--p010] [--duration-sec 450] [--unpaced]
#   Note: --duration-sec is PER CASE (4 cases default = 4x duration; 6 cases with --p010 = 6x duration;
#         e.g., --duration-sec 450 runs a 30-minute total soak across 4 NV12 cases).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
TMP_BASE="${TMPDIR:-/tmp}"
TMP_BASE="${TMP_BASE%/}"
OUT_BIN="$(mktemp "$TMP_BASE/vt_hw_enc_verify.XXXXXX")"
trap 'rm -f "$OUT_BIN"' EXIT

clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fobjc-arc \
  -framework Foundation -framework CoreFoundation -framework CoreMedia \
  -framework CoreVideo -framework VideoToolbox \
  "$SCRIPT_DIR/vt_hw_enc_verify.mm" -o "$OUT_BIN"

HAS_DIAG=0
if sysctl kern.unixnu_disp_diag >/dev/null 2>&1; then
  HAS_DIAG=1
fi

read_vt_enc_row() {
  sysctl -n kern.unixnu_disp_diag 2>/dev/null | grep '^\[video vt enc\]' || true
}

BEFORE="$(read_vt_enc_row)"
echo "KERNEL_VT_ENC_BEFORE: ${BEFORE:-<not present on this kernel>}"

set +e
"$OUT_BIN" "$@"
RC=$?
set -e

AFTER="$(read_vt_enc_row)"
echo "KERNEL_VT_ENC_AFTER:  ${AFTER:-<not present on this kernel>}"

if [ "$RC" -ne 0 ]; then
  echo "VT_HW_ENC_VERIFY=FAIL (exit=$RC)"
  exit "$RC"
fi

# Cross-check parsed numeric counter deltas when running on a UniXNU kernel.
python3 - "$HAS_DIAG" "$BEFORE" "$AFTER" "$@" <<'PY'
import re, sys

has_diag = sys.argv[1] == "1"
before_s = sys.argv[2].strip()
after_s = sys.argv[3].strip()
args = sys.argv[4:]

frames = 120
duration = 0
p010 = False
i = 0
while i < len(args):
    if args[i] == "--frames" and i + 1 < len(args):
        frames = int(args[i + 1]); i += 2
    elif args[i] == "--duration-sec" and i + 1 < len(args):
        duration = int(args[i + 1]); i += 2
    elif args[i] == "--p010":
        p010 = True; i += 1
    else:
        i += 1

cases = 6 if p010 else 4
ll_cases = 3 if p010 else 2
min_per_case = max(1, (duration * 60) // 2) if duration > 0 else frames

ROW_RE = re.compile(
    r"\[video vt enc\]\s+sessions=(\d+)\s+in=(\d+)\s+out=(\d+)\s+lowlat=(\d+)\s+err=(\d+)\s+drop=(\d+)"
)

def parse_row(s):
    m = ROW_RE.fullmatch(s)
    if not m:
        return None
    return tuple(int(g) for g in m.groups())

if not has_diag:
    print("KERNEL_VT_ENC_CROSSCHECK=SKIP (non-UniXNU kernel: kern.unixnu_disp_diag absent)")
    sys.exit(0)

if not before_s and not after_s:
    print("VT_HW_ENC_VERIFY=FAIL (UniXNU kernel present but [video vt enc] telemetry row missing; encoder likely built OFF)")
    sys.exit(2)

if not before_s or not after_s:
    print("VT_HW_ENC_VERIFY=FAIL ([video vt enc] row missing in BEFORE or AFTER snapshot)")
    sys.exit(2)

b = parse_row(before_s)
a = parse_row(after_s)
if b is None or a is None:
    print(f"VT_HW_ENC_VERIFY=FAIL (unparseable [video vt enc] row: before={before_s!r} after={after_s!r})")
    sys.exit(2)

ds, din, dout, dll, derr, ddrop = (a[k] - b[k] for k in range(6))
print(f"KERNEL_VT_ENC_DELTA: sessions=+{ds} in=+{din} out=+{dout} lowlat=+{dll} err=+{derr} drop=+{ddrop}")

errors = []
if ds < cases:
    errors.append(f"sessions delta {ds} < {cases}")
if din < cases * min_per_case:
    errors.append(f"in delta {din} < {cases * min_per_case}")
if dout < cases * min_per_case:
    errors.append(f"out delta {dout} < {cases * min_per_case}")
if dout < din:
    errors.append(f"out delta {dout} < in delta {din} (silent frame loss)")
if dll < ll_cases * min_per_case:
    errors.append(f"lowlat delta {dll} < {ll_cases * min_per_case}")
if derr != 0:
    errors.append(f"err delta {derr} != 0")
if ddrop != 0:
    errors.append(f"drop delta {ddrop} != 0")

if errors:
    print("VT_HW_ENC_VERIFY=FAIL (" + "; ".join(errors) + ")")
    sys.exit(2)

print("KERNEL_VT_ENC_CROSSCHECK=PASS")
PY

echo "VT_HW_ENC_VERIFY=PASS"
