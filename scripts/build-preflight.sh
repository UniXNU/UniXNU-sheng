#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
UNIXNU_ROOT=${UNIXNU_ROOT:-$ROOT/../UniXNU}
cd "$ROOT"
export WORKSPACE=$ROOT
export PACKAGES_PATH=$ROOT:$UNIXNU_ROOT/package/Mu_Basecore
export EDK_TOOLS_PATH=$UNIXNU_ROOT/package/Mu_Basecore/BaseTools
export CONF_PATH=${CONF_PATH:-$ROOT/.cache/uefi-sheng-conf}
export CLANG_BIN=${CLANG_BIN:-$ROOT/.cache/toolchain/}
export PYTHON_COMMAND=python3
export PATH=$EDK_TOOLS_PATH/BinWrappers/PosixLike:$EDK_TOOLS_PATH/Source/C/bin:$PATH
mkdir -p "$CONF_PATH"
for NAME in target tools_def build_rule; do
  if [ ! -f "$CONF_PATH/$NAME.txt" ]; then
    cp "$EDK_TOOLS_PATH/Conf/$NAME.template" "$CONF_PATH/$NAME.txt"
  fi
done
build -p drivers/ShengPreflight/ShengPreflight.dsc -a AARCH64 -b "${TARGET:-DEBUG}" -t CLANGPDB -n "${JOBS:-4}"
