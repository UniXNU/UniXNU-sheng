#!/usr/bin/env python3
"""Stage the native supplicant and its launchd job for the existing Data addon.

ios27: the job joins the launchd cache (the runtime merges daemons/). macos27: the job is a plist of /Library/LaunchDaemons
(daemons_prefix in the report), which launchd loads itself, and the supplicant runs from /private/var/ngpu/bin."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
parser.add_argument("target", choices=("ios27", "macos27"))
parser.add_argument("--firmware", type=Path, default=root / ".cache/firmware/wcn7850")
parser.add_argument("--page-size", choices=("4096", "16384"), default=os.environ.get("UNIXNU_PAGE_SIZE", "16384"))
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
(out / "report.json").unlink(missing_ok=True)
component = root / "drivers/Ath12kWifi"
firmware_prefix = re.search(r'^#define SHENG_WIFI_FIRMWARE_PREFIX "([^"]+)"$',
    (root / "package/WifiFirmware.h").read_text(), re.M).group(1)
firmware_source = args.firmware
firmware_identity = json.loads((root / "firmware/wcn7850/manifest.json").read_text())
firmware_manifest = firmware_identity["files"]
if not {'amss.bin', 'm3.bin', 'board-2.bin'} <= firmware_manifest.keys():
    raise SystemExit("missing required WCN7850 firmware inputs")
shutil.rmtree(out / 'firmware', ignore_errors=True)
(out / 'firmware').mkdir()
# Derived BDFs must be reproducible on a clean checkout, not fetched under an upstream filename.
from sheng_wifi_bdf import derive
if firmware_identity.get('bdf_derivation'):
    names = ('board-2.bin', 'board.bin')
    if any(not (firmware_source / n).is_file() or hashlib.sha256((firmware_source / n).read_bytes()).hexdigest() != firmware_manifest[n]['sha256'] for n in names):
        url = (firmware_identity['repository'].rstrip('/') + '/-/raw/' + firmware_identity['revision']
               + '/' + firmware_identity['directory'].strip('/') + '/board-2.bin')
        with urllib.request.urlopen(url, timeout=60) as response:
            upstream_bdf = response.read()
        generated = derive(upstream_bdf)
        for name, data in generated.items():
            expected = firmware_manifest[name]
            if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
                raise SystemExit('Derived WCN7850 BDF differs from manifest: ' + name)
        firmware_source.mkdir(parents=True, exist_ok=True)
        for name, data in generated.items():
            with tempfile.NamedTemporaryFile(dir=firmware_source, delete=False) as cache:
                temporary = Path(cache.name)
                cache.write(data)
            os.replace(temporary, firmware_source / name)
for name, expected in firmware_manifest.items():
    if name not in ('amss.bin', 'amss2.bin', 'm3.bin', 'board-2.bin', 'board.bin'):
        raise SystemExit("unsupported WCN7850 firmware name")
    source = firmware_source / name
    if source.is_file():
        data = source.read_bytes()
    else:
        url = (firmware_identity['repository'].rstrip('/') + '/-/raw/' + firmware_identity['revision']
               + '/' + firmware_identity['directory'].strip('/') + '/' + name)
        with urllib.request.urlopen(url, timeout=60) as response:
            data = response.read()
    if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
        raise SystemExit("WCN7850 firmware differs from manifest: " + name)
    if not source.is_file():
        source.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=source.parent, prefix=name + '.', delete=False) as cache:
            temporary = Path(cache.name)
            cache.write(data)
        try:
            os.replace(temporary, source)
        finally:
            temporary.unlink(missing_ok=True)
    (out / 'firmware' / name).write_bytes(data)
# Unattended testing only: UNIXNU_WIFI_JOIN names a local file (network name on the first line, key on the second) that goes to the
# firmware directory as join.txt; with the kernel argument wifi-aj=1 the board joins that network by itself (WifiNet.cpp autoJoin).
# Never set for a release: the file holds a network key.
join = os.environ.get("UNIXNU_WIFI_JOIN")
if join:
    (out / 'firmware' / 'join.txt').write_bytes(Path(join).read_bytes())
macos = args.target == "macos27"
supplicant_target = "macos" if macos else "ios"
subprocess.run([sys.executable, component / "tools/build-supplicant.py", "--target", supplicant_target], check=True)
for name in ("bin", "etc/wifi", "daemons"):
    (out / name).mkdir(parents=True, exist_ok=True)
binary = out / "bin/unixnu-wpa_supplicant"
shutil.copy2(component / f"out/wpa-{supplicant_target}/bin/wpa_supplicant", binary)
binary.chmod(0o755)
entitlements = out / "entitlements.plist"
# iOS puts a daemon without this entitlement in a container; macOS has no containers for root daemons.
entitlements.write_bytes(plistlib.dumps({} if macos else {"com.apple.private.security.no-container": True}))
subprocess.run(["codesign", "--force", "--sign", "-", "--pagesize", args.page_size, "--identifier",
    "org.unixnu.wifi.supplicant", "--entitlements", entitlements, binary], check=True)
subprocess.run(["codesign", "--verify", "--strict", binary], check=True)
detail = subprocess.run(["codesign", "--display", "--verbose=4", binary], check=True,
                        capture_output=True, text=True).stderr
match = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
if not match: raise SystemExit("signed supplicant has no CDHash")
(out / "etc/wifi/wpa_supplicant.conf").write_text("# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n")
job = {"Label": "org.unixnu.wifi.supplicant", "ProgramArguments": [
    "/private/var/ngpu/bin/unixnu-wpa_supplicant" if macos else "/usr/libexec/unixnu-wpa_supplicant", "-Dsheng", "-ien0",
    "-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf", "-q", "-s"],
    "RunAtLoad": True, "KeepAlive": True, "ThrottleInterval": 3, "UserName": "root",
    "Umask": 0o77, "ProcessType": "Interactive"}
# -s: warnings and errors go to syslog, so logd keeps them in its bounded store; no log file grows on Data.
(out / "daemons/org.unixnu.wifi.supplicant.plist").write_bytes(plistlib.dumps(job))
files = [path for name in ("bin", "etc/wifi", "daemons", "firmware") for path in sorted((out / name).rglob("*")) if path.is_file()]
(out / "report.json").write_text(json.dumps({"built": True, "target": args.target,
    "cdhash": match[1], "hardware_verified": False, "firmware_prefix": firmware_prefix,
    "daemons_prefix": "Library/LaunchDaemons" if macos else "daemons",
    "files": {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files},
    "supplicant": json.loads((component / f"out/wpa-{supplicant_target}/report.json").read_text())}, indent=2) + "\n")
print(f"staged signed native Wi-Fi service: {out}; CDHash {match[1]}")
