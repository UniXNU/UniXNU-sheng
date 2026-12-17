#!/usr/bin/env python3
"""Stage the sheng VPU firmware for the Data addon, under the path package/VideoProbe.cpp reads at the first session. The file is
the "Video" entry of proprietary-files.txt, extracted beforehand by scripts/extract-files.py into .cache/firmware/ (it never
enters a repository); this script only checks it against its SHA-256 and copies it. OUTPUT gets <prefix>/ and report.json."""
import argparse
from pathlib import Path

from stage_firmware import ROOT, stage

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('output', type=Path)
p.add_argument('--source', type=Path, default=ROOT / '.cache/firmware', help='the extracted firmware (default .cache/firmware)')
a = p.parse_args()
stage('Video', 'package/VideoProbe.cpp', 'kFirmware', a.output, a.source, 'VPU firmware')
