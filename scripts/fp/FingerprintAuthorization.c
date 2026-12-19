/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Dual-mode screensaver & admin AuthorizationPlugin:
 * - Unprivileged UI mechanisms ("unlock-ui", "admin-ui") run SFAuthorizationPluginView in SecurityAgent.
 * - Privileged mechanisms ("unlock", "admin") run as root in authorizationhost and allow ONLY after
 *   atomically consuming a root-minted single-use short-TTL ticket and verifying console/owner/lock state. */
#include <Security/AuthorizationPlugin.h>
#include <Security/AuthorizationTags.h>
#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <sys/stat.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "FingerprintPolicy.h"
#include "FingerprintUnlockPolicy.h"
#include "FingerprintTicket.h"
#include "FingerprintAuthView.h"

typedef struct { const AuthorizationCallbacks *cb; } Plugin;

typedef enum {
    MechUnlockPriv = 1,
    MechAdminPriv  = 2,
    MechUnlockUI   = 3,
    MechAdminUI    = 4
} MechKind;

typedef struct {
    Plugin *plugin;
    AuthorizationEngineRef engine;
    MechKind kind;
    void *ui_handle;
} Mechanism;

static int locked(void) {
    io_registry_entry_t root = IORegistryEntryFromPath(kIOMainPortDefault, "IOService:/");
    if (!root) return 0;
    CFTypeRef value = IORegistryEntryCreateCFProperty(root, CFSTR("IOConsoleLocked"), kCFAllocatorDefault, 0);
    IOObjectRelease(root);
    int result = value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(value);
    if (value) CFRelease(value);
    return result;
}

static int verify_privileged(Mechanism *m) {
    uid_t owner = 0;
    struct stat console, db;
    const int is_admin = (m->kind == MechAdminPriv);
    const char *mode = is_admin ? "admin" : "unlock";
    const char *escape_path = is_admin ? "/var/db/sheng-fp/admin_disabled" : "/var/db/sheng-fp/lockscreen_disabled";

    if (geteuid() != 0 || fp_owner_uid(&owner) || stat("/dev/console", &console)) return 0;

    const int is_locked = locked();
    const int disabled = (lstat(escape_path, &db) == 0);
    const int allowed = is_admin
        ? sheng_fp_admin_allowed(geteuid(), owner, console.st_uid, is_locked, disabled)
        : sheng_fp_unlock_allowed(geteuid(), owner, console.st_uid, is_locked, disabled);
    if (!allowed) return 0;

    if (lstat("/var/db/sheng-fp/db.bin", &db) != 0 || !sheng_fp_db_enrolled(&db)) return 0;

    const AuthorizationValue *name = NULL;
    AuthorizationContextFlags flags = 0;
    if (m->plugin->cb->GetContextValue &&
        m->plugin->cb->GetContextValue(m->engine, kAuthorizationEnvironmentUsername, &flags, &name) == errAuthorizationSuccess &&
        name && name->length) {
        if (!name->data || name->length > 256) return 0;
        char text[257];
        memcpy(text, name->data, name->length);
        text[name->length] = 0;
        if (strnlen(text, name->length) < name->length - 1) return 0;
        struct passwd *pw = getpwnam(text);
        if (!pw || pw->pw_uid != owner) return 0;
    }

    const AuthorizationValue *ticket = NULL;
    AuthorizationContextFlags tflags = 0;
    if (!m->plugin->cb->GetContextValue ||
        m->plugin->cb->GetContextValue(m->engine, SHENG_FP_TICKET_CTX_KEY, &tflags, &ticket) != errAuthorizationSuccess ||
        !ticket || !ticket->data || ticket->length != SHENG_FP_TICKET_HEX_LEN) {
        return 0;
    }

    if (!sheng_fp_ticket_consume((const char *)ticket->data, ticket->length, mode, owner)) {
        return 0;
    }

    /* Final re-check after ticket consumption. */
    if (stat("/dev/console", &console) != 0 || console.st_uid != owner) return 0;
    const int final_locked = locked();
    if (is_admin ? final_locked : !final_locked) return 0;
    return 1;
}

static OSStatus destroy_plugin(AuthorizationPluginRef p) {
    free(p);
    return errAuthorizationSuccess;
}

static OSStatus create(AuthorizationPluginRef p, AuthorizationEngineRef e,
                       AuthorizationMechanismId id, AuthorizationMechanismRef *out) {
    if (!p || !id || !out) return errAuthorizationInternal;
    MechKind kind;
    if (strcmp(id, "unlock") == 0) kind = MechUnlockPriv;
    else if (strcmp(id, "admin") == 0) kind = MechAdminPriv;
    else if (strcmp(id, "unlock-ui") == 0) kind = MechUnlockUI;
    else if (strcmp(id, "admin-ui") == 0) kind = MechAdminUI;
    else return errAuthorizationInternal;

    Mechanism *m = calloc(1, sizeof(*m));
    if (!m) return errAuthorizationInternal;
    m->plugin = p;
    m->engine = e;
    m->kind = kind;
    if (kind == MechUnlockUI || kind == MechAdminUI) {
        m->ui_handle = sheng_fp_ui_create(m->plugin->cb, e, kind == MechAdminUI ? 1 : 0);
        if (!m->ui_handle) {
            free(m);
            return errAuthorizationInternal;
        }
    }
    *out = m;
    return errAuthorizationSuccess;
}

static OSStatus invoke(AuthorizationMechanismRef ref) {
    Mechanism *m = ref;
    if (!m) return errAuthorizationInternal;
    if (m->kind == MechUnlockUI || m->kind == MechAdminUI) {
        return sheng_fp_ui_invoke(m->ui_handle);
    }
    return m->plugin->cb->SetResult(m->engine, verify_privileged(m) ? kAuthorizationResultAllow : kAuthorizationResultDeny);
}

static OSStatus deactivate(AuthorizationMechanismRef ref) {
    Mechanism *m = ref;
    if (!m) return errAuthorizationInternal;
    if (m->kind == MechUnlockUI || m->kind == MechAdminUI) {
        return sheng_fp_ui_deactivate(m->ui_handle);
    }
    return m->plugin->cb->DidDeactivate(m->engine);
}

static OSStatus destroy_mechanism(AuthorizationMechanismRef ref) {
    Mechanism *m = ref;
    if (m) {
        if (m->ui_handle) sheng_fp_ui_destroy(m->ui_handle);
        free(m);
    }
    return errAuthorizationSuccess;
}

static const AuthorizationPluginInterface interface = {
    kAuthorizationPluginInterfaceVersion,
    destroy_plugin,
    create,
    invoke,
    deactivate,
    destroy_mechanism
};

OSStatus AuthorizationPluginCreate(const AuthorizationCallbacks *cb,
                                   AuthorizationPluginRef *out,
                                   const AuthorizationPluginInterface **api) {
    if (!cb || !out || !api) return errAuthorizationInternal;
    Plugin *p = calloc(1, sizeof(*p));
    if (!p) return errAuthorizationInternal;
    p->cb = cb;
    *out = p;
    *api = &interface;
    return errAuthorizationSuccess;
}
