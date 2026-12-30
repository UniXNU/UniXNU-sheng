#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate configs/companion-pins.toml and CI workflow reproducibility invariants."""
from __future__ import annotations

import re
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHA_RE = re.compile(r'^[0-9a-f]{40}$')


def parse_fallback(text: str) -> dict[str, str]:
    pins: dict[str, str] = {}
    sec = None
    for raw in text.splitlines():
        line = raw.split('#', 1)[0].strip()
        if not line:
            continue
        m = re.match(r'^\[companion\.([a-z0-9_]+)\]$', line)
        if m:
            sec = m.group(1)
            continue
        m = re.match(r'^commit\s*=\s*"([0-9a-fA-F]{40})"$', line)
        if sec and m:
            pins[sec] = m.group(1)
    return pins


def main() -> int:
    pins_path = ROOT / 'configs/companion-pins.toml'
    text = pins_path.read_text(encoding='utf-8')
    data = tomllib.loads(text)
    comp = data.get('companion', {})
    expected = {
        'unixnu': 'UniXNU/UniXNU',
        'nativemetal': 'UniXNU/NativeMetal',
        'uefi': 'UniXNU/uefi-sheng',
    }
    fallback = parse_fallback(text)
    pins: dict[str, str] = {}
    for key, repo in expected.items():
        entry = comp.get(key)
        assert isinstance(entry, dict), f'missing [companion.{key}]'
        assert entry.get('repository') == repo, f'companion.{key}.repository != {repo}'
        sha = entry.get('commit', '')
        assert SHA_RE.fullmatch(sha), f'companion.{key}.commit is not 40-hex lowercase: {sha!r}'
        assert fallback.get(key) == sha, f'Python 3.9 fallback parser mismatch for {key}'
        pins[key] = sha

    # Verify sm8550 feed pin matches unixnu.lock.
    feeds = tomllib.loads((ROOT / 'feeds.toml').read_text(encoding='utf-8'))
    lock = tomllib.loads((ROOT / 'unixnu.lock').read_text(encoding='utf-8'))
    sm8550_feed = [s['commit'] for s in feeds['source'] if s.get('name') == 'sm8550']
    assert len(sm8550_feed) == 1 and SHA_RE.fullmatch(sm8550_feed[0]), 'invalid feeds.toml sm8550 commit'
    assert lock['source']['sm8550']['commit'] == sm8550_feed[0], 'feeds.toml and unixnu.lock sm8550 mismatch'

    # Verify both workflows check out device before refs, read companion-pins.toml,
    # never fall back to floating "main", and wire uefi_ref dynamically.
    for wf_rel in ('.github/workflows/package.yml', '.github/workflows/macos-lab.yml'):
        wf = (ROOT / wf_rel).read_text(encoding='utf-8')
        assert 'device/configs/companion-pins.toml' in wf, f'{wf_rel}: missing companion-pins.toml read'
        assert 'echo "main"' not in wf, f'{wf_rel}: must not fall back to floating main'
        assert 'ref: ${{ steps.refs.outputs.uefi_ref }}' in wf, f'{wf_rel}: uefi-sheng must use steps.refs.outputs.uefi_ref'
        idx_dev = wf.index('path: device')
        idx_refs = wf.index('id: refs')
        assert idx_dev < idx_refs, f'{wf_rel}: device checkout must precede refs step'
        assert 'REF_TYPE: ${{ github.ref_type }}' in wf, f'{wf_rel}: missing github.ref_type guard'

    # Exercise exact bash resolution logic across all 5 scenarios (tag, main, paired branch,
    # unmatched branch, and explicit override) using a mocked git ls-remote.
    script = f"""
set -euo pipefail
PIN_UNIXNU={pins['unixnu']}
PIN_NATIVEMETAL={pins['nativemetal']}
git() {{
  # Mock: only feat/paired exists on UniXNU/UniXNU; nothing exists on NativeMetal.
  if [ "$1" = "ls-remote" ] && [ "$4" = "https://github.com/UniXNU/UniXNU.git" ] && [ "$5" = "feat/paired" ]; then
    return 0
  fi
  return 2
}}
resolve_ref() {{
  local repo="$1"
  local override="$2"
  local pinned="$3"
  if [ -n "$override" ]; then
    echo "$override"
    return
  fi
  if [ "$REF_TYPE" = "branch" ] && [ -n "$REF_NAME" ] && [ "$REF_NAME" != "main" ] && \
     git ls-remote --exit-code --heads "https://github.com/$repo.git" "$REF_NAME" >/dev/null 2>&1; then
    echo "$REF_NAME"
  else
    echo "$pinned"
  fi
}}

# 1. Release tag (even if a branch with the same name existed) -> always pinned SHA
REF_TYPE=tag REF_NAME=feat/paired
[ "$(resolve_ref UniXNU/UniXNU "" "$PIN_UNIXNU")" = "$PIN_UNIXNU" ]
[ "$(resolve_ref UniXNU/NativeMetal "" "$PIN_NATIVEMETAL")" = "$PIN_NATIVEMETAL" ]

# 2. main branch -> always pinned SHA
REF_TYPE=branch REF_NAME=main
[ "$(resolve_ref UniXNU/UniXNU "" "$PIN_UNIXNU")" = "$PIN_UNIXNU" ]
[ "$(resolve_ref UniXNU/NativeMetal "" "$PIN_NATIVEMETAL")" = "$PIN_NATIVEMETAL" ]

# 3. Paired feature branch -> matches UniXNU branch, falls back to pinned NativeMetal
REF_TYPE=branch REF_NAME=feat/paired
[ "$(resolve_ref UniXNU/UniXNU "" "$PIN_UNIXNU")" = "feat/paired" ]
[ "$(resolve_ref UniXNU/NativeMetal "" "$PIN_NATIVEMETAL")" = "$PIN_NATIVEMETAL" ]

# 4. Unmatched fork/feature branch -> pinned SHAs
REF_TYPE=branch REF_NAME=my-fork-branch
[ "$(resolve_ref UniXNU/UniXNU "" "$PIN_UNIXNU")" = "$PIN_UNIXNU" ]
[ "$(resolve_ref UniXNU/NativeMetal "" "$PIN_NATIVEMETAL")" = "$PIN_NATIVEMETAL" ]

# 5. Explicit override -> wins on tag or branch
REF_TYPE=tag REF_NAME=v1.0.1
[ "$(resolve_ref UniXNU/UniXNU "main" "$PIN_UNIXNU")" = "main" ]
[ "$(resolve_ref UniXNU/NativeMetal "deadbeef" "$PIN_NATIVEMETAL")" = "deadbeef" ]
"""
    subprocess.run(['bash', '-c', script], check=True)
    print(f'PASS: companion-pins.toml + workflow pin invariants ({pins["unixnu"][:7]}, {pins["nativemetal"][:7]}, {pins["uefi"][:7]})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
