#!/usr/bin/env python3
"""Build a complete arm64 macOS fingerprint App/PAM installation bundle; never deploy."""
from pathlib import Path
import hashlib,os,plistlib,shutil,subprocess,sys
root=Path(__file__).resolve().parents[1]
if len(sys.argv)!=2:raise SystemExit('usage: build-fingerprint-app.py OUTPUT')
out=Path(sys.argv[1]).resolve();out.mkdir(parents=True,exist_ok=True)
source=root/'scripts/fp';app=out/'Xiaomi Fingerprint.app'
if app.exists():shutil.rmtree(app)
mac=app/'Contents/MacOS';mac.mkdir(parents=True)
def run(*args):subprocess.run(list(map(str,args)),check=True)
app_source=out/'app-source';app_source.mkdir(exist_ok=True);shutil.copy2(source/'XiaomiFingerprint.swift',app_source/'main.swift')
run('xcrun','swiftc','-swift-version','5','-O','-target','arm64-apple-macos13.0','-framework','AppKit',source/'FingerprintIPC.swift',app_source/'main.swift','-o',mac/'XiaomiFingerprint');shutil.rmtree(app_source)
manager_source=out/'manager-source';manager_source.mkdir(exist_ok=True);shutil.copy2(source/'FingerprintManager.swift',manager_source/'main.swift')
run('xcrun','swiftc','-swift-version','5','-O','-target','arm64-apple-macos13.0',source/'FingerprintIPC.swift',manager_source/'main.swift','-o',out/'sheng-fp-manager');shutil.rmtree(manager_source)
flags=['-Wall','-Wextra','-Werror','-O2','-target','arm64e-apple-macos27.0','-I'+str(root/'package')]
run('xcrun','--sdk','macosx','clang',*flags,root/'scripts/sheng-fp-cli.c','-o',out/'sheng-fp-cli')
run('xcrun','--sdk','macosx','clang',*flags,'-bundle',source/'pam_sheng_fp.c','-lpam','-o',out/'pam_sheng_fp.so')
run('xcrun','swiftc','-swift-version','5','-O','-target','arm64-apple-macos13.0',source/'FingerprintLoginPolicy.swift','-o',out/'sheng-fp-login-policy')
plugin=out/'ShengFingerprint.bundle';plugin_mac=plugin/'Contents/MacOS';plugin_mac.mkdir(parents=True,exist_ok=True)
run('xcrun','--sdk','macosx','clang',*flags,'-bundle','-framework','Security','-framework','IOKit','-framework','CoreFoundation',source/'FingerprintAuthorization.c','-o',plugin_mac/'ShengFingerprint')
(plugin/'Contents/Info.plist').write_bytes(plistlib.dumps({'CFBundleIdentifier':'org.unixnu.sheng.fingerprint.authorization','CFBundleName':'ShengFingerprint','CFBundleExecutable':'ShengFingerprint','CFBundlePackageType':'BNDL','CFBundleVersion':'1'}))
import tempfile
def build_icns(draw_script,dest_icns):
 dest_icns.parent.mkdir(parents=True,exist_ok=True)
 with tempfile.TemporaryDirectory(prefix='sheng-fp-icon-') as tmp:
  t=Path(tmp);png=t/'icon-1024.png';iconset=t/'AppIcon.iconset';iconset.mkdir()
  run('xcrun','swift',draw_script,png)
  for n,px in (('icon_16x16.png',16),('icon_16x16@2x.png',32),('icon_32x32.png',32),('icon_32x32@2x.png',64),('icon_128x128.png',128),('icon_128x128@2x.png',256),('icon_256x256.png',256),('icon_256x256@2x.png',512),('icon_512x512.png',512),('icon_512x512@2x.png',1024)):
   if px==1024:shutil.copy2(png,iconset/n)
   else:run('sips','-z',str(px),str(px),png,'--out',iconset/n)
  run('iconutil','-c','icns',iconset,'-o',dest_icns)
build_icns(source/'draw-icon.swift',app/'Contents/Resources/AppIcon.icns')
(app/'Contents/Info.plist').write_bytes(plistlib.dumps({'CFBundleIdentifier':'org.unixnu.sheng.fingerprint','CFBundleName':'Xiaomi Fingerprint','CFBundleDisplayName':'Xiaomi Fingerprint','CFBundleExecutable':'XiaomiFingerprint','CFBundleIconFile':'AppIcon','CFBundlePackageType':'APPL','CFBundleVersion':'2','CFBundleShortVersionString':'0.2','LSMinimumSystemVersion':'13.0','NSHighResolutionCapable':True}))
shutil.copy2(source/'README.md',out/'README.md')
shutil.copy2(source/'org.unixnu.sheng-fingerprint.plist',out/'org.unixnu.sheng-fingerprint.plist')
for name in ['install.sh','uninstall.sh','bootstrap.sh']:
 shutil.copy2(source/name,out/name);(out/name).chmod(0o755)
pagesize=os.environ.get('UNIXNU_PAGE_SIZE','16384')
if pagesize not in ('4096','16384'):raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')
for name in ['sheng-fp-cli','sheng-fp-manager','pam_sheng_fp.so','sheng-fp-login-policy','ShengFingerprint.bundle','Xiaomi Fingerprint.app']:
 run('codesign','--force','--sign','-','--pagesize',pagesize,'--identifier','org.unixnu.sheng.fp.'+('app' if name.endswith('.app') else name.replace('.','-')),out/name)
 run('codesign','--verify','--strict',out/name)
files=sorted(p for p in out.rglob('*') if p.is_file() and p.name!='SHA256SUMS')
(out/'SHA256SUMS').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+str(p.relative_to(out))+'\n' for p in files))
print(out)
