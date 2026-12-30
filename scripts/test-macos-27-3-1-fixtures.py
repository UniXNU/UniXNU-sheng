#!/usr/bin/env python3
"""Host unit tests for Sheng macOS 27.3.1 (26C91) ABI fixtures, board.toml, and UVC SHA guard."""
import importlib.util
import json
import tomllib
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
EXPECTED_26C91_SHA = '0c825660283362c6cfaf03a042f4d3e819d1c83d75b9d8fef980db0965157b87'
FIXTURES = (
    'hid-device-26C91.json',
    'hid-event-service-26C91.json',
    'legacy-display-26C91.json',
    'net-ether-26C91.json',
    'software-aes-26C91.json',
    'usb-uvc-26C91.json',
    'usb-xdci-26C91.json',
    'usb-xhci-26C91.json',
)


class ShengMacos2731FixtureTests(unittest.TestCase):
    def test_all_eight_26c91_abi_fixtures_match_kernelcache_sha(self):
        for name in FIXTURES:
            data = json.loads((DEVICE / 'scripts' / name).read_text(encoding='utf-8'))
            self.assertEqual(data['kernelcache_sha256'], EXPECTED_26C91_SHA, name)
            self.assertEqual(data['collection_slide'], '0x1f000000000', name)
            if 'base_slots' in data:
                self.assertEqual(data['base_slots'], 272, name)
            elif 'controller' in data:
                self.assertEqual(data['controller']['base_slots'], 272, name)

    def test_board_toml_has_parallel_26c91_without_breaking_26c5035r(self):
        board = tomllib.loads((DEVICE / 'board.toml').read_text(encoding='utf-8'))
        overrides = board['os_overrides']
        self.assertIn('macos-27.3-26C5035r', overrides)
        self.assertIn('macos-27.3.1-26C91', overrides)
        ov_new = overrides['macos-27.3.1-26C91']
        self.assertEqual(ov_new['payload']['runtime']['data_gib'], 210)
        self.assertEqual(len(ov_new['payload']['text_fixups']), 4)

    def test_build_sheng_uvc_rejects_mismatched_kernelcache_sha(self):
        spec = importlib.util.spec_from_file_location('build_sheng_uvc_mod', DEVICE / 'scripts/build-sheng-uvc.py')
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)

        def require(ok, msg):
            if not ok:
                raise ValueError(msg)

        with self.assertRaises(ValueError):
            mod.build_virtual_uvc(
                DEVICE, DEVICE / '.nonexistent', DEVICE / '.nonexistent',
                '0000000000000000000000000000000000000000000000000000000000000000',
                None, 'arm64e-apple-macos27.0', None, None,
                0x1f000000000, None, None, None, require, build='26C91',
            )


if __name__ == '__main__':
    unittest.main()
