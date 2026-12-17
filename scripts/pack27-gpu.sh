#!/usr/bin/env bash
# Pack the iPadOS 27 GPU addon (NativeMetal by default, or legacy m2v/Turnip with GPU_BACKEND=m2v)
# and its trust bundle from the current builds.
# iPadOS 27 uses pure-kernel NativeIOA2Audio, so no userspace audio HAL plugin is bundled.
# usage: pack27-gpu.sh [make-gpu-addon args...]   -> out/.../addon27g.bin, trust27g.bundle
set -euo pipefail
DEVICE=$(cd "$(dirname "$0")/.." && pwd)
UNIXNU_ROOT=${UNIXNU_ROOT:-$DEVICE/../UniXNU}
PAGE_SIZE=${UNIXNU_PAGE_SIZE:-16384}
GPU_BACKEND=${UNIXNU_GPU_BACKEND:-${GPU_BACKEND:-native}}
CFG_DIR=$([ "$PAGE_SIZE" = "4096" ] && echo sheng_ipados27_4k || echo sheng_ipados27)
X="$UNIXNU_ROOT/out/sheng/ipados-27.0.1-24A446"
T="$X/$CFG_DIR/tree"
if [ "$GPU_BACKEND" = "native" ]; then
  P=${ADRENO_PLUGIN_DIR:-$T/build/native-metal-plugin27}
  [ -d "$P" ] || P="$T/build/adreno-metal-plugin27"
else
  P=${ADRENO_PLUGIN_DIR:-$T/build/adreno-metal-plugin27}
fi
rm -f "$X/gpu27.bin" "$X/addon27g.bin" "$X/trust27g.bundle"
ADRENO_PLUGIN_DIR="$P" python3 "$T/scripts/make-gpu-addon.py" --publish --no-daemon "$@" \
  --wallpaper "$X/wallpaper27" --wallpaper-floating "$X/wallpaper27-floating" "$X/addon27g.bin" | tail -1
cdhashes=()
while IFS= read -r h; do
  [ -n "$h" ] && cdhashes+=("$h")
done < <(python3 - "$P/trust.json" <<'PY'
import json, sys
t = json.load(open(sys.argv[1]))
for key in ('cdhash', 'plugin_cdhash', 'turnip_cdhash'):
    if t.get(key):
        print(t[key])
PY
)
python3 "$UNIXNU_ROOT/scripts/trust-append-module.py" "$X/$CFG_DIR/kernel/ipsw-trust.bundle" "$X/trust27g.bundle" "${cdhashes[@]}"
