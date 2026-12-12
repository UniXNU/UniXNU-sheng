#!/usr/bin/env python3
"""Guard the macOS-only pager close hook for iPadOS builds.

Adreno740's NativeAdrenoPublish.cpp weak-imports iokit_physical_descriptor_close_notify,
which only exists in the macOS gpupool-device-pager-close.patch. iPadOS has no such
symbol, so the weak_import link fails on arm64e. Guard the hook behind XNU_TARGET_OS_OSX
and fall back to the untracked path (gpu-pool=2 or no view tracking), preserving the
macOS behavior.
"""
from pathlib import Path
import sys

root = Path(sys.argv[1])
path = root / 'NativeAdrenoPublish.cpp' if (root / 'NativeAdrenoPublish.cpp').is_file() else root / 'drivers/Adreno740/NativeAdrenoPublish.cpp'
if not path.is_file():
    raise SystemExit(f'{path} not found')
t = path.read_text()
old_decl = 'extern "C" kern_return_t iokit_physical_descriptor_close_notify(IOMemoryDescriptor *,void (*)(void *),void *) __attribute__((weak_import));'
new_decl = '#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX\n' + old_decl + '\n#endif'
assert t.count(old_decl) == 1, 'declaration not unique'
t = t.replace(old_decl, new_decl)

old_hook = '''        const bool hook=&iokit_physical_descriptor_close_notify!=nullptr;
        native_adreno_pool_views[4]=hook?1:0;
        view->tracked_=hook && iokit_physical_descriptor_close_notify(view,NativeAdrenoPoolViewClosed,grant)==KERN_SUCCESS;'''
new_hook = '''#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        const bool hook=&iokit_physical_descriptor_close_notify!=nullptr;
        native_adreno_pool_views[4]=hook?1:0;
        view->tracked_=hook && iokit_physical_descriptor_close_notify(view,NativeAdrenoPoolViewClosed,grant)==KERN_SUCCESS;
#else
        view->tracked_=false;
#endif'''
assert t.count(old_hook) == 1, 'hook block not unique'
t = t.replace(old_hook, new_hook)
path.write_text(t)
print('Adreno740 pager close hook guarded for iPadOS')
