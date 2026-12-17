#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the tablet's devauth trusted application for the Data addon, under the path package/ShengDevauthProbe.cpp waits for and
loads into the secure world for the keyboard cover's token. The file is the "Auth" entry of proprietary-files.txt, extracted
beforehand by scripts/extract-files.py into .cache/firmware/ (it never enters a repository); this script only checks it against its
SHA-256 and copies it. OUTPUT gets <prefix>/ and report.json."""
import argparse
from pathlib import Path

from stage_firmware import ROOT, stage

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('output', type=Path)
p.add_argument('--source', type=Path, default=ROOT / '.cache/firmware', help='the extracted firmware (default .cache/firmware)')
a = p.parse_args()
stage('Auth', 'package/ShengDevauthProbe.cpp', 'kDevauthFirmware', a.output, a.source, 'devauth firmware')
