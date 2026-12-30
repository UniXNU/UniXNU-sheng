/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengChargeAuth.h"
#include <string.h>

enum {Owner = 32778, Get = 0x50, Set = 0x51, VerifyDigest = 1, Authentic = 3};
typedef struct {
    uint8_t slave_authentic, pd_verified, fastchg_mode, vdm_state;
    uint8_t vdm_base, vdm_digest, verified, compensation, reverse, adapter_id, adapter_svid, pdo2;
    uint8_t diag[ChargeDiagnosticCount];
} ChargeFwProps;
static const ChargeFwProps kChargeFwProps[ShengChargeFwCount] = {
    [ShengChargeFwOs4024] = {
        .slave_authentic = 0xa5, .pd_verified = 0x18, .fastchg_mode = 0x2b, .vdm_state = 0x1a,
        .vdm_base = 0x0c, .vdm_digest = 0x11, .verified = 0x12, .compensation = 0x13,
        .reverse = 0x14, .adapter_id = 0x16, .adapter_svid = 0x17, .pdo2 = 0x19,
        .diag = {0x17, 0x19, 0x16, 0x32, 0x33, 0x2b, 0x31, 0xe7, 0x1b, 0x1c, 0x1d, 0x1e, 0x20, 0x23, 0x8f, 0x0d, 0x0e, 0x0f},
    },
    [ShengChargeFwOs4040] = {
        /* OS4.0.4.0.XNXCNXM: only SlaveAuthentic shifts +1 (0xa5 -> 0xa6); PD/VDM/diag IDs remain OS4.0.24. */
        .slave_authentic = 0xa6, .pd_verified = 0x18, .fastchg_mode = 0x2b, .vdm_state = 0x1a,
        .vdm_base = 0x0c, .vdm_digest = 0x11, .verified = 0x12, .compensation = 0x13,
        .reverse = 0x14, .adapter_id = 0x16, .adapter_svid = 0x17, .pdo2 = 0x19,
        .diag = {0x17, 0x19, 0x16, 0x32, 0x33, 0x2b, 0x31, 0xe7, 0x1b, 0x1c, 0x1d, 0x1e, 0x20, 0x23, 0x8f, 0x0d, 0x0e, 0x0f},
    },
    [ShengChargeFwOs1] = {
        /* OS1.0.1.0 (PR #198 verified): shifted VDM/PD/FG2 board property table. */
        .slave_authentic = 0x9d, .pd_verified = 0x14, .fastchg_mode = 0x27, .vdm_state = 0x16,
        .vdm_base = 0x08, .vdm_digest = 0x0d, .verified = 0x0e, .compensation = 0x0f,
        .reverse = 0x10, .adapter_id = 0x12, .adapter_svid = 0x13, .pdo2 = 0x15,
        .diag = {0x13, 0x15, 0x12, 0x2c, 0x2d, 0x27, 0x2b, 0xe7, 0x17, 0x18, 0x19, 0x1a, 0x1c, 0x1f, 0x8b, 0x09, 0x0a, 0x0b},
    },
};
static const ChargeFwProps *fw_props(const ShengChargeAuth *a) {
    return &kChargeFwProps[a->fw_variant < ShengChargeFwCount ? a->fw_variant : ShengChargeFwOs4024];
}
enum {
    FgRetryMs = 200,
    FgSettleMs = 1400,
    FgPostSettleMs = 500,
    Fg1LateRetryDelayMs = 15000,
    HostRoleTimeoutMs = 3000,
    HostRoleSettleMs = 200,
    Pdo2SvidRetryMs = 500,
    Pdo2ReprobeBaseMs = 15000,
    Pdo2MaxReprobes = 3,
    VdmPollIntervalMs = 20,
    VdmStateTimeoutMs = 2000,
    VdmReadDigestDelayMs = 500,
    AdapterIdRetryMs = 100,
    AdapterIdMaxTries = 15,
    MippsMaxAttempts = 3,
    MippsRetryMs = 1000
};
/* Public protocol constants from xiaomi-mipps-auth / SharkyWoA qcom_battmgr_mipps.c. */
static const char *const gauge_keys[] = {
    "45f0f5a023b09a7437d9b85a6ea2033539321d5437b9543f3f2292e0c966d675",
    "02b3a85ea4c1a6db6fbd1fd5767c1a42314f37ba7c9460c9ed79a12bb2b5d99c"
};
static const char *const session_seeds[] = {
    "d6e9770506c7f5f4df7a40008c7467b8", "09604eb9ad37e17bd6b2a4f2a3515984",
    "f6295ce3bde8678c9ffeab616098aba0", "ae0c8ee9b05ba233799badcb9fa22b41",
    "56b7470c9d6f22ca003e40326fa77eb5", "6019b457cd77fd5fedffdc3d0ed06106",
    "09e47c32760fb2facfc5843df0716465", "a601934c1403bfd955ebd77f509ba17f",
    "3e02b44e19dc24f438e62f026ade4aa7", "343d6b41b900beb4c8bf0e8fa7df8c13"
};
static const char *const adapter_keys[] = {
    "5c4d4179da1501ed11747492e26083d96b8fbc73c82e7bdf5d3255c2a036a1dc",
    "4554ea907fc3250d2078bd6277d6cf0cb823e62258d087378af29c466b101026",
    "83d30625cb0f7ce6d49649ff4cfcf9cebe62469b57e31ba62d01de2810ff621a",
    "a1447305166b4a786df5ddd707a8360a7328ced7038487607fa21128a15d1864",
    "e4fb00afd15186af1a44502005d3d1b0b1e9d1a636a51c26349422e7dbadc273",
    "46b8cae9a46a3254ee551282cf07b7bb6b2ef12bf615463c239bb63b984e42a9",
    "eaf45b6ff3ccce769e82bd0b007b69c406a66b98f427a2bbe455d1ffcb1ecdcc",
    "e787db568b7d704d29cc50a2bb1e971f6f1fd7fe9604deb4d4a1a7a72c63ff42",
    "b5f704a75d0db54a0b5e731779949b321105adc9d5c0858c50efc9bf92892cf4",
    "df47cc3249833bdefeb4a04a257489fc7500d827b2b66b2689bded7ffe49465e"
};
static uint32_t get32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static unsigned nibble(char c) {return c <= '9' ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);}
static void unhex(uint8_t *out, const char *hex, unsigned count) {
    for (unsigned i = 0; i < count; ++i) out[i] = (uint8_t)(nibble(hex[2*i]) << 4 | nibble(hex[2*i+1]));
}
static int equal(const uint8_t *a, const uint8_t *b, unsigned count) {
    uint8_t difference = 0;
    for (unsigned i = 0; i < count; ++i) difference |= a[i] ^ b[i];
    return difference == 0;
}
static uint32_t request(ShengChargeAuth *a, uint8_t *out, uint32_t opcode, uint32_t property, unsigned bytes) {
    memset(out, 0, SHENG_CHARGE_REQUEST_BYTES);
    put32(out, Owner); put32(out + 4, 1); put32(out + 8, opcode);
    put32(out + (bytes == 24 ? 16 : 12), property);
    a->pending = 1; a->opcode = opcode; a->property = property; a->pending_bytes = bytes;
    if (opcode == Get) a->reads++; else a->writes++;
    return bytes;
}
static uint32_t scalar(ShengChargeAuth *a, uint8_t *out, uint32_t opcode, uint32_t property, uint32_t value) {
    request(a, out, opcode, property, 24); put32(out + 20, value); return 24;
}
/* VDM words are little endian integers whose hex spelling is the wire octets. */
static void vdm_words(uint8_t *out, const uint8_t *bytes) {
    for (unsigned i = 0; i < 16; i += 4)
        for (unsigned j = 0; j < 4; ++j) out[i+j] = bytes[i+3-j];
}
static void diagnostics(ShengChargeAuth *a, int result) {
    a->state = ChargeDiagnostics; a->result = result; a->diagnostic_cursor = 0; a->diagnostic_due = 0;
    memset(a->challenge, 0, sizeof a->challenge);
    memset(a->expected, 0, sizeof a->expected);
}
static void retry_mipps_or_diag(ShengChargeAuth *a, int result, uint64_t now) {
    a->mipps_attempts++;
    if (a->mipps_attempts < MippsMaxAttempts) {
        a->retries++;
        a->tries = 0;
        a->id_tries = 0;
        a->result = 0;
        a->diagnostic_valid &= ~(1u << ChargePdo2);
        a->state = ChargeAdapterCheck;
        a->due_ms = now + MippsRetryMs;
        memset(a->challenge, 0, sizeof a->challenge);
        memset(a->expected, 0, sizeof a->expected);
        return;
    }
    diagnostics(a, result);
}
static void gauge_done(ShengChargeAuth *a, uint64_t now) {
    a->tries = 0;
    if (!a->slave) {
        a->slave = 1;
        a->state = ChargeGaugeCheck;
        a->due_ms = now + FgPostSettleMs;
        return;
    }
    if (a->fg1_failed && !(a->gauge_verified & 1u) && !a->fg1_late_done && !a->fg1_late_due_ms) {
        a->fg1_late_due_ms = now + Fg1LateRetryDelayMs;
    }
    a->state = ChargeCheckPdVerified;
    a->due_ms = now + FgPostSettleMs;
}
static void failure(ShengChargeAuth *a, int result, uint64_t now) {
    a->errors++; a->last_result = result;
    if (a->state >= ChargeGaugeCheck && a->state <= ChargeGaugeMark) {
        if (a->tries < 10) {
            a->retries++; a->state = ChargeGaugeChallenge; a->due_ms = now + FgRetryMs; return;
        }
        /* Match SharkyWoA: record FG failure and continue to FG2 / MiPPS; schedule one late FG1 retry. */
        if (!a->slave) a->fg1_failed = 1;
        gauge_done(a, now);
        return;
    }
    if (a->state == ChargeCheckPdVerified || a->state == ChargeCheckFastchg) {
        a->tries = 0; a->state = ChargeAdapterCheck; a->due_ms = now; return;
    }
    if (a->state == ChargeReverse || (a->state == ChargeVdmState && a->vdm_command == 8)) {
        a->state = ChargeCompensation; a->due_ms = now; return;
    }
    if (a->state == ChargeVdmWrite || a->state == ChargeVdmState ||
        a->state == ChargeVdmDigest || a->state == ChargeAdapterId) {
        retry_mipps_or_diag(a, result, now);
        return;
    }
    diagnostics(a, result);
}
static void vdm_next(ShengChargeAuth *a, uint64_t now) {
    if (a->vdm_command == 8) {a->state = ChargeCompensation; a->due_ms = now;}
    else if (a->vdm_command < 5) {
        a->vdm_command++;
        a->state = ChargeVdmWrite;
        a->due_ms = now + (a->vdm_command == 5 ? VdmReadDigestDelayMs : 5);
    } else {
        /* SharkyWoA: wait 500 ms after VDM5 confirms before reading VDM5 digest (fw_props(a)->vdm_digest). */
        a->state = ChargeVdmDigest;
        a->due_ms = now + VdmReadDigestDelayMs;
    }
}
void sheng_charge_auth_init(ShengChargeAuth *a, const ShengChargeCrypto *crypto) {
    memset(a, 0, sizeof *a);
    if (crypto) {a->crypto = *crypto; a->enabled = crypto->random && crypto->hmac;}
}
void sheng_charge_auth_set_fw_variant(ShengChargeAuth *a, uint8_t variant) {
    if (!a || a->pending) return;
    a->fw_variant = variant < ShengChargeFwCount ? variant : ShengChargeFwOs4024;
}
void sheng_charge_auth_set_fw_writes_allowed(ShengChargeAuth *a, int allowed) {
    if (!a) return;
    a->fw_writes_blocked = allowed ? 0 : 1;
}
void sheng_charge_auth_reconnect(ShengChargeAuth *a, uint64_t now) {
    const ShengChargeCrypto crypto = a->crypto;
    const uint8_t fw_variant = a->fw_variant;
    const uint8_t fw_writes_blocked = a->fw_writes_blocked;
    const uint32_t generation = a->generation, pending = a->pending, opcode = a->opcode,
                   property = a->property, bytes = a->pending_bytes;
    sheng_charge_auth_init(a, &crypto);
    a->fw_variant = fw_variant;
    a->fw_writes_blocked = fw_writes_blocked;
    a->generation = generation; a->due_ms = now;
    if (pending) {
        a->pending = a->cancelled = 1;
        a->opcode = opcode; a->property = property; a->pending_bytes = bytes;
    }
}
void sheng_charge_auth_observe(ShengChargeAuth *a, int online, int usb_type, uint64_t now) {
    const int pd = usb_type == 6 || usb_type == 7 || usb_type == 8;
    if (!online || (!pd && a->online)) {
        sheng_charge_auth_reconnect(a, now);
        return;
    }
    if (!a->enabled || a->fw_writes_blocked || !pd) return;
    if (!a->online) {
        a->online = 1; a->generation++; a->state = ChargeGaugeCheck; a->due_ms = now;
    } else if (a->fg1_failed && !(a->gauge_verified & 1u) && !a->fg1_late_done &&
               a->fg1_late_due_ms > now) {
        /* SharkyWoA: allow immediate late FG1 retry upon charger attach. */
        a->fg1_late_due_ms = now;
    } else if (a->state == ChargeDone || a->state == ChargeFailed) {
        a->diagnostic_due = 1;
    }
}
uint32_t sheng_charge_auth_next(ShengChargeAuth *a, uint64_t now, uint8_t out[SHENG_CHARGE_REQUEST_BYTES]) {
    if (!a->online || !a->enabled || a->fw_writes_blocked || a->pending) return 0;
    if ((a->state == ChargeDone || a->state == ChargeFailed) &&
        !a->adapter_verified && a->pdo2_reprobe_due_ms != 0 && now >= a->pdo2_reprobe_due_ms) {
        a->pdo2_reprobe_due_ms = 0;
        a->pdo2_reprobes++;
        a->tries = 0;
        a->diagnostic_valid &= ~(1u << ChargePdo2);
        a->result = 0;
        a->state = ChargeAdapterCheck;
        a->due_ms = now;
    } else if ((a->state == ChargeDone || a->state == ChargeFailed) &&
               a->fg1_failed && !(a->gauge_verified & 1u) && !a->fg1_late_done &&
               a->fg1_late_due_ms != 0 && now >= a->fg1_late_due_ms) {
        a->fg1_late_done = 1;
        a->fg1_failed = 0;
        a->slave = 0;
        a->tries = 0;
        a->state = ChargeGaugeCheck;
        a->due_ms = now;
    }
    if (now < a->due_ms) return 0;
    if ((a->state == ChargeDone || a->state == ChargeFailed) && a->diagnostic_due) diagnostics(a, a->result);
    const ChargeFwProps *p = fw_props(a);
    switch (a->state) {
    case ChargeGaugeCheck:
        return scalar(a, out, Get, a->slave ? p->slave_authentic : Authentic, 0);
    case ChargeGaugeChallenge:
        a->crypto.random(a->challenge, 32); a->tries++;
        request(a, out, Set, VerifyDigest, 52); memcpy(out + 16, a->challenge, 32); out[48] = a->slave; return 52;
    case ChargeGaugeDigest:
        request(a, out, Get, VerifyDigest, 52); out[48] = a->slave; return 52;
    case ChargeGaugeMark:
        return scalar(a, out, Set, a->slave ? p->slave_authentic : Authentic, 1);
    case ChargeCheckPdVerified:
        return scalar(a, out, Get, p->pd_verified, 0);
    case ChargeCheckFastchg:
        return scalar(a, out, Get, p->fastchg_mode, 0);
    case ChargeAdapterCheck:
        return scalar(a, out, Get, a->diagnostic_valid & (1u << ChargePdo2) ? p->adapter_svid : p->pdo2, 0);
    case ChargeHostRole:
        if (a->host_ready > 0) {
            a->tries = 0; a->state = ChargeAdapterCheck; a->due_ms = now + HostRoleSettleMs;
            return 0;
        }
        /* Active DP Alt-Mode guard (-16): abort cleanly without disrupting display output. */
        if (a->host_ready == -16) {
            diagnostics(a, -16);
            return sheng_charge_auth_next(a, now, out);
        }
        /* SharkyWoA: on SET_UOR error or 3000 ms timeout, fall back to probing adapter SVID (fw_props(a)->adapter_svid). */
        if (a->host_ready < 0 || now >= a->deadline_ms) {
            a->tries = 0; a->state = ChargeAdapterCheck; a->due_ms = now;
            return sheng_charge_auth_next(a, now, out);
        }
        a->due_ms = now + 50; return 0;
    case ChargeVdmWrite:
        if (a->vdm_command <= 3) return scalar(a, out, Set, p->vdm_base + a->vdm_command, 0);
        request(a, out, Set, p->vdm_base + a->vdm_command, 32);
        if (a->vdm_command == 4) {
            uint8_t seed[16]; unhex(seed, session_seeds[a->seed_index], 16); vdm_words(out + 16, seed);
        } else {
            a->crypto.random(a->challenge, 16); vdm_words(out + 16, a->challenge);
        }
        return 32;
    case ChargeVdmState:
        return scalar(a, out, Get, p->vdm_state, 0);
    case ChargeVdmDigest:
        return request(a, out, Get, p->vdm_digest, 32);
    case ChargeAdapterId:
        return scalar(a, out, Get, p->adapter_id, 0);
    case ChargeVerified:
        return scalar(a, out, Set, p->verified, a->adapter_verified);
    case ChargeReverse:
        request(a, out, Set, p->reverse, 32); vdm_words(out + 16, a->expected + 16); return 32;
    case ChargeCompensation:
        return scalar(a, out, Set, p->compensation, a->adapter_verified);
    case ChargePdMark:
        return scalar(a, out, Set, p->pd_verified, a->adapter_verified);
    case ChargeDiagnostics:
        if (a->diagnostic_cursor < ChargeDiagnosticCount)
            return scalar(a, out, Get, p->diag[a->diagnostic_cursor], 0);
        a->state = a->result ? ChargeFailed : ChargeDone;
        a->due_ms = now + 30000;
        return 0;
    default:
        return 0;
    }
}
int sheng_charge_auth_receive(ShengChargeAuth *a, const uint8_t *data, uint32_t bytes, uint64_t now) {
    if (!a->pending || bytes < 16 || get32(data) != Owner || get32(data+4) != 1 ||
        get32(data+8) != a->opcode || get32(data+12) != a->property) return 0;
    if (a->cancelled) {a->pending = a->cancelled = 0; return 1;}
    const int scalar_reply = bytes == 24;
    const int32_t result = scalar_reply ? (int32_t)get32(data+20) : 0;
    if ((!scalar_reply && bytes < 16 + (a->pending_bytes == 52 ? 32u : 16u)) ||
        (a->opcode == Get && a->pending_bytes > 24 && scalar_reply && !result)) {
        a->pending = 0; failure(a, -61, now); return 1;
    }
    a->pending = 0; a->last_result = result; a->due_ms = now;
    if (result) {
        if (a->state == ChargeDiagnostics) {
            a->diagnostic_valid &= ~(1u << a->diagnostic_cursor); a->diagnostic_cursor++; a->errors++;
        } else if (a->state == ChargeVdmState && a->vdm_command != 8 && now < a->deadline_ms) {
            a->errors++; a->due_ms = now + VdmPollIntervalMs;
        } else failure(a, result, now);
        return 1;
    }
    const uint32_t value = get32(data + 16);
    if ((a->state == ChargeDone || a->state == ChargeFailed) &&
        !a->adapter_verified && a->pdo2_reprobe_due_ms != 0 && now >= a->pdo2_reprobe_due_ms) {
        a->pdo2_reprobe_due_ms = 0;
        a->pdo2_reprobes++;
        a->tries = 0;
        a->diagnostic_valid &= ~(1u << ChargePdo2);
        a->result = 0;
        a->state = ChargeAdapterCheck;
        a->due_ms = now;
    }
    switch (a->state) {
    case ChargeGaugeCheck:
        if (value == 1) {a->gauge_verified |= 1u << a->slave; gauge_done(a, now);}
        else a->state = ChargeGaugeChallenge;
        break;
    case ChargeGaugeChallenge:
        a->state = ChargeGaugeDigest; a->due_ms = now + FgSettleMs;
        break;
    case ChargeGaugeDigest: {
        uint8_t key[32], digest[32]; int matched = 0;
        for (unsigned i = 0; i < sizeof gauge_keys / sizeof *gauge_keys; ++i) {
            unhex(key, gauge_keys[i], 32); a->crypto.hmac(key, 32, a->challenge, 32, digest);
            matched |= equal(digest, data + 16, 32);
        }
        memset(key, 0, sizeof key); memset(digest, 0, sizeof digest);
        if (matched) a->state = ChargeGaugeMark; else failure(a, -74, now);
        break;
    }
    case ChargeGaugeMark:
        a->gauge_verified |= 1u << a->slave;
        gauge_done(a, now);
        break;
    case ChargeCheckPdVerified:
        if (value == 1) {
            a->state = ChargeCheckFastchg;
        } else {
            a->tries = 0; a->state = ChargeAdapterCheck;
        }
        break;
    case ChargeCheckFastchg:
        if (value == 1) {
            a->adapter_verified = 1;
            diagnostics(a, 0);
        } else {
            a->tries = 0; a->state = ChargeAdapterCheck;
        }
        break;
    case ChargeAdapterCheck:
        if (a->property == fw_props(a)->pdo2) {
            if (!value && a->tries < 5) {
                a->tries++; a->retries++; a->due_ms = now + Pdo2SvidRetryMs;
                break;
            }
            a->diagnostic[ChargePdo2] = (int32_t)value; a->diagnostic_valid |= 1u << ChargePdo2;
            a->tries = 0;
            if (!value) {
                if (!a->adapter_verified && a->pdo2_reprobes < Pdo2MaxReprobes)
                    a->pdo2_reprobe_due_ms = now + ((uint64_t)Pdo2ReprobeBaseMs << a->pdo2_reprobes);
                else
                    a->pdo2_reprobe_due_ms = 0;
                diagnostics(a, 0);
            } else {
                a->pdo2_reprobes = 0;
                a->pdo2_reprobe_due_ms = 0;
                a->state = ChargeHostRole; a->host_ready = 0; a->deadline_ms = now + HostRoleTimeoutMs;
            }
        } else {
            if (!value && a->tries < 5) {
                a->tries++; a->retries++; a->due_ms = now + Pdo2SvidRetryMs;
                break;
            }
            a->diagnostic[ChargeAdapterSvid] = (int32_t)value; a->diagnostic_valid |= 1u << ChargeAdapterSvid;
            a->tries = 0;
            if (value != 0x2717) diagnostics(a, 0);
            else {
                uint8_t seed; a->crypto.random(&seed, 1); a->seed_index = seed % 10;
                a->vdm_command = 1; a->state = ChargeVdmWrite;
            }
        }
        break;
    case ChargeVdmWrite:
        a->state = ChargeVdmState; a->deadline_ms = now + VdmStateTimeoutMs;
        a->due_ms = now;
        break;
    case ChargeVdmState:
        if (value == a->vdm_command) vdm_next(a, now);
        else if (now >= a->deadline_ms) failure(a, -60, now);
        else a->due_ms = now + VdmPollIntervalMs;
        break;
    case ChargeVdmDigest:
        vdm_words(a->expected, data + 16); a->id_tries = 0; a->state = ChargeAdapterId;
        break;
    case ChargeAdapterId: {
        if (!value) {
            a->id_tries++;
            if (a->id_tries < AdapterIdMaxTries) {
                a->retries++; a->due_ms = now + AdapterIdRetryMs;
                break;
            }
            failure(a, -61, now);
            break;
        }
        uint8_t key[32], message[20], digest[32];
        a->diagnostic[ChargeAdapterIdValue] = (int32_t)value; a->diagnostic_valid |= 1u << ChargeAdapterIdValue;
        memcpy(message, a->challenge, 16);
        for (unsigned i = 0; i < 4; ++i) message[16+i] = (uint8_t)(value >> (24-8*i));
        unhex(key, adapter_keys[a->seed_index], 32); a->crypto.hmac(key, 32, message, 20, digest);
        a->adapter_verified = (uint32_t)equal(a->expected, digest, 16);
        memcpy(a->expected, digest, 32);
        memset(key, 0, sizeof key); memset(message, 0, sizeof message); memset(digest, 0, sizeof digest);
        if (!a->adapter_verified) {a->result = -74; a->errors++;}
        a->state = ChargeVerified;
        break;
    }
    case ChargeVerified:
        a->state = a->adapter_verified ? ChargeReverse : ChargeCompensation; a->due_ms = now + 100;
        break;
    case ChargeReverse:
        a->vdm_command = 8; a->state = ChargeVdmState; a->deadline_ms = now + VdmStateTimeoutMs; a->due_ms = now;
        break;
    case ChargeCompensation:
        a->state = ChargePdMark; a->due_ms = now + 100;
        break;
    case ChargePdMark:
        if (!a->adapter_verified && a->mipps_attempts + 1 < MippsMaxAttempts) {
            retry_mipps_or_diag(a, a->result ? a->result : -74, now);
            break;
        }
        diagnostics(a, a->result);
        break;
    case ChargeDiagnostics:
        a->diagnostic[a->diagnostic_cursor] = (int32_t)value;
        a->diagnostic_valid |= 1u << a->diagnostic_cursor; a->diagnostic_cursor++;
        break;
    default:
        break;
    }
    return 1;
}
void sheng_charge_auth_timeout(ShengChargeAuth *a, uint64_t now) {
    if (!a->pending) return;
    a->pending = 0; a->timeouts++;
    if (a->cancelled) {a->cancelled = 0; return;}
    if (a->state == ChargeDiagnostics) {a->diagnostic_valid &= ~(1u << a->diagnostic_cursor); a->diagnostic_cursor++; return;}
    failure(a, -60, now);
}
uint32_t sheng_charge_auth_wait_ms(const ShengChargeAuth *a, uint64_t now) {
    if (!a->enabled || a->fw_writes_blocked || !a->online || a->pending || a->state == ChargeIdle) return 0;
    if (a->state == ChargeDone || a->state == ChargeFailed) {
        uint64_t next = 0;
        if (a->fg1_failed && !(a->gauge_verified & 1u) && !a->fg1_late_done && a->fg1_late_due_ms != 0)
            next = (a->fg1_late_due_ms < a->due_ms) ? a->fg1_late_due_ms : a->due_ms;
        if (!a->adapter_verified && a->pdo2_reprobe_due_ms != 0 && (!next || a->pdo2_reprobe_due_ms < next))
            next = a->pdo2_reprobe_due_ms;
        if (next) return next > now ? (uint32_t)(next - now) : 1;
        return 0;
    }
    return a->due_ms > now ? (uint32_t)(a->due_ms - now) : 1;
}
