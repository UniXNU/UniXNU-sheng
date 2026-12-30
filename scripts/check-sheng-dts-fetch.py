#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the sheng DTS cache and retry policy without network access."""
import hashlib
import http.client
import importlib.util
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, call, patch
from urllib.error import HTTPError, URLError

source = Path(__file__).with_name('fetch-sheng-dts.py')
spec = importlib.util.spec_from_file_location('sheng_dts', source)
dts = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dts)


class DtsFetchTest(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.object(dts, 'ROOT', root))
        self.urlopen = self.enterContext(patch('urllib.request.urlopen'))
        self.sleep = self.enterContext(patch('time.sleep'))
        self.path = root / dts.BOARD
        self.url = dts.BASE + dts.BOARD

    def test_read_timeout_then_busy_server_then_cache_hit(self):
        stalled = io.BytesIO()
        stalled.read = Mock(side_effect=TimeoutError())
        data = b'#include "sm8550.dtsi"\n'
        self.urlopen.side_effect = [stalled, HTTPError(self.url, 503, 'busy', {}, None), io.BytesIO(data)]
        result = dts.fetch(dts.BOARD)
        self.assertTrue(stalled.closed)
        self.assertEqual(self.sleep.call_args_list, [call(1), call(2)])
        self.assertEqual(self.path.read_bytes(), data)
        self.assertEqual(result, (dts.BOARD, hashlib.sha256(data).hexdigest(),
                                  {str(Path(dts.BOARD).with_name('sm8550.dtsi'))}))
        self.assertEqual(dts.fetch(dts.BOARD), result)
        self.assertEqual(self.urlopen.call_args_list, [call(self.url, timeout=30)] * 3)

    def test_exhausted_retries_leave_no_cache_entry(self):
        self.urlopen.side_effect = [URLError(TimeoutError()), ConnectionResetError(),
                                    http.client.IncompleteRead(b'partial')]
        with self.assertRaises(http.client.IncompleteRead) as failure:
            dts.fetch(dts.BOARD)
        self.assertIn(dts.BOARD, failure.exception.__notes__[0])
        self.assertEqual(self.sleep.call_args_list, [call(1), call(2)])
        self.assertFalse(self.path.exists())

    def test_missing_source_fails_immediately(self):
        self.urlopen.side_effect = HTTPError(self.url, 404, 'missing', {}, None)
        with self.assertRaises(HTTPError) as failure:
            dts.fetch(dts.BOARD)
        self.assertEqual(failure.exception.code, 404)
        self.assertIn(dts.BOARD, failure.exception.__notes__[0])
        self.urlopen.assert_called_once()
        self.sleep.assert_not_called()
        self.assertFalse(self.path.exists())


if __name__ == '__main__':
    unittest.main()
