/* Non-macOS kernel-link stubs for optional macOS-only hooks on arm64e static links. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef XNU_TARGET_OS_OSX
#define XNU_TARGET_OS_OSX 0
#endif

#if !XNU_TARGET_OS_OSX

int iokit_physical_descriptor_close_notify(void *md, void (*handler)(void *), void *ctx);
bool ml_static_mfree_prepare(uintptr_t vaddr, size_t size);
bool sheng_devauth_ready(void);
bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],
                          void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]),
                          void *ctx);
int sheng_devauth_rpmb_registered(void);
int sheng_devauth_handle_rpmb_request(void);
int sheng_devauth_map_rpmb_region(uint32_t memObj, uint64_t *paOut, uint64_t *lenOut, uint32_t *mapObjOut);

int iokit_physical_descriptor_close_notify(void *md, void (*handler)(void *), void *ctx) {
    (void)md;
    (void)handler;
    (void)ctx;
    return 46; /* KERN_NOT_SUPPORTED */
}

bool ml_static_mfree_prepare(uintptr_t vaddr, size_t size) {
    (void)vaddr;
    (void)size;
    return false;
}

bool sheng_devauth_ready(void) {
    return false;
}

bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],
                          void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]),
                          void *ctx) {
    (void)gen;
    (void)uid;
    (void)challenge;
    (void)done;
    (void)ctx;
    return false;
}

int sheng_devauth_rpmb_registered(void) {
    return 0;
}

int sheng_devauth_handle_rpmb_request(void) {
    return -1;
}

int sheng_devauth_map_rpmb_region(uint32_t memObj, uint64_t *paOut, uint64_t *lenOut, uint32_t *mapObjOut) {
    (void)memObj;
    (void)paOut;
    (void)lenOut;
    (void)mapObjOut;
    return -1;
}

#endif
