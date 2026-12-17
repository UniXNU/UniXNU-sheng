#!/usr/bin/env bash
# UniXNU-sheng packaging entrypoint.
# Builds and packages boot.img, payload.img, kernel.macho and package.manifest.json
# via UniXNU's "unixnu release" pipeline.
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/package.sh [OPTIONS] [-- EXTRA_UNIXNU_ARGS...]

Options:
  --os <macos|macos-27|27|26|17|PROFILE>
                          Target OS profile (default: macos-27). "macos" aliases "macos-27".
  --unixnu <path>         Path to UniXNU checkout (overrides UNIXNU_ROOT and board.toml).
  --page-size <16k|4k>    CPU page size (default: 16k for macos/27, 4k for 26/17).
                          GPU SMMU always uses 4 KiB pages (16K/4K hybrid on 16k).
  --gpu-backend <native|m2v>
                          Metal GPU backend (default: native [NativeMetal]).
  --uefi <path>           Path to uefi-sheng checkout (forwarded to unixnu).
  --init-data             Create a new installation Data seed if none exists (forwarded).
  --vendor-source <path>  Optional vendor firmware dump directory/image for extract-files.py.
  --skip-extract          Skip extract-files.py and allow missing optional proprietary firmware
                          (sets UNIXNU_ALLOW_MISSING_FIRMWARE=1 for clean OSS CI).
  --dry-run               Print resolved paths, defconfig and command without building.
  -h, --help              Show this help text and exit.

Any other options (such as --no-deps, --check, --unique-chip-id, --data-ramdisk, --ipsw)
are forwarded directly to "unixnu release".
EOF
}

DEVICE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
OS_RAW=""
UNIXNU_ARG="${UNIXNU_ROOT:-}"
PAGE_SIZE_RAW=""
GPU_BACKEND="${UNIXNU_GPU_BACKEND:-native}"
UEFI_ARG="${UNIXNU_UEFI:-}"
INIT_DATA=0
SKIP_EXTRACT=0
VENDOR_SOURCE="${SHENG_VENDOR_SOURCE:-}"
DRY_RUN=0
NO_DEPS=0
EXTRA_ARGS=()

while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help)
      usage
      exit 0
      ;;
    --os)
      [ $# -ge 2 ] || { echo "error: --os requires a value" >&2; exit 2; }
      OS_RAW="$2"; shift 2
      ;;
    --os=*)
      OS_RAW="${1#*=}"; shift
      ;;
    --unixnu)
      [ $# -ge 2 ] || { echo "error: --unixnu requires a path" >&2; exit 2; }
      UNIXNU_ARG="$2"; shift 2
      ;;
    --unixnu=*)
      UNIXNU_ARG="${1#*=}"; shift
      ;;
    --page-size)
      [ $# -ge 2 ] || { echo "error: --page-size requires 16k or 4k" >&2; exit 2; }
      PAGE_SIZE_RAW="$2"; shift 2
      ;;
    --page-size=*)
      PAGE_SIZE_RAW="${1#*=}"; shift
      ;;
    --gpu-backend)
      [ $# -ge 2 ] || { echo "error: --gpu-backend requires native or m2v" >&2; exit 2; }
      GPU_BACKEND="$2"; shift 2
      ;;
    --gpu-backend=*)
      GPU_BACKEND="${1#*=}"; shift
      ;;
    --uefi)
      [ $# -ge 2 ] || { echo "error: --uefi requires a path" >&2; exit 2; }
      UEFI_ARG="$2"; shift 2
      ;;
    --uefi=*)
      UEFI_ARG="${1#*=}"; shift
      ;;
    --init-data)
      INIT_DATA=1; shift
      ;;
    --skip-extract)
      SKIP_EXTRACT=1; shift
      ;;
    --vendor-source)
      [ $# -ge 2 ] || { echo "error: --vendor-source requires a path" >&2; exit 2; }
      VENDOR_SOURCE="$2"; shift 2
      ;;
    --vendor-source=*)
      VENDOR_SOURCE="${1#*=}"; shift
      ;;
    --dry-run)
      DRY_RUN=1; shift
      ;;
    --no-deps)
      NO_DEPS=1
      EXTRA_ARGS+=("$1"); shift
      ;;
    --)
      shift
      EXTRA_ARGS+=("$@")
      break
      ;;
    *)
      EXTRA_ARGS+=("$1"); shift
      ;;
  esac
done

case "${OS_RAW:-macos}" in
  macos|macos-27|macos-27.3-26C5035r)
    OS_ARG="macos-27"
    OS_PROFILE="macos-27.3-26C5035r"
    DEFAULT_PAGE_SIZE="16k"
    ;;
  27|ipados-27|ipados-27.0.1-24A446)
    OS_ARG="27"
    OS_PROFILE="ipados-27.0.1-24A446"
    DEFAULT_PAGE_SIZE="16k"
    ;;
  26|ipados-26|ipados-26.2-23F84)
    OS_ARG="26"
    OS_PROFILE="ipados-26.2-23F84"
    DEFAULT_PAGE_SIZE="4k"
    ;;
  17|ipados-17|ipados-17.0-21A5248v)
    OS_ARG="17"
    OS_PROFILE="ipados-17.0-21A5248v"
    DEFAULT_PAGE_SIZE="4k"
    ;;
  *)
    OS_ARG="$OS_RAW"
    OS_PROFILE="$OS_RAW"
    DEFAULT_PAGE_SIZE="16k"
    ;;
esac

case "${PAGE_SIZE_RAW:-$DEFAULT_PAGE_SIZE}" in
  16k|16K|16384)
    PAGE_SIZE_LABEL="16k"
    PAGE_SIZE_BYTES="16384"
    ;;
  4k|4K|4096)
    PAGE_SIZE_LABEL="4k"
    PAGE_SIZE_BYTES="4096"
    ;;
  *)
    echo "error: unsupported --page-size '${PAGE_SIZE_RAW}' (expected 16k or 4k)" >&2
    exit 2
    ;;
esac

case "$GPU_BACKEND" in
  native|m2v) ;;
  *)
    echo "error: unsupported --gpu-backend '${GPU_BACKEND}' (expected native or m2v)" >&2
    exit 2
    ;;
esac

if [ "$OS_ARG" = "17" ] || [ "$OS_ARG" = "26" ]; then
  if [ "$PAGE_SIZE_LABEL" = "16k" ]; then
    echo "error: --page-size 16k is only supported for macOS 27 and iPadOS 27 (got --os ${OS_ARG})" >&2
    exit 2
  fi
fi

# Resolve defconfig override only when explicitly choosing optional 4K CPU on 16K-default profiles.
DEFCONFIG_OVERRIDE=""
if [ "$PAGE_SIZE_LABEL" = "4k" ]; then
  case "$OS_ARG" in
    macos-27) DEFCONFIG_OVERRIDE="sheng_macos_4k_defconfig" ;;
    27) DEFCONFIG_OVERRIDE="sheng_ipados27_4k_defconfig" ;;
  esac
fi

if [ -n "$UNIXNU_ARG" ]; then
  UNIXNU="$UNIXNU_ARG"
else
  UNIXNU=$(python3 - "$DEVICE/board.toml" <<'PY'
import sys, tomllib
package = tomllib.load(open(sys.argv[1], 'rb')).get('package', {})
if 'unixnu' not in package:
    sys.exit('board.toml needs [package] unixnu = "<path of the UniXNU checkout, relative to this repository>"')
print(package['unixnu'])
PY
  )
fi
case "$UNIXNU" in
  /*) ROOT="$UNIXNU" ;;
  *) ROOT=$(cd "$DEVICE/$UNIXNU" && pwd) ;;
esac
[ -f "$ROOT/unixnu" ] || { echo "error: UniXNU entrypoint not found at $ROOT/unixnu" >&2; exit 1; }

export UNIXNU_PAGE_SIZE="$PAGE_SIZE_BYTES"
export UNIXNU_GPU_BACKEND="$GPU_BACKEND"
if [ "$SKIP_EXTRACT" = 1 ]; then
  export UNIXNU_ALLOW_MISSING_FIRMWARE=1
fi

RELEASE_ARGS=(release -D "$DEVICE" --os "$OS_ARG" --gpu-backend "$GPU_BACKEND")
[ -n "$UEFI_ARG" ] && RELEASE_ARGS+=(--uefi "$UEFI_ARG")
[ "$INIT_DATA" = 1 ] && RELEASE_ARGS+=(--init-data)
[ ${#EXTRA_ARGS[@]} -gt 0 ] && RELEASE_ARGS+=("${EXTRA_ARGS[@]}")

if [ "$DRY_RUN" = 1 ]; then
  echo "device:        $DEVICE"
  echo "unixnu:        $ROOT"
  echo "os:            $OS_ARG ($OS_PROFILE)"
  echo "page_size:     $PAGE_SIZE_LABEL ($PAGE_SIZE_BYTES bytes)"
  echo "gpu_backend:   $GPU_BACKEND"
  echo "defconfig:     ${DEFCONFIG_OVERRIDE:-<board.toml default>}"
  echo "skip_extract:  $SKIP_EXTRACT"
  echo "command:       python3 $ROOT/unixnu ${RELEASE_ARGS[*]}"
  exit 0
fi

# Prepare Ath12kWifi upstream Linux driver sources when Wi-Fi is enabled.
WIFI_FETCH="$DEVICE/drivers/Ath12kWifi/tools/fetch-sources.py"
if [ "$NO_DEPS" = 0 ] && [ -f "$WIFI_FETCH" ]; then
  if [ ! -d "$DEVICE/drivers/Ath12kWifi/deps/linux" ]; then
    python3 "$WIFI_FETCH"
  fi
fi

# Handle proprietary vendor firmware extraction cleanly.
if [ "$SKIP_EXTRACT" = 0 ] && [ -f "$DEVICE/scripts/extract-files.py" ]; then
  if [ -n "$VENDOR_SOURCE" ]; then
    python3 "$DEVICE/scripts/extract-files.py" "$VENDOR_SOURCE" --device "$DEVICE"
  elif [ ! -f "$DEVICE/.cache/firmware/qcom/sm8550/sheng/vpu30_4v.mbn" ] && \
       [ ! -f "$DEVICE/.cache/firmware/qcom/sm8550/sheng/devauth.mbn" ]; then
    # Clean OSS / CI checkout without local proprietary vendor dump: allow optional
    # video/devauth/fingerprint firmware staging to skip cleanly.
    export UNIXNU_ALLOW_MISSING_FIRMWARE="${UNIXNU_ALLOW_MISSING_FIRMWARE:-1}"
  fi
fi

if [ -n "$DEFCONFIG_OVERRIDE" ]; then
  exec python3 - "$ROOT" "$DEVICE" "$DEFCONFIG_OVERRIDE" "${RELEASE_ARGS[@]}" <<'PY'
import sys
from pathlib import Path

root, device, defconfig, *argv = sys.argv[1:]
sys.path.insert(0, str(Path(root) / 'scripts'))
from unixnu import cli, config as cfg

board_path = (Path(device) / 'board.toml').resolve()
orig_load_toml = cfg.load_toml


def patched_load_toml(path):
    data = orig_load_toml(path)
    if Path(path).resolve() == board_path:
        pkg = data.setdefault('package', {}).setdefault('defconfig', {})
        for key in list(pkg):
            if defconfig.startswith('sheng_macos') and key.startswith('macos-'):
                pkg[key] = defconfig
            elif defconfig.startswith('sheng_ipados27') and key.startswith('ipados-27'):
                pkg[key] = defconfig
    return data


cfg.load_toml = patched_load_toml
cli.main(argv)
PY
fi

exec python3 "$ROOT/unixnu" "${RELEASE_ARGS[@]}"
