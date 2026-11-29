#!/usr/bin/env python3
"""Run the real board builder's local stock-input hook without an image build."""
import argparse
import ast
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
module = ast.parse(source)
start = next(i for i, node in enumerate(module.body) if isinstance(node, ast.Assign) and
             any(isinstance(t, ast.Name) and t.id == 'stock_generator' for t in node.targets))
end = next(i for i in range(start, len(module.body)) if isinstance(module.body[i], ast.Assign) and
           any(isinstance(t, ast.Name) and t.id == 'keyboard_firmware' for t in module.body[i].targets))
hook = compile(ast.Module(body=module.body[start:end], type_ignores=[]), '<production stock build hook>', 'exec')
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--manifest', type=Path)
args = parser.parse_args()

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    def run_case(name, manifest):
        board = root / name
        board.mkdir()
        compiled = []
        def compile_c(src, dst):
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'package'),
                            '-c', str(src), '-o', str(dst)], check=True)
            compiled.append(dst)
        env = {**os.environ}
        env.pop('SHENG_STOCK_AUDIO_MANIFEST', None)
        if manifest:
            env['SHENG_STOCK_AUDIO_MANIFEST'] = str(manifest)
        namespace = dict(DEVICE=ROOT, Path=Path, os=type('Environment', (), {'environ': env}), json=json,
                         board_dir=board, board_objects=[], compile_c=compile_c,
                         run=lambda cmd: subprocess.check_output([str(x) for x in cmd]))
        exec(hook, namespace)
        report = json.loads((board / 'stock-audio/stock-audio.json').read_text())
        assert len(compiled) == 1 and namespace['board_objects'] == compiled
        symbols = subprocess.check_output(['nm', str(compiled[0])], text=True)
        assert '_native_stock_audio' in symbols
        return report
    assert run_case('empty', None)['available'] is False
    if args.manifest:
        first = run_case('stock1', args.manifest.resolve())
        second = run_case('stock2', args.manifest.resolve())
        assert first['available'] and first['generated_sha256'] == second['generated_sha256']
        assert first['backend']['channels'] == 4 and first['backend']['bits'] == 24
        assert first['firmware_segments'] == 55 and len(first['coefficients']) == 6
        assert len(first['deferred_connections']) == 3
        print('PASS production stock build hook: empty + pinned inputs + deterministic regeneration')
    else:
        print('PASS production stock build hook: empty input descriptor')
