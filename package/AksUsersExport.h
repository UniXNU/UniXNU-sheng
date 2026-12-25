// SPDX-License-Identifier: BSD-2-Clause-Patent
// kern.unixnu_aks_users (BootDiagExport.c): the keybag passcodes of the macOS users, for scripts/macos-local-user.sh.
// Root only. Reading lists the users. Writing one struct sheng_aks_users_request adds, checks or removes a passcode.
// Host-tested by scripts/check-aks-users-export-host.py.
#ifndef SHENG_AKS_USERS_EXPORT_H
#define SHENG_AKS_USERS_EXPORT_H
#include <stddef.h>
#include <stdint.h>

#define SHENG_AKS_USERS_SHARED UINT32_MAX  // the device passcode, which answers for every user without an own one

enum {
    SHENG_AKS_USERS_MAGIC = 0x55534158,  // "XASU" in memory
    SHENG_AKS_USERS_PASSCODE = 256,
    SHENG_AKS_USERS_MAX = 12,
    SHENG_AKS_USERS_TEXT = 384,
};

struct sheng_aks_users_request {
    uint32_t magic;
    uint32_t op;        // 1 set the passcode of uid, 2 check the one of auth_uid and retire its former one, 3 remove the one of uid
    uint32_t auth_uid;  // whose passcode auth is
    uint32_t uid;
    uint32_t auth_length;
    uint32_t next_length;
    uint8_t auth[SHENG_AKS_USERS_PASSCODE];
    uint8_t next[SHENG_AKS_USERS_PASSCODE];
};
_Static_assert(sizeof(struct sheng_aks_users_request) == 536, "the layout is shared with macos-local-user.sh");

// sysctl reports an errno, so each result of the keystore needs one of its own. EPERM and ENOTSUP are the caller's, before the keystore ran.
static inline int sheng_aks_users_errno(int32_t result) {
    switch ((uint32_t)result) {
    case 0u: return 0;
    case 0xe00002ceu: return EAUTH;      // wrong passcode
    case 0xe007c008u: return EAGAIN;     // too many wrong passcodes, wait
    case 0xe00002d8u: return EBUSY;      // the version 1 keybag is still kept: restart and log in first
    case 0xe00002f0u: return ENOENT;     // no such user, or no passcode at all
    case 0xe00002c2u: return EINVAL;
    case 0xe00002c7u: return ENOTSUP;    // aks-keybag=0
    default: return EIO;
    }
}

static inline int sheng_aks_users_valid(const struct sheng_aks_users_request *r) {
    return r->magic == SHENG_AKS_USERS_MAGIC && r->op >= 1u && r->op <= 3u && r->auth_length >= 1u &&
           r->auth_length <= SHENG_AKS_USERS_PASSCODE && r->next_length <= SHENG_AKS_USERS_PASSCODE &&
           (r->op == 1u) == (r->next_length != 0u);
}

// "v1=<1 while the bag from before the conversion is kept> users=<uid, + after one with an unconfirmed new passcode>,..."
static inline size_t sheng_aks_users_text(const uint32_t *uids, size_t count, uint32_t pending, int keeps_v1, char *out, size_t capacity) {
    size_t n = (size_t)snprintf(out, capacity, "v1=%d users=", keeps_v1 ? 1 : 0);
    if (count > SHENG_AKS_USERS_MAX) count = SHENG_AKS_USERS_MAX;
    for (size_t i = 0; i < count && n < capacity; ++i) {
        const char *comma = i ? "," : "", *mark = (pending >> i) & 1u ? "+" : "";
        n += (size_t)(uids[i] == SHENG_AKS_USERS_SHARED ? snprintf(out + n, capacity - n, "%sshared%s", comma, mark)
                                                        : snprintf(out + n, capacity - n, "%s%u%s", comma, uids[i], mark));
    }
    return n < capacity ? n : capacity - 1u;
}

extern int32_t native_aks_user_passcode_kernel(uint32_t op, uint32_t auth_uid, const uint8_t *auth, size_t auth_length, uint32_t uid,
                                               const uint8_t *next, size_t next_length) __attribute__((weak_import));
extern size_t native_aks_list_passcode_users_kernel(uint32_t *uids, size_t capacity, uint32_t *pending_mask,
                                                    _Bool *keeps_version1) __attribute__((weak_import));

static int unixnu_aks_users SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (!&native_aks_user_passcode_kernel || !&native_aks_list_passcode_users_kernel) return ENOTSUP;
    if (!req->newptr) {
        uint32_t uids[SHENG_AKS_USERS_MAX] = {0}, pending = 0;
        _Bool keeps_v1 = 0;
        char text[SHENG_AKS_USERS_TEXT];
        const size_t count = native_aks_list_passcode_users_kernel(uids, SHENG_AKS_USERS_MAX, &pending, &keeps_v1);
        return SYSCTL_OUT(req, text, sheng_aks_users_text(uids, count, pending, keeps_v1, text, sizeof text) + 1u);
    }
    if (req->newlen != sizeof(struct sheng_aks_users_request)) return EINVAL;
    struct sheng_aks_users_request *request = IOMallocData(sizeof *request);
    if (!request) return ENOMEM;
    int error = SYSCTL_IN(req, request, sizeof *request);
    if (!error) {
        error = !sheng_aks_users_valid(request) ? EINVAL
              : sheng_aks_users_errno(native_aks_user_passcode_kernel(request->op, request->auth_uid, request->auth, request->auth_length,
                                                                      request->uid, request->next, request->next_length));
    }
    memset_s(request, sizeof *request, 0, sizeof *request);
    IOFreeData(request, sizeof *request);
    return error;
}
#endif
