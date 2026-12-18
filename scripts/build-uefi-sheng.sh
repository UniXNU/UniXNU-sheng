#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
UNIXNU_ROOT=${UNIXNU_ROOT:-$ROOT/../UniXNU}
UEFI_DIR=${UEFI_DIR:-$([ -d "$ROOT/uefi-sheng" ] && echo "$ROOT/uefi-sheng" || echo "$ROOT/../uefi-sheng")}
[ -d "$UEFI_DIR" ] || { echo "uefi-sheng directory not found: $UEFI_DIR (set UEFI_DIR)" >&2; exit 1; }
cd "$ROOT"
if [ -f "$ROOT/scripts/check-sheng.py" ]; then
  python3 "$ROOT/scripts/check-sheng.py"
  python3 - <<'PY'
import json
from pathlib import Path
check = Path('build/sheng/check.json')
if check.is_file() and json.loads(check.read_text()).get('missing_vendor_inputs'):
    raise SystemExit('Import verified sheng firmware inputs before building')
PY
fi
export WORKSPACE=$UEFI_DIR
export EDK_TOOLS_PATH=$UNIXNU_ROOT/package/Mu_Basecore/BaseTools
export CONF_PATH=$ROOT/.cache/uefi-sheng-conf
export CLANG_BIN=${CLANG_BIN:-$ROOT/.cache/toolchain/}
export PYTHON_COMMAND=python3
DARWIN_BOOT=$([ -d "$UNIXNU_ROOT/drivers/DarwinBoot" ] && echo "$UNIXNU_ROOT/drivers/DarwinBoot" || echo "$ROOT/drivers/DarwinBoot")
export PACKAGES_PATH=$UEFI_DIR:$UEFI_DIR/Platforms/Xiaomi:$UNIXNU_ROOT/package:$DARWIN_BOOT:$UNIXNU_ROOT/package/Mu_Basecore:$UEFI_DIR/Common/Mu:$UEFI_DIR/Common/Mu_OEM_Sample:$UEFI_DIR/Silicon/Qualcomm:$UEFI_DIR/Silicon/Silicium:$UEFI_DIR/Silicium-ACPI:$UEFI_DIR/Silicium-ACPI/Platforms/Xiaomi:$UEFI_DIR/Silicium-ACPI/Silicon/Qualcomm
export PATH=$EDK_TOOLS_PATH/BinWrappers/PosixLike:$EDK_TOOLS_PATH/Source/C/bin:$PATH
mkdir -p "$CONF_PATH"
for NAME in target tools_def build_rule; do
  if [ ! -f "$CONF_PATH/$NAME.txt" ]; then
    cp "$EDK_TOOLS_PATH/Conf/$NAME.template" "$CONF_PATH/$NAME.txt"
  fi
done
# Board patches for the shared Mu base checkout. They are applied only for the
# build and always reverted, so the checkout stays clean (as upstream does).
MU_BASE=$UNIXNU_ROOT/package/Mu_Basecore
APPLIED_PATCHES=()
revert_patches() {
  for PATCH in "${APPLIED_PATCHES[@]:-}"; do
    [ -n "$PATCH" ] && git -C "$MU_BASE" apply --reverse "$PATCH"
  done
  return 0
}
trap revert_patches EXIT
for PATCH in "$UEFI_DIR/Resources/MuPatches/Gic-Spurious.patch"; do
  if [ -f "$PATCH" ]; then
    git -C "$MU_BASE" apply --check "$PATCH"
    git -C "$MU_BASE" apply "$PATCH"
    APPLIED_PATCHES+=("$PATCH")
  fi
done
SHENG_RAM_GB=${SHENG_RAM_GB:-8}
case "$SHENG_RAM_GB" in
  8|12|16) ;;
  *) echo "error: SHENG_RAM_GB must be 8, 12, or 16 (got '$SHENG_RAM_GB')" >&2; exit 2 ;;
esac
cd "$WORKSPACE"
rm -rf "Build/shengPkg/${TARGET:-DEBUG}_CLANGPDB/AARCH64/shengPkg/Library/MemoryMapLib"
build -p Platforms/Xiaomi/shengPkg/sheng.dsc -a AARCH64 -b "${TARGET:-DEBUG}" \
  -t CLANGPDB -n "${JOBS:-4}" -D FD_BASE=0xA7100000 -D FD_SIZE=0x300000 \
  -D FD_BLOCKS=768 -D ENABLE_SECUREBOOT=1 -D DEVICE_MODEL=sheng \
  -D MEMORY_PROTECTION=TRUE -D SHIP_MODE=FALSE -D BUILDID_STRING=sheng-research \
  -D SHENG_RAM_GB="$SHENG_RAM_GB"
