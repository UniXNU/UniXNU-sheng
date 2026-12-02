#!/usr/bin/env python3
"""Build a complete arm64 macOS fingerprint App/PAM installation bundle; never deploy."""
from pathlib import Path
import hashlib,plistlib,shutil,subprocess,sys
root=Path(__file__).resolve().parents[1]
if len(sys.argv)!=2:raise SystemExit('usage: build-fingerprint-app.py OUTPUT')
out=Path(sys.argv[1]).resolve();out.mkdir(parents=True,exist_ok=True)
source=root/'scripts/fp';app=out/'Xiaomi Fingerprint.app'
if app.exists():shutil.rmtree(app)
mac=app/'Contents/MacOS';mac.mkdir(parents=True)
def run(*args):subprocess.run(list(map(str,args)),check=True)
run('xcrun','swiftc','-O','-target','arm64-apple-macos13.0','-framework','AppKit',source/'XiaomiFingerprint.swift','-o',mac/'XiaomiFingerprint')
run('xcrun','swiftc','-O','-target','arm64-apple-macos13.0',source/'FingerprintManager.swift','-o',out/'sheng-fp-manager')
flags=['-Wall','-Wextra','-Werror','-O2','-arch','arm64','-mmacosx-version-min=13.0','-I'+str(root/'package')]
run('xcrun','clang',*flags,root/'scripts/sheng-fp-cli.c','-o',out/'sheng-fp-cli')
run('xcrun','clang',*flags,'-bundle',source/'pam_sheng_fp.c','-lpam','-o',out/'pam_sheng_fp.so')
(app/'Contents/Info.plist').write_bytes(plistlib.dumps({'CFBundleIdentifier':'org.unixnu.sheng.fingerprint','CFBundleName':'Xiaomi Fingerprint','CFBundleDisplayName':'Xiaomi Fingerprint','CFBundleExecutable':'XiaomiFingerprint','CFBundlePackageType':'APPL','CFBundleVersion':'1','CFBundleShortVersionString':'0.1','LSMinimumSystemVersion':'13.0','NSHighResolutionCapable':True}))
shutil.copy2(source/'README.md',out/'README.md')
for name in ['install.sh','uninstall.sh']:
 shutil.copy2(source/name,out/name);(out/name).chmod(0o755)
for name in ['sheng-fp-cli','sheng-fp-manager','pam_sheng_fp.so','Xiaomi Fingerprint.app']:
 run('codesign','--force','--sign','-','--identifier','org.unixnu.sheng.fp.'+('app' if name.endswith('.app') else name.replace('.','-')),out/name)
 run('codesign','--verify','--strict',out/name)
files=sorted(p for p in out.rglob('*') if p.is_file() and p.name!='SHA256SUMS')
(out/'SHA256SUMS').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+str(p.relative_to(out))+'\n' for p in files))
print(out)
