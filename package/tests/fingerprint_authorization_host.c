/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../scripts/fp/FingerprintAuthorization.c"

/* Host stubs for the SecurityAgent UI hooks (real FingerprintAuthView.m is compiled into ShengFingerprint.bundle). */
static int ui_create_count = 0, ui_invoke_count = 0, ui_deactivate_count = 0, ui_destroy_count = 0;
static int ui_last_is_admin = -1;
static int ui_dummy_token = 42;
void *sheng_fp_ui_create(const AuthorizationCallbacks *cb, AuthorizationEngineRef engine, int is_admin) {
    (void)cb; (void)engine;
    ui_create_count++;
    ui_last_is_admin = is_admin;
    return &ui_dummy_token;
}
OSStatus sheng_fp_ui_invoke(void *handle) {
    assert(handle == &ui_dummy_token);
    ui_invoke_count++;
    return errAuthorizationSuccess;
}
OSStatus sheng_fp_ui_deactivate(void *handle) {
    assert(handle == &ui_dummy_token);
    ui_deactivate_count++;
    return errAuthorizationSuccess;
}
void sheng_fp_ui_destroy(void *handle) {
    assert(handle == &ui_dummy_token);
    ui_destroy_count++;
}

static AuthorizationResult result = kAuthorizationResultAllow;
static OSStatus set_result(AuthorizationEngineRef engine, AuthorizationResult value) {
    (void)engine; result = value; return errAuthorizationSuccess;
}
static OSStatus did_deactivate(AuthorizationEngineRef engine) {
    (void)engine; return errAuthorizationSuccess;
}

static void write_ticket_file(const char *path, const char *body, mode_t mode) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, mode);
    assert(fd >= 0);
    assert(write(fd, body, strlen(body)) == (ssize_t)strlen(body));
    assert(fchmod(fd, mode) == 0);
    close(fd);
}

static void test_tickets(void) {
    const uid_t uid = geteuid();
    assert(uid != 0);

    const char *good_nonce = "0123456789abcdef0123456789abcdef";
    assert(sheng_fp_ticket_nonce_valid(good_nonce, 32));
    assert(!sheng_fp_ticket_nonce_valid(good_nonce, 31));
    assert(!sheng_fp_ticket_nonce_valid("0123456789ABCDEF0123456789abcdef", 32));
    assert(!sheng_fp_ticket_nonce_valid("../23456789abcdef0123456789abcde", 32));
    assert(!sheng_fp_ticket_nonce_valid(NULL, 32));

    char tmpl[] = "/tmp/sheng-fp-ticket-test.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);
    assert(chmod(dir, 0700) == 0);

    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ticket", dir, good_nonce);

    /* 1. Valid unlock ticket consumed once, then replay fails and file is unlinked. */
    write_ticket_file(path, "mode=unlock\nowner=501\nexpires_mono_ms=20000\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 1);
    struct stat st;
    assert(lstat(path, &st) != 0); /* unlinked */
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15001) == 0);

    /* 2. Valid admin ticket consumed once; unlock mode rejected and ticket burned. */
    write_ticket_file(path, "mode=admin\nowner=501\nexpires_mono_ms=20000\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);
    assert(lstat(path, &st) != 0); /* burned on mismatch */

    write_ticket_file(path, "mode=admin\nowner=501\nexpires_mono_ms=20000\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "admin", 501, 20000) == 1);

    /* 3. Owner mismatch, expired TTL, absurd future TTL, extra trailing garbage all rejected. */
    write_ticket_file(path, "mode=admin\nowner=502\nexpires_mono_ms=20000\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "admin", 501, 15000) == 0);

    write_ticket_file(path, "mode=unlock\nowner=501\nexpires_mono_ms=14999\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);

    write_ticket_file(path, "mode=unlock\nowner=501\nexpires_mono_ms=999999\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);

    write_ticket_file(path, "mode=unlock\nowner=501\nexpires_mono_ms=20000\nextra=1\n", 0600);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);

    /* 4. Loose permissions (0644) and symlinks rejected without unlinking unsafe paths. */
    write_ticket_file(path, "mode=unlock\nowner=501\nexpires_mono_ms=20000\n", 0644);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);
    assert(lstat(path, &st) == 0);
    assert(unlink(path) == 0);

    char target[512];
    snprintf(target, sizeof(target), "%s/real.txt", dir);
    write_ticket_file(target, "mode=unlock\nowner=501\nexpires_mono_ms=20000\n", 0600);
    assert(symlink(target, path) == 0);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);
    assert(lstat(path, &st) == 0);
    assert(unlink(path) == 0 && unlink(target) == 0);

    /* 5. Unsafe directory permissions (0755) rejected. */
    write_ticket_file(path, "mode=unlock\nowner=501\nexpires_mono_ms=20000\n", 0600);
    assert(chmod(dir, 0755) == 0);
    assert(sheng_fp_ticket_consume_at(dir, uid, good_nonce, 32, "unlock", 501, 15000) == 0);
    assert(chmod(dir, 0700) == 0);
    assert(unlink(path) == 0 && rmdir(dir) == 0);
}

int main(void) {
    /* Screensaver unlock policy */
    assert(sheng_fp_unlock_allowed(0, 501, 501, 1, 0));
    assert(!sheng_fp_unlock_allowed(501, 501, 501, 1, 0));
    assert(!sheng_fp_unlock_allowed(0, 501, 502, 1, 0));
    assert(!sheng_fp_unlock_allowed(0, 501, 501, 0, 0));
    assert(!sheng_fp_unlock_allowed(0, 501, 501, 1, 1));
    assert(!sheng_fp_unlock_allowed(0, 0, 0, 1, 0));
    assert(!sheng_fp_unlock_allowed(0, 65534, 65534, 1, 0));

    /* Admin dialog policy (must be unlocked and matching console owner) */
    assert(sheng_fp_admin_allowed(0, 501, 501, 0, 0));
    assert(!sheng_fp_admin_allowed(0, 501, 501, 1, 0));
    assert(!sheng_fp_admin_allowed(501, 501, 501, 0, 0));
    assert(!sheng_fp_admin_allowed(0, 501, 502, 0, 0));
    assert(!sheng_fp_admin_allowed(0, 501, 501, 0, 1));
    assert(!sheng_fp_admin_allowed(0, 0, 0, 0, 0));
    assert(!sheng_fp_admin_allowed(0, 65534, 65534, 0, 0));

    /* DB enrollment metadata */
    struct stat db = {0};
    db.st_mode = S_IFREG | 0600; db.st_uid = 0; db.st_nlink = 1; db.st_size = 1024;
    assert(sheng_fp_db_enrolled(&db));
    assert(!sheng_fp_db_enrolled(NULL));
    db.st_size = 0; assert(!sheng_fp_db_enrolled(&db)); db.st_size = 1024;
    db.st_mode = S_IFREG | 0644; assert(!sheng_fp_db_enrolled(&db)); db.st_mode = S_IFREG | 0600;
    db.st_mode = S_IFLNK | 0600; assert(!sheng_fp_db_enrolled(&db)); db.st_mode = S_IFREG | 0600;
    db.st_uid = 501; assert(!sheng_fp_db_enrolled(&db)); db.st_uid = 0;
    db.st_nlink = 2; assert(!sheng_fp_db_enrolled(&db));

    /* Single-use cryptographic tickets */
    test_tickets();

    /* Actual AuthorizationPlugin interface: all 4 mechanisms + rejection */
    assert(geteuid() != 0);
    AuthorizationCallbacks cb = {0};
    cb.SetResult = set_result;
    cb.DidDeactivate = did_deactivate;
    AuthorizationPluginRef plugin = NULL;
    const AuthorizationPluginInterface *api = NULL;
    int token = 0;
    AuthorizationEngineRef engine = (AuthorizationEngineRef)&token;
    assert(!AuthorizationPluginCreate(&cb, &plugin, &api));

    AuthorizationMechanismRef mechanism = NULL;
    assert(api->MechanismCreate(plugin, engine, "other", &mechanism) == errAuthorizationInternal);

    /* Privileged unlock & admin deny when non-root / missing ticket */
    const char *priv_mechs[] = {"unlock", "admin"};
    for (unsigned i = 0; i < 2; ++i) {
        result = kAuthorizationResultAllow;
        assert(!api->MechanismCreate(plugin, engine, priv_mechs[i], &mechanism));
        assert(!api->MechanismInvoke(mechanism));
        assert(result == kAuthorizationResultDeny);
        assert(!api->MechanismDeactivate(mechanism));
        assert(!api->MechanismDestroy(mechanism));
    }

    /* UI unlock-ui & admin-ui delegate cleanly to SFAuthorizationPluginView hooks */
    assert(!api->MechanismCreate(plugin, engine, "unlock-ui", &mechanism));
    assert(ui_create_count == 1 && ui_last_is_admin == 0);
    assert(!api->MechanismInvoke(mechanism));
    assert(ui_invoke_count == 1);
    assert(!api->MechanismDeactivate(mechanism));
    assert(ui_deactivate_count == 1);
    assert(!api->MechanismDestroy(mechanism));
    assert(ui_destroy_count == 1);

    assert(!api->MechanismCreate(plugin, engine, "admin-ui", &mechanism));
    assert(ui_create_count == 2 && ui_last_is_admin == 1);
    assert(!api->MechanismInvoke(mechanism));
    assert(ui_invoke_count == 2);
    assert(!api->MechanismDeactivate(mechanism));
    assert(ui_deactivate_count == 2);
    assert(!api->MechanismDestroy(mechanism));
    assert(ui_destroy_count == 2);

    assert(!api->PluginDestroy(plugin));
    puts("PASS authorization plugin + single-use tickets: unlock/admin policies, ticket replay/expiry/symlink guards, 4 mechanisms verified");
    return 0;
}
