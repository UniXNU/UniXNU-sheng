#!/bin/bash
# Host transport only. Pass the NativeHexagon checkout as the first argument.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
k=$here/../package/BaldurCdsp
h=${1:?NativeHexagon checkout}
d=$(mktemp -d)
trap 'rm -f "$d"/{direct.inc,skel.o,kernels.o,live.o,check}; rmdir "$d"' EXIT
cmp "$k/QcomDirectPlan.h" "$h/package/QcomCdsp/QcomDirectPlan.h"
sed -n '/^baldur_cdsp_session_direct(/,/^}/p' "$k/BaldurCdspPas.cpp" > "$d/direct.inc"
flags=(-Wall -Wextra -Werror -O1 -fsanitize=address,undefined -fno-sanitize-recover=all)
clang "${flags[@]}" -c "$h/scripts/ane-plan-live.c" -o "$d/live.o"
clang "${flags[@]}" -c "$h/package/QcomHtp/kernels.c" -o "$d/kernels.o"
clang "${flags[@]}" -c "$h/package/QcomHtp/skel_entry.c" -o "$d/skel.o"
clang++ -std=c++17 "${flags[@]}" -I"$k" -I"$d" "$here/test-direct-plan.cpp" "$d"/*.o -o "$d/check"
"$d/check" direct
