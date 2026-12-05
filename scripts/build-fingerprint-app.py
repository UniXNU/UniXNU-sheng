#!/usr/bin/env python3
"""Build a complete arm64 macOS fingerprint App/PAM installation bundle; never deploy."""
from pathlib import Path
import hashlib,plistlib,shutil,subprocess,sys,tempfile
root=Path(__file__).resolve().parents[1]
if len(sys.argv)!=2:raise SystemExit('usage: build-fingerprint-app.py OUTPUT')
out=Path(sys.argv[1]).resolve();out.mkdir(parents=True,exist_ok=True)
source=root/'scripts/fp';app=out/'Xiaomi Fingerprint.app'
# Remove retired plugin outputs when an official incremental runtime reuses work.
if (out/'ShengFingerprint.bundle').exists():shutil.rmtree(out/'ShengFingerprint.bundle')
if app.exists():shutil.rmtree(app)
mac=app/'Contents/MacOS';mac.mkdir(parents=True)
res=app/'Contents/Resources';res.mkdir(parents=True)
def run(*args):subprocess.run(list(map(str,args)),check=True)
app_source=out/'app-source';app_source.mkdir(exist_ok=True);shutil.copy2(source/'XiaomiFingerprint.swift',app_source/'main.swift')
run('xcrun','swiftc','-O','-target','arm64-apple-macos26.0','-framework','AppKit',source/'FingerprintIPC.swift',app_source/'main.swift','-o',mac/'XiaomiFingerprint');shutil.rmtree(app_source)
flags=['-Wall','-Wextra','-Werror','-O2','-arch','arm64','-mmacosx-version-min=26.0','-I'+str(root/'package')]
reader=out/'fingerprint-reader.o'
run('xcrun','clang',*flags,'-fobjc-arc','-c',source/'FingerprintReader.m','-o',reader)
manager_source=out/'manager-source';manager_source.mkdir(exist_ok=True);shutil.copy2(source/'FingerprintManager.swift',manager_source/'main.swift')
run('xcrun','swiftc','-O','-target','arm64-apple-macos26.0','-import-objc-header',source/'FingerprintReader.h','-framework','CryptoTokenKit','-framework','Security',source/'FingerprintIPC.swift',source/'FingerprintIdentity.swift',manager_source/'main.swift',reader,'-o',out/'sheng-fp-manager');shutil.rmtree(manager_source);reader.unlink()
run('xcrun','clang',*flags,source/'FingerprintToken.c','-framework','Security','-framework','CoreFoundation','-o',out/'sheng-fp-token')
run('xcrun','clang',*flags,root/'scripts/sheng-fp-cli.c','-o',out/'sheng-fp-cli')
run('xcrun','clang',*flags,'-bundle',source/'pam_sheng_fp.c','-lpam','-o',out/'pam_sheng_fp.so')
run('xcrun','clang',*flags,'-framework','CoreFoundation','-framework','CoreGraphics','-framework','IOKit',source/'ShengLockAgent.c','-o',out/'sheng-fp-lock-agent')
run('xcrun','swiftc','-O','-target','arm64-apple-macos26.0',source/'FingerprintLoginPolicy.swift','-o',out/'sheng-fp-login-policy')
token=app/'Contents/PlugIns/ShengFingerprintToken.appex';token_mac=token/'Contents/MacOS';token_mac.mkdir(parents=True)
run('xcrun','clang',*flags,'-fobjc-arc','-framework','Foundation','-framework','CryptoTokenKit','-framework','Security','-Wl,-e,_NSExtensionMain',source/'FingerprintTokenDriver.m',source/'OpenHankoAuthOperation.m','-o',token_mac/'ShengFingerprintToken')
(token/'Contents/Info.plist').write_bytes(plistlib.dumps({
 'CFBundleIdentifier':'org.unixnu.sheng.fingerprint.token','CFBundleName':'ShengFingerprintToken','CFBundleExecutable':'ShengFingerprintToken',
 'CFBundlePackageType':'XPC!','CFBundleVersion':'9','CFBundleShortVersionString':'0.8','LSMinimumSystemVersion':'26.0',
 'NSExtension':{'NSExtensionPointIdentifier':'com.apple.ctk-tokens','NSExtensionAttributes':{
  'com.apple.ctk.aid':['F05348454E4701'],'com.apple.ctk.class-id':'org.unixnu.sheng.fingerprint.token',
  'com.apple.ctk.driver-class':'ShengFingerprintTokenDriver','com.apple.ctk.token-type':'smartcard'}}}))
icns_asset=source/'assets/AppIcon.icns'
if not icns_asset.exists() and (source/'assets/draw-icon.swift').exists():
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path=Path(tmp)
        png=tmp_path/'AppIcon.png'
        iconset=tmp_path/'AppIcon.iconset';iconset.mkdir()
        run('xcrun','swift',source/'assets/draw-icon.swift',png)
        for sz in [16,32,128,256,512]:
            run('sips','-z',str(sz),str(sz),png,'--out',iconset/f'icon_{sz}x{sz}.png')
            run('sips','-z',str(sz*2),str(sz*2),png,'--out',iconset/f'icon_{sz}x{sz}@2x.png')
        run('iconutil','-c','icns',iconset,'-o',res/'AppIcon.icns')
elif icns_asset.exists():
    shutil.copy2(icns_asset,res/'AppIcon.icns')
shutil.copy2(source/'README.md',res/'README.md')
shutil.copytree(source/'third_party/openhanko',res/'ThirdParty/OpenHanko',dirs_exist_ok=True)
(app/'Contents/Info.plist').write_bytes(plistlib.dumps({
    'CFBundleIdentifier':'org.unixnu.sheng.fingerprint',
    'CFBundleName':'Xiaomi Fingerprint',
    'CFBundleDisplayName':'Xiaomi Fingerprint',
    'CFBundleExecutable':'XiaomiFingerprint',
    'CFBundleIconFile':'AppIcon',
    'CFBundlePackageType':'APPL',
    'CFBundleVersion':'9',
    'CFBundleShortVersionString':'0.8',
    'LSMinimumSystemVersion':'26.0',
    'NSHighResolutionCapable':True,
}))
shutil.copy2(source/'README.md',out/'README.md')
shutil.copy2(source/'org.unixnu.sheng-fingerprint.plist',out/'org.unixnu.sheng-fingerprint.plist')
shutil.copy2(source/'org.unixnu.sheng-fingerprint.lock-agent.plist',out/'org.unixnu.sheng-fingerprint.lock-agent.plist')
for name in ['install.sh','uninstall.sh','bootstrap.sh']:
 shutil.copy2(source/name,out/name);(out/name).chmod(0o755)
token_entitlements=out/'token-entitlements.plist'
token_entitlements.write_bytes(plistlib.dumps({'com.apple.security.app-sandbox':True,'com.apple.security.smartcard':True}))
run('codesign','--force','--sign','-','--entitlements',token_entitlements,token)
run('codesign','--verify','--strict',token)
manager_entitlements=out/'reader-entitlements.plist'
manager_entitlements.write_bytes(plistlib.dumps({'com.apple.private.ctk.slot-type':'smartcard'}))
for name in ['sheng-fp-cli','sheng-fp-token','sheng-fp-manager','pam_sheng_fp.so','sheng-fp-lock-agent','sheng-fp-login-policy','Xiaomi Fingerprint.app']:
 identifier='org.unixnu.sheng.fingerprint' if name.endswith('.app') else 'org.unixnu.sheng.fp.'+name.replace('.','-')
 run('codesign','--force','--sign','-','--identifier',identifier,*(['--entitlements',manager_entitlements] if name=='sheng-fp-manager' else []),out/name)
 run('codesign','--verify','--strict',out/name)
files=sorted(p for p in out.rglob('*') if p.is_file() and p.name!='SHA256SUMS')
(out/'SHA256SUMS').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+str(p.relative_to(out))+'\n' for p in files))
print(out)
