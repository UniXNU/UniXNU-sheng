#!/bin/bash
set -euo pipefail

# The Intel image already has LLVM 22. Installing unversioned llvm compiles
# a newer release from source because current formulae have no Intel bottle.
if [ "$(uname -m)" = x86_64 ]; then
  LLVM_PREFIX=$(brew --prefix llvm@22)
  test -x "$LLVM_PREFIX/bin/clang"
  "$LLVM_PREFIX/bin/clang" --version
  # The matching lld formula still publishes a compatible Intel Sonoma bottle.
  # Its LLVM dependency is already installed; don't replace that dependency.
  if [ ! -x "$(brew --prefix lld@22)/bin/lld-link" ]; then
    brew install --force-bottle --ignore-dependencies lld@22
  fi
  LLD_PREFIX=$(brew --prefix lld@22)
  generic_llvm="$(brew --prefix)/opt/llvm"
  if [ ! -e "$generic_llvm" ]; then
    ln -s "$LLVM_PREFIX" "$generic_llvm"
  fi
  test "$(cd "$generic_llvm" && pwd -P)" = "$(cd "$LLVM_PREFIX" && pwd -P)"
else
  brew install llvm lld
  LLVM_PREFIX=$(brew --prefix llvm)
  LLD_PREFIX=$(brew --prefix lld)
fi

# Reuse the runner's working tools and install only missing dependencies.
test -x "$(brew --prefix bison)/bin/bison" || brew install bison
for item in 'dtc:dtc' 'mtools:mformat' 'blacktop/tap/ipsw:ipsw' 'glslang:glslangValidator'; do
  formula=${item%%:*}
  executable=${item#*:}
  if ! command -v "$executable" >/dev/null; then
    brew install "$formula"
  fi
done
for item in 'cmake:cmake' 'ninja:ninja' 'pkgconf:pkg-config' 'rustup:rustup' 'unifdef:unifdef' 'zstd:zstd'; do
  formula=${item%%:*}
  executable=${item#*:}
  command -v "$executable" >/dev/null || brew install "$formula"
done
test -d "$(brew --prefix openssl@3)/lib" || brew install openssl@3

# Stage only the firmware tools. XNU keeps Xcode's compiler on PATH.
toolchain_dir="$(pwd)/uefi-toolchain"
mkdir -p "$toolchain_dir"
for name in clang llvm-lib llvm-rc llvm-nm llvm-objcopy; do
  ln -sf "$LLVM_PREFIX/bin/$name" "$toolchain_dir/$name"
done
ln -sf "$LLD_PREFIX/bin/lld-link" "$toolchain_dir/lld-link"
python3 - "$toolchain_dir" <<'PY'
import pathlib,re,subprocess,sys
p=pathlib.Path(sys.argv[1])
versions=[]
for name in ('clang','lld-link'):
    s=subprocess.check_output([str(p/name),'--version'],text=True)
    print(s,flush=True)
    versions.append(re.search(r'\b(\d+\.\d+\.\d+)\b',s).group(1))
if versions[0] != versions[1]:
    raise SystemExit('Firmware compiler and linker releases differ')
PY
echo "CLANG_BIN=$toolchain_dir/" >> "$GITHUB_ENV"
echo "$HOME/.cargo/bin" >> "$GITHUB_PATH"
echo "$(brew --prefix bison)/bin" >> "$GITHUB_PATH"
echo "NATIVE_METAL_DIR=$(pwd)/NativeMetal" >> "$GITHUB_ENV"
echo "UNIXNU_NATIVEMETAL_DIR=$(pwd)/NativeMetal" >> "$GITHUB_ENV"

channel=$(python3 - <<'PY'
import tomllib
from pathlib import Path
p=Path('NativeMetal/rust-toolchain.toml')
print(tomllib.loads(p.read_text()).get('toolchain',{}).get('channel','stable') if p.exists() else 'stable')
PY
)
rustup toolchain install "$channel" --profile minimal --component rust-src
rustup default "$channel"
for name in clang xcodebuild make git ninja cmake dtc fdtget fdtput aea compression_tool mformat mcopy ipsw unifdef zstd; do
  command -v "$name" >/dev/null || { echo "missing tool: $name" >&2; exit 1; }
done
