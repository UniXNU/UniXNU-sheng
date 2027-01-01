#!/usr/bin/env python3
"""Exercise package.sh with a synthetic firmware cache and no network or build."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FILES = {'fpcsheng.mbn': b'fixture-fpc', 'keymint.mbn': b'fixture-km'}


class FingerprintPackage(unittest.TestCase):
    def setUp(self):
        self.device = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        scripts = self.device / 'scripts'
        scripts.mkdir()
        for name in ('package.sh', 'stage-fingerprint-firmware.py'):
            shutil.copyfile(ROOT / 'scripts' / name, scripts / name)
        self.cache = self.device / '.cache/firmware/qcom/sm8550/sheng'
        self.cache.mkdir(parents=True)
        manifest = self.device / 'firmware/fingerprint/manifest.json'
        manifest.parent.mkdir(parents=True)
        manifest.write_text(json.dumps({
            'prefix': 'fixture',
            'files': {name: {'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}
                      for name, data in FILES.items()},
        }))
        (scripts / 'download-sheng-firmware.py').write_text('print("fixture download")\n')
        (scripts / 'extract-sheng-firmware.py').write_text(f'''
import os, sys
from pathlib import Path
assert sys.argv[1:] == ['--delete-archive']
cache = Path(os.environ['UNIXNU_DEVICE']) / '.cache/firmware/qcom/sm8550/sheng'
print("fixture extract")
for name, data in {FILES!r}.items():
    if name != os.environ.get('OMIT'):
        (cache / name).write_bytes(data)
''')
        (self.device / 'unixnu').write_text('''
import os, sys, subprocess
from pathlib import Path
root = Path(__file__).resolve().parent
assert sys.argv[1] == 'release'
print('fixture release ' + os.environ.get('UNIXNU_REQUIRE_FINGERPRINT_TA', 'unset'), flush=True)
if '--check' not in sys.argv and 'macos-27' in sys.argv:
    subprocess.run([sys.executable, root / 'scripts/stage-fingerprint-firmware.py', root / 'stage'], check=True)
''')

    def package(self, *args, success=True, **env):
        cmd = ['bash', self.device / 'scripts/package.sh', '--unixnu', self.device, *args]
        result = subprocess.run(cmd, cwd=self.device, env={'PATH': os.environ['PATH'], **env},
                                capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode == 0, success, result.stderr)
        return [line for line in result.stdout.splitlines() if line.startswith('fixture ')]

    def test_clean_repeated_and_partial_cache(self):
        prepared = ['fixture download', 'fixture extract', 'fixture release 1']
        self.assertEqual(self.package(), prepared)
        for name, data in FILES.items():
            self.assertEqual((self.device / 'stage/fixture' / name).read_bytes(), data)
        self.assertEqual(self.package('--os', 'macos-27'), ['fixture release 1'])
        for name in FILES:
            (self.cache / name).unlink()
            self.assertEqual(self.package('--os', 'macos'), prepared)

    def test_missing_and_corrupt_inputs(self):
        self.package(success=False, OMIT='keymint.mbn')
        (self.cache / 'keymint.mbn').write_bytes(b'bad')
        self.package(success=False)
        self.assertFalse((self.device / 'stage/report.json').exists())

    def test_skip_and_forwarded_options(self):
        self.assertEqual(self.package('--dry-run'), [])
        for args in (('--os', '27'), ('--skip-extract',), ('--vendor-source', 'fixture'),
                     ('--check',), ('--no-deps',), ('--', '--no-deps'), ('--', '--check')):
            with self.subTest(args=args):
                self.assertEqual(self.package(*args), ['fixture release unset'])
        self.assertEqual(self.package(UNIXNU_ALLOW_MISSING_FIRMWARE='1'), ['fixture release unset'])
        self.assertEqual(self.package(UNIXNU_REQUIRE_FINGERPRINT_TA='0'), ['fixture release 0'])
        self.assertEqual(self.package('--no-deps', UNIXNU_REQUIRE_FINGERPRINT_TA='1', success=False),
                         ['fixture release 1'])


if __name__ == '__main__':
    unittest.main()
