// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the graph manager commands (package/ShengAudioReach.c): packet sizes, parameter block layout and the fields the DSP
// reads, checked against the layout the DSP's reference client produces.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengAudioReach.h"
#include "../ShengGpr.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static uint32_t le16(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8;}

/* Walks the parameter blocks of an APM command; returns the count and checks each is 8-byte sized and stays inside the payload. */
static unsigned blocks(const uint8_t *pkt, uint32_t n, uint32_t *iid, uint32_t *id, uint32_t *offset, unsigned max)
{
    GprPacket p;
    CHECK(gpr_decode(pkt, n, &p) == GprOk && p.size == n);
    CHECK(p.payload_bytes >= 16 && le32(p.payload + 12) == p.payload_bytes - 16);   /* in-band, size matches */
    unsigned count = 0;
    for (uint32_t at = 16; at < p.payload_bytes; ) {
        CHECK(at + 16 <= p.payload_bytes);
        const uint32_t size = le32(p.payload + at + 8);
        CHECK(size % 8 == 0 && at + 16 + size <= p.payload_bytes && le32(p.payload + at + 12) == 0);
        CHECK(count < max);
        iid[count] = le32(p.payload + at); id[count] = le32(p.payload + at + 4); offset[count] = 24 + at + 16;
        ++count; at += 16 + size;
    }
    return count;
}

static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t cfg_reply(uint8_t *out, const uint8_t *request, uint32_t size, uint32_t status)
{
    GprPacket q;
    CHECK(gpr_decode(request, size, &q) == GprOk && q.payload_bytes >= 16);
    GprPacket r = {.src_domain = q.dst_domain, .dst_domain = q.src_domain, .src_port = q.dst_port,
                   .dst_port = q.src_port, .token = q.token, .opcode = AR_OP_GET_CFG_DONE};
    uint8_t body[AR_MAX_PAYLOAD] = {0};
    w32(body, status);
    memcpy(body + 4, q.payload + 16, q.payload_bytes - 16);
    return gpr_encode(out, GPR_MAX_PACKET, &r, body, q.payload_bytes - 12);
}

static void generic_config(void)
{
    uint8_t q[GPR_MAX_PACKET], b[GPR_MAX_PACKET], data[456];
    memset(data, 0xab, sizeof data);
    ArParam params[2] = {{0x6001, 0x08001001, 4, data}, {0x6002, 0x08001002, 12, data + 4}};
    uint32_t n = ar_set_cfg(q, sizeof q, 77, 19, AR_APM_IID, params, 2);
    CHECK(n == 96 && le32(q + 20) == AR_OP_SET_CFG && le32(q + 36) == 56);
    CHECK(le32(q + 48) == 4 && le32(q + 72) == 12); /* excludes 4-byte alignment gaps */
    CHECK(!memcmp(q + 56, data, 4) && !memcmp(q + 80, data + 4, 12));
    CHECK(le32(q + 60) == 0 && le32(q + 92) == 0);
    for (uint32_t cap = 0; cap < n; ++cap) CHECK(ar_set_cfg(b, cap, 77, 19, 1, params, 2) == 0);
    CHECK(ar_set_cfg(b, n, 77, 19, 1, params, 2) == n && !memcmp(q, b, n));
    CHECK(ar_set_cfg(NULL, 512, 77, 19, 1, params, 2) == 0);
    CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, NULL, 1) == 0);
    CHECK(ar_get_cfg(q, sizeof q, 77, 19, 0, params, 2) == 0);
    CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, params, 0) == 0);
    CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, params, AR_MAX_PARAMS + 1) == 0);
    ArParam edge = {0x6001, 0x08001001, 456, data};
    CHECK(ar_set_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == GPR_MAX_PACKET);
    edge.payload_bytes = 460; CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 0);
    edge.payload_bytes = UINT32_MAX; CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 0);
    edge.payload_bytes = 0; CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 0);
    edge.payload_bytes = 7; CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) != 0);
    edge.payload_bytes = 4; edge.payload = NULL;
    CHECK(ar_set_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 0);
    CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 64 && le32(q + 56) == 0 && le32(q + 60) == 0);
    edge.module_instance_id = 0; CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 0);
    edge.module_instance_id = 1; edge.param_id = 0; CHECK(ar_get_cfg(q, sizeof q, 77, 19, 1, &edge, 1) == 0);

    n = ar_get_cfg(q, sizeof q, 77, 19, 1, params, 2);
    GprCommand command;
    CHECK(gpr_command_init(&command, q, n, AR_OP_GET_CFG_DONE) == GprOk);
    n = cfg_reply(b, q, n, 0);
    ArAnswer a;
    CHECK(ar_parse(b, n, &a) == ArGetCfg && a.kind == ArGetCfg && a.param_count == 2 && !a.status);
    CHECK(a.src_domain == GPR_DOMAIN_ADSP && a.dst_domain == GPR_DOMAIN_APPS && a.src_port == 1 && a.dst_port == 77 && a.token == 19);
    CHECK(a.params[0].payload_bytes == 4 && a.params[0].payload_offset == 20 && a.params[1].payload_offset == 44);
    CHECK(!memcmp(a.payload + a.params[1].payload_offset, data + 4, 12) && ar_answer_matches(&command, &a) == GprMatchedResponse);
    ArAnswer saved = a;
    for (uint32_t cut = 0; cut < n; ++cut) CHECK(ar_parse(b, cut, &a) == ArBad && a.kind == ArBad && !ar_answer_matches(&command, &a));
    CHECK(ar_parse(b, n, &a) == ArGetCfg);
    b[4] = GPR_DOMAIN_ADSP; CHECK(ar_parse(b, n, &a) == ArGetCfg && ar_answer_matches(&command, &a) == GprUnmatched);
    b[4] = GPR_DOMAIN_APPS;
    w32(b + 20, 0x03001000); CHECK(ar_parse(b, n, &a) == ArUnknown && a.kind == ArUnknown && !ar_answer_matches(&command, &a));
    w32(b + 20, AR_OP_GET_CFG_DONE);
    w32(b + 24 + 12, UINT32_MAX); CHECK(ar_parse(b, n, &a) == ArBad);
    w32(b + 24 + 12, 4); w32(b + 24 + 16, 9);
    CHECK(ar_parse(b, n, &a) == ArGetCfg && a.params[0].error_code == 9 && a.status == 0); /* retain each error */
    w32(b + 24, 1); CHECK(ar_parse(b, n, &a) == ArGetCfg && a.status == 1);
    memset(b, 0, sizeof b);
    CHECK(!memcmp(saved.payload + saved.params[1].payload_offset, data + 4, 12));

    /* Final padding is optional; partial padding and incomplete block headers are invalid. */
    ArParam one = {0x6001, 0x08001001, 4, data};
    uint32_t qn = ar_get_cfg(q, sizeof q, 77, 19, 1, &one, 1);
    n = cfg_reply(b, q, qn, 0);
    w32(b, 0x60u | (n - 4) << 8); CHECK(ar_parse(b, n - 4, &a) == ArGetCfg);
    w32(b, 0x60u | (n - 2) << 8); CHECK(ar_parse(b, n - 2, &a) == ArBad);
    n = cfg_reply(b, q, qn, 0);
    w32(b + 36, 3); CHECK(ar_parse(b, n, &a) == ArGetCfg && a.params[0].payload_bytes == 3);
    /* Three bytes plus five bytes padding: partial padding is invalid. */
    w32(b, 0x60u | (n - 1) << 8); CHECK(ar_parse(b, n - 1, &a) == ArBad);
    w32(b, 0x60u | n << 8);
    w32(b + 36, 0); CHECK(ar_parse(b, n, &a) == ArBad);
    w32(b + 40, 9); w32(b, 0x60u | 44u << 8);
    CHECK(ar_parse(b, 44, &a) == ArGetCfg && a.params[0].payload_bytes == 0 && a.params[0].error_code == 9);

    GprPacket r = {.src_domain = 2, .dst_domain = 3, .src_port = 1, .dst_port = 77, .token = 19, .opcode = AR_OP_GET_CFG_DONE};
    uint8_t body[AR_MAX_PAYLOAD] = {0};
    n = gpr_encode(b, sizeof b, &r, body, 4); CHECK(ar_parse(b, n, &a) == ArBad); /* OOB success has no result bytes */
    w32(body, 9); n = gpr_encode(b, sizeof b, &r, body, 4);
    CHECK(ar_parse(b, n, &a) == ArGetCfg && a.status == 9 && a.param_count == 0);
    for (uint32_t i = 0; i < AR_MAX_PARAMS + 1; ++i) { /* errored empty parameters permit a dense response */
        w32(body + 4 + 16 * i, 1); w32(body + 8 + 16 * i, 2); w32(body + 16 + 16 * i, 9);
    }
    n = gpr_encode(b, sizeof b, &r, body, 4 + 16 * AR_MAX_PARAMS);
    CHECK(ar_parse(b, n, &a) == ArGetCfg && a.param_count == AR_MAX_PARAMS);
    n = gpr_encode(b, sizeof b, &r, body, 4 + 16 * (AR_MAX_PARAMS + 1)); CHECK(ar_parse(b, n, &a) == ArBad);
    r.opcode = GPR_OP_BASIC_RESULT; w32(body, AR_OP_GET_CFG); w32(body + 4, 0);
    n = gpr_encode(b, sizeof b, &r, body, 8);
    CHECK(ar_parse(b, n, &a) == ArBasicResult && ar_answer_matches(&command, &a) == GprMatchedBasic);
    w32(body, AR_OP_SET_CFG); n = gpr_encode(b, sizeof b, &r, body, 8);
    CHECK(ar_parse(b, n, &a) == ArBasicResult && !ar_answer_matches(&command, &a));
    CHECK(ar_parse(NULL, 0, &a) == ArBad && ar_parse(b, n, NULL) == ArBad);
}

static void amdb_version(void)
{
    const uint32_t mid = 0x07001003; /* existing public PCM converter, never a guessed DAP MID */
    uint8_t q[GPR_MAX_PACKET], b[GPR_MAX_PACKET];
    uint32_t qn = ar_amdb_module_version(q, sizeof q, 77, 55, mid);
    CHECK(qn == 96 && le32(q + 12) == AR_AMDB_IID && le32(q + 20) == AR_OP_GET_CFG);
    CHECK(le32(q + 36) == 56 && le32(q + 40) == AR_AMDB_IID && le32(q + 44) == AR_PARAM_MODULE_VERSION_INFO && le32(q + 48) == 40);
    CHECK(le32(q + 56) == GPR_DOMAIN_ADSP && le32(q + 60) == 1 && le32(q + 64) == mid);
    for (unsigned i = 68; i < qn; ++i) CHECK(q[i] == 0);
    CHECK(ar_amdb_module_version(q, sizeof q, 77, 55, 0) == 0 && ar_amdb_module_version(q, 95, 77, 55, mid) == 0);
    GprCommand c; CHECK(gpr_command_init(&c, q, qn, AR_OP_GET_CFG_DONE) == GprOk);
    uint32_t n = cfg_reply(b, q, qn, 0);
    ArAnswer a; ArModuleVersion v;
    CHECK(ar_parse(b, n, &a) == ArGetCfg && ar_amdb_version_result(&a, mid, &v) == ArModuleAbsent && v.module_id == mid);
    w32(b + 60, 1); w32(b + 64, 2); w32(b + 68, 7);
    b[72] = 0xea; b[73] = 7; b[74] = 11; b[76] = 29; b[78] = 12; b[80] = 34; b[82] = 56;
    CHECK(ar_parse(b, n, &a) == ArGetCfg && ar_answer_matches(&c, &a) == GprMatchedResponse);
    CHECK(ar_amdb_version_result(&a, mid, &v) == ArModulePresent && v.is_present == 1 && v.major == 2 && v.minor == 7);
    CHECK(v.build_ts[0] == 2026 && v.build_ts[1] == 11 && v.build_ts[2] == 29 && v.build_ts[3] == 12 && v.build_ts[4] == 34 && v.build_ts[5] == 56);
    ArAnswer owned = a;
    memset(b, 0xcc, sizeof b); CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModulePresent);
    CHECK(ar_amdb_version_result(&owned, mid + 1, &v) == ArModuleQueryBad);
    owned.status = 1; w32(owned.payload, 1);
    CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryFailed && v.module_valid && v.is_present == 1 && v.response_status == 1);
    owned.status = 0; w32(owned.payload, 0);
    owned.params[0].error_code = 9; w32(owned.payload + 16, 9);
    CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryFailed && v.module_valid && v.is_present == 1 && v.parameter_error == 9);
    owned.params[0].error_code = 0; w32(owned.payload + 16, 0);
    w32(owned.payload + 36, 2); CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryBad); w32(owned.payload + 36, 1);
    w32(owned.payload + 32, 1); CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryFailed && v.error_code == 1);
    w32(owned.payload + 32, 0); w32(owned.payload + 20, 5); CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryBad);
    owned = a; owned.src_port = 1; CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryBad);
    owned = a; owned.param_count = 2; CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryBad);
    owned = a; owned.params[0].payload_bytes = 36; CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryBad);
    owned = a; owned.params[0].payload_offset = UINT32_MAX; CHECK(ar_amdb_version_result(&owned, mid, &v) == ArModuleQueryBad);
    CHECK(ar_amdb_version_result(NULL, mid, &v) == ArModuleQueryBad && ar_amdb_version_result(&a, mid, NULL) == ArModuleQueryBad);
}

static void bad_amdb_result(const ArAnswer *a, uint32_t mid)
{
    ArModuleVersion v, zero = {0};
    memset(&v, 0xa5, sizeof v);
    CHECK(ar_amdb_version_result(a, mid, &v) == ArModuleQueryBad);
    CHECK(!memcmp(&v, &zero, sizeof v)); /* no untrusted fields or values left from a prior result */
}

static void amdb_error_levels(void)
{
    const uint32_t mid = AR_MOD_PCM_CNV;
    uint8_t q[GPR_MAX_PACKET], b[GPR_MAX_PACKET];
    uint32_t qn = ar_amdb_module_version(q, sizeof q, 77, 55, mid);
    ArAnswer a; ArModuleVersion v;
    /* Every combination retains independent errors and a complete, validated present record. */
    for (unsigned errors = 0; errors < 8; ++errors) {
        uint32_t overall = errors & 1 ? 0x11 : 0;
        uint32_t parameter = errors & 2 ? 0x22 : 0;
        uint32_t module = errors & 4 ? 2 : 0;
        uint32_t n = cfg_reply(b, q, qn, overall);
        w32(b + 40, parameter); w32(b + 56, module);
        w32(b + 60, 1); w32(b + 64, 3); w32(b + 68, 4);
        b[72] = 0xea; b[73] = 7; b[74] = 11; b[76] = 29;
        CHECK(ar_parse(b, n, &a) == ArGetCfg);
        CHECK(ar_amdb_version_result(&a, mid, &v) == (errors ? ArModuleQueryFailed : ArModulePresent));
        CHECK(v.response_valid == 1 && v.parameter_valid == 1 && v.module_valid == 1);
        CHECK(v.response_status == overall && v.parameter_error == parameter && v.error_code == module);
        CHECK(v.is_present == 1 && v.module_id == mid && v.proc_domain == GPR_DOMAIN_ADSP && v.major == 3 && v.minor == 4);
        CHECK(v.build_ts[0] == 2026 && v.build_ts[1] == 11 && v.build_ts[2] == 29);
        /* Error flags cannot bypass MID or module-structure validation. */
        bad_amdb_result(&a, mid + 1);
        w32(b + 52, mid + 1); CHECK(ar_parse(b, n, &a) == ArGetCfg); bad_amdb_result(&a, mid);
        w32(b + 52, mid); w32(b + 48, 2); CHECK(ar_parse(b, n, &a) == ArGetCfg); bad_amdb_result(&a, mid);
        w32(b + 48, 1); w32(b + 44, GPR_DOMAIN_MODEM); CHECK(ar_parse(b, n, &a) == ArGetCfg); bad_amdb_result(&a, mid);
        w32(b + 44, GPR_DOMAIN_ADSP); w32(b + 60, 2); CHECK(ar_parse(b, n, &a) == ArGetCfg); bad_amdb_result(&a, mid);
        /* A 36-byte body is a well-framed PID but an incomplete AMDB version record. */
        w32(b + 60, 1); w32(b + 36, 36); w32(b, 0x60u | (n - 4) << 8);
        CHECK(ar_parse(b, n - 4, &a) == ArGetCfg); bad_amdb_result(&a, mid);
    }

    /* A module may be present even when its version cannot be read. No error means
     * 0.0 is unknown; a module-level dynamic-link error means query failed, never absent. */
    uint32_t n = cfg_reply(b, q, qn, 0);
    w32(b + 60, 1); w32(b + 56, 2);
    CHECK(ar_parse(b, n, &a) == ArGetCfg);
    CHECK(ar_amdb_version_result(&a, mid, &v) == ArModuleQueryFailed && v.module_valid && v.is_present == 1 &&
          v.error_code == 2 && v.response_status == 0 && v.parameter_error == 0 && v.major == 0 && v.minor == 0);
    w32(b + 56, 0); CHECK(ar_parse(b, n, &a) == ArGetCfg);
    CHECK(ar_amdb_version_result(&a, mid, &v) == ArModulePresent && v.module_valid && v.is_present == 1 && v.major == 0 && v.minor == 0);
    w32(b + 60, 0); CHECK(ar_parse(b, n, &a) == ArGetCfg);
    CHECK(ar_amdb_version_result(&a, mid, &v) == ArModuleAbsent && v.module_valid && v.is_present == 0);
    w32(b + 56, 2); CHECK(ar_parse(b, n, &a) == ArGetCfg);
    CHECK(ar_amdb_version_result(&a, mid, &v) == ArModuleQueryFailed && v.module_valid && v.is_present == 0 && v.error_code == 2);

    /* No module body means unknown presence, while the available error levels remain useful. */
    for (unsigned overall = 0; overall < 2; ++overall) {
        cfg_reply(b, q, qn, overall ? 0x11 : 0);
        w32(b + 36, 0); w32(b + 40, 0x22); w32(b, 0x60u | 44u << 8);
        CHECK(ar_parse(b, 44, &a) == ArGetCfg);
        CHECK(ar_amdb_version_result(&a, mid, &v) == ArModuleQueryFailed && v.response_valid && v.parameter_valid && !v.module_valid);
        CHECK(v.response_status == (overall ? 0x11u : 0) && v.parameter_error == 0x22 && v.error_code == 0 && v.module_id == 0 && v.is_present == 0);
        w32(b + 32, AR_PARAM_MODULE_VERSION_INFO + 1);
        CHECK(ar_parse(b, 44, &a) == ArGetCfg); bad_amdb_result(&a, mid);
    }
    cfg_reply(b, q, qn, 0x11); w32(b, 0x60u | 28u << 8);
    CHECK(ar_parse(b, 28, &a) == ArGetCfg);
    CHECK(ar_amdb_version_result(&a, mid, &v) == ArModuleQueryFailed && v.response_valid && !v.parameter_valid && !v.module_valid &&
          v.response_status == 0x11 && v.parameter_error == 0 && v.error_code == 0);

    /* Parsed metadata must still match its owned bytes before any values are published. */
    n = cfg_reply(b, q, qn, 0x11); w32(b + 40, 0x22); w32(b + 56, 2); w32(b + 60, 1);
    CHECK(ar_parse(b, n, &a) == ArGetCfg);
    ArAnswer saved = a;
    ++a.status; bad_amdb_result(&a, mid);
    a = saved; ++a.params[0].error_code; bad_amdb_result(&a, mid);
    a = saved; a.params[0].payload_offset = UINT32_MAX; bad_amdb_result(&a, mid);
    a = saved; a.params[0].payload_bytes = UINT32_MAX; bad_amdb_result(&a, mid);
    a = saved; ++a.params[0].module_instance_id; bad_amdb_result(&a, mid);
    a = saved; ++a.params[0].param_id; bad_amdb_result(&a, mid);
    a = saved; --a.payload_bytes; bad_amdb_result(&a, mid);
    a = saved; ++a.payload_bytes; bad_amdb_result(&a, mid);
    a = saved; a.param_count = 0; bad_amdb_result(&a, mid);
    a = saved; a.payload_bytes = 3; bad_amdb_result(&a, mid);
    a = saved; a.src_port = 1; bad_amdb_result(&a, mid);
    a = saved; a.src_domain = GPR_DOMAIN_MODEM; bad_amdb_result(&a, mid);
    a = saved; a.dst_domain = GPR_DOMAIN_ADSP; bad_amdb_result(&a, mid);
    bad_amdb_result(&saved, 0); bad_amdb_result(NULL, mid);
    for (uint32_t cut = 0; cut < n; ++cut) {
        CHECK(ar_parse(b, cut, &a) == ArBad);
        bad_amdb_result(&a, mid);
    }
}

int main(void)
{
    generic_config();
    amdb_version();
    amdb_error_levels();
    uint8_t b[GPR_MAX_PACKET];
    uint32_t iid[8], id[8], off[8];
    const ArFormat stereo = {48000, 16, 2}, mono = {48000, 16, 1};
    GprPacket p;

    /* Speaker device graph: subgraph, container, one I2S sink module, its ports, no connections. */
    uint32_t n = ar_open_speaker_device(b, sizeof b, 1, 7);
    CHECK(n && n <= GPR_MAX_PACKET);
    CHECK(gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_GRAPH_OPEN && p.dst_port == AR_APM_IID && p.src_port == 1 && p.token == 7);
    CHECK(p.dst_domain == GPR_DOMAIN_ADSP && p.src_domain == GPR_DOMAIN_APPS);
    CHECK(blocks(b, n, iid, id, off, 8) == 5);
    CHECK(id[0] == 0x08001001 && id[1] == 0x08001000 && id[2] == 0x08001002 && id[3] == 0x08001003 && id[4] == 0x08001004);
    for (int i = 0; i < 5; ++i) CHECK(iid[i] == AR_APM_IID);
    /* subgraph: count, id, 3 properties: perf low latency, direction TX, scenario playback */
    CHECK(le32(b + off[0]) == 1 && le32(b + off[0] + 4) == AR_SG_SPEAKER && le32(b + off[0] + 8) == 3);
    CHECK(le32(b + off[0] + 12) == 0x0800100E && le32(b + off[0] + 20) == 2 && le32(b + off[0] + 32) == 1 && le32(b + off[0] + 44) == 1);
    CHECK(le32(b + off[0] - 8) == 48);                               /* 4 + 44, padded to 8 */
    /* container: GC type, stream position, 8 KiB stack, ADSP */
    CHECK(le32(b + off[1]) == 1 && le32(b + off[1] + 4) == AR_SG_SPEAKER && le32(b + off[1] + 8) == 4);
    CHECK(le32(b + off[1] + 12) == 0x08001011 && le32(b + off[1] + 16) == 8 && le32(b + off[1] + 20) == 1 && le32(b + off[1] + 24) == 0x0B001001);
    CHECK(le32(b + off[1] + 36) == 1 && le32(b + off[1] + 48) == 8192 && le32(b + off[1] + 60) == 2);
    /* module list and properties */
    CHECK(le32(b + off[2]) == 1 && le32(b + off[2] + 4) == AR_SG_SPEAKER && le32(b + off[2] + 12) == 1);
    CHECK(le32(b + off[2] + 16) == AR_MOD_I2S_SINK && le32(b + off[2] + 20) == AR_IID_SPEAKER_I2S);
    CHECK(le32(b + off[3]) == 1 && le32(b + off[3] + 4) == AR_IID_SPEAKER_I2S && le32(b + off[3] + 12) == 0x08001015);
    CHECK(le32(b + off[3] + 20) == 1 && le32(b + off[3] + 24) == 0);
    CHECK(le32(b + off[4]) == 0);

    /* Playback stream graph: three modules and the connection into the speaker device graph. */
    n = ar_open_playback_stream(b, sizeof b, 1, 8);
    CHECK(n && n <= GPR_MAX_PACKET && blocks(b, n, iid, id, off, 8) == 5);
    CHECK(le32(b + off[0] + 4) == AR_SG_PLAY && le32(b + off[0] + 32) == 2);     /* direction RX */
    CHECK(le32(b + off[2] + 12) == 3 && le32(b + off[2] + 16) == AR_MOD_WR_SHMEM && le32(b + off[2] + 32) == AR_MOD_PCM_CNV);
    CHECK(le32(b + off[3]) == 3 && le32(b + off[3] + 20) == 0 && le32(b + off[3] + 24) == 1);   /* shared memory: no input */
    CHECK(le32(b + off[4]) == 3);
    CHECK(le32(b + off[4] + 4 + 32) == AR_IID_PLAY_CNV && le32(b + off[4] + 4 + 36) == 1 && le32(b + off[4] + 4 + 40) == AR_IID_SPEAKER_I2S &&
          le32(b + off[4] + 4 + 44) == 2);

    /* I2S configuration: LPAIF secondary, SD1, internal word select, 48 kHz 16-bit stereo, frame size factor 1. */
    n = ar_config_speaker_device(b, sizeof b, 1, 9, &stereo);
    CHECK(n && blocks(b, n, iid, id, off, 8) == 3);
    CHECK(iid[0] == AR_IID_SPEAKER_I2S && id[0] == 0x08001019 && le32(b + off[0] - 8) == 16);
    CHECK(le32(b + off[0]) == 0 && le32(b + off[0] + 4) == 1 && le16(b + off[0] + 8) == 2 && le16(b + off[0] + 10) == 1);
    CHECK(id[1] == 0x08001017 && le32(b + off[1]) == 48000 && le16(b + off[1] + 4) == 16 && le16(b + off[1] + 6) == 2 && le32(b + off[1] + 8) == 1);
    CHECK(id[2] == 0x08001018 && le32(b + off[2]) == 1 && le32(b + off[2] - 8) == 8);

    /* Decoder and converter output formats. */
    n = ar_config_playback_stream(b, sizeof b, 1, 10, &stereo);
    CHECK(n && blocks(b, n, iid, id, off, 8) == 2);
    CHECK(iid[0] == AR_IID_PLAY_DEC && iid[1] == AR_IID_PLAY_CNV && id[0] == 0x08001008 && le32(b + off[0] - 8) == 32);
    CHECK(le32(b + off[0]) == 1 && le32(b + off[0] + 4) == 0x09001000 && le32(b + off[0] + 8) == 20);
    CHECK(le16(b + off[0] + 12) == 16 && le16(b + off[0] + 14) == 1 && le16(b + off[0] + 18) == 15 && le16(b + off[0] + 22) == 1);
    CHECK(le16(b + off[1] + 22) == 3 && le16(b + off[1] + 26) == 2 && b[off[1] + 28] == 1 && b[off[1] + 29] == 2);

    /* Shared memory endpoint media format goes to the endpoint's own port. */
    n = ar_config_playback_shmem(b, sizeof b, 1, 11, &stereo);
    CHECK(n && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_IID_PLAY_SHMEM && blocks(b, n, iid, id, off, 8) == 1);
    CHECK(id[0] == 0x0800100C && le32(b + off[0] - 8) == 32 && le32(b + off[0] + 8) == 36 && le32(b + off[0] + 12) == 48000);
    CHECK(le16(b + off[0] + 26) == 2 && b[off[0] + 28] == 1 && b[off[0] + 29] == 2);

    /* Graph commands list one subgraph. */
    n = ar_graph_command(b, sizeof b, 1, 12, AR_OP_GRAPH_START, AR_SG_PLAY);
    CHECK(n == 24 + 16 + 24 && blocks(b, n, iid, id, off, 8) == 1 && id[0] == 0x08001005 && le32(b + off[0]) == 1 && le32(b + off[0] + 4) == AR_SG_PLAY);

    /* The stock connected route prepares in one APM transaction. */
    uint8_t single[GPR_MAX_PACKET];
    uint32_t single_n=ar_graph_command(single,sizeof single,1,12,AR_OP_GRAPH_START,AR_SG_PLAY);
    CHECK(ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_START,(uint32_t[]){AR_SG_PLAY},1)==single_n);
    CHECK(!memcmp(b,single,single_n));
    uint32_t sgs[33];for(unsigned i=0;i<33;++i)sgs[i]=0xb0000001+i;
    for(unsigned count=1;count<=32;++count) {
        n=ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_PREPARE,sgs,count);
        CHECK(n && blocks(b,n,iid,id,off,8)==1 && id[0]==0x08001005 && le32(b+off[0])==count);
        for(unsigned i=0;i<count;++i)CHECK(le32(b+off[0]+4+4*i)==sgs[i]);
        for(unsigned cap=0;cap<n;++cap)CHECK(!ar_graph_command_list(b,cap,1,12,AR_OP_GRAPH_PREPARE,sgs,count));
    }
    CHECK(!ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_OPEN,sgs,4));
    CHECK(!ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_START,sgs,0));
    CHECK(!ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_START,sgs,33));
    CHECK(!ar_graph_command_list(b,sizeof b,0,12,AR_OP_GRAPH_START,sgs,4));
    CHECK(!ar_graph_command_list(b,sizeof b,1,0,AR_OP_GRAPH_START,sgs,4));
    CHECK(!ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_START,NULL,4));
    sgs[2]=sgs[0];CHECK(!ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_START,sgs,4));
    sgs[2]=0;CHECK(!ar_graph_command_list(b,sizeof b,1,12,AR_OP_GRAPH_START,sgs,4));

    /* Memory map: region right after the GPR header; 4 KiB rounding. */
    n = ar_map(b, sizeof b, 1, 13, 0x8812345000ull, 5000);
    CHECK(n == 24 + 20 + 16 && gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_MEM_MAP);
    CHECK(le16(b + 24) == 3 && le16(b + 26) == 1 && le32(b + 28) == 0 && le32(b + 32) == 0x12345000 && le32(b + 36) == 0x88 && le32(b + 40) == 8192);

    /* Write buffer. */
    n = ar_write(b, sizeof b, 1, 14, 0x9000ull, 0x55, 3840);
    CHECK(n == 24 + 44 && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_IID_PLAY_SHMEM && le32(b + 24) == 0x9000 && le32(b + 32) == 0x55 &&
          le32(b + 36) == 3840);

    /* Capture side fits and connects from the codec DMA source. */
    n = ar_open_mic_device(b, sizeof b, 1, 15);
    CHECK(n && blocks(b, n, iid, id, off, 8) == 5 && le32(b + off[2] + 16) == AR_MOD_CODEC_DMA_SOURCE && le32(b + off[3] + 24) == 1);
    n = ar_open_capture_stream(b, sizeof b, 1, 16);
    CHECK(n && blocks(b, n, iid, id, off, 8) == 5 && le32(b + off[4] + 4) == AR_IID_MIC_DMA && le32(b + off[4] + 12) == AR_IID_CAP_CNV);
    n = ar_config_mic_device(b, sizeof b, 1, 17, &mono, 1);
    CHECK(n && blocks(b, n, iid, id, off, 8) == 4 && id[2] == 0x08001063 && le32(b + off[2]) == 1 && le32(b + off[2] + 4) == 4 && le32(b + off[2] + 8) == 1);
    n = ar_config_capture_stream(b, sizeof b, 1, 18, &mono);
    CHECK(n && blocks(b, n, iid, id, off, 8) == 2 && iid[1] == AR_IID_CAP_ENC);
    n = ar_read(b, sizeof b, 1, 19, 0xa000ull, 0x56, 1920);
    CHECK(n == 24 + 32 && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_IID_CAP_SHMEM);

    /* Too small a buffer refuses. */
    CHECK(ar_open_playback_stream(b, 100, 1, 1) == 0);

    /* Answers. */
    GprPacket r = {.dst_domain = GPR_DOMAIN_APPS, .src_domain = GPR_DOMAIN_ADSP, .src_port = 1, .dst_port = 1, .token = 5, .opcode = GPR_OP_BASIC_RESULT};
    uint32_t words[10] = {AR_OP_GRAPH_OPEN, 0};
    ArAnswer a;
    n = gpr_encode(b, sizeof b, &r, words, 8);
    CHECK(ar_parse(b, n, &a) == ArBasicResult && a.result_opcode == AR_OP_GRAPH_OPEN && a.status == 0 && a.token == 5);
    r.opcode = AR_OP_MEM_MAP_DONE; words[0] = 0x1234;
    n = gpr_encode(b, sizeof b, &r, words, 4);
    CHECK(ar_parse(b, n, &a) == ArMapped && a.handle == 0x1234);
    r.opcode = AR_OP_WRITE_DONE; words[0] = 0x9000; words[1] = 0; words[2] = 0x55; words[3] = 0;
    n = gpr_encode(b, sizeof b, &r, words, 32);
    CHECK(ar_parse(b, n, &a) == ArWriteDone && a.address == 0x9000 && a.handle == 0x55);
    r.opcode = AR_OP_READ_DONE; words[0] = 0; words[1] = 0xa000; words[2] = 0; words[3] = 0x56; words[4] = 1920; words[5] = 26716624;
    n = gpr_encode(b, sizeof b, &r, words, 40);
    CHECK(ar_parse(b, n, &a) == ArReadDone && a.address == 0xa000 && a.data_bytes == 1920 && a.offset == 0);
    CHECK(ar_parse(b, 10, &a) == ArBad);
    r.opcode = GPR_OP_APM_SPF_STATE; words[0] = 1;
    n = gpr_encode(b, sizeof b, &r, words, 4);
    CHECK(ar_parse(b, n, &a) == ArFrameworkState && a.status == 1);
    r.opcode = 0x12345678;
    n = gpr_encode(b, sizeof b, &r, words, 4);
    CHECK(ar_parse(b, n, &a) == ArUnknown && a.opcode == 0x12345678);

    /* PRM: a clock request (one clock: id, hz, attribute 1, root 0), its release (id only), a hardware vote. */
    n = ar_prm_clock(b, sizeof b, 2, 20, AR_CLK_TX_CORE_MCLK, 19200000);
    CHECK(n && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_PRM_IID && p.opcode == AR_OP_PRM_REQUEST);
    CHECK(le32(b + 24 + 12) == 36 && le32(b + 40) == AR_PRM_IID && le32(b + 44) == 0x0800102C && le32(b + 48) == 20);
    CHECK(le32(b + 56) == 1 && le32(b + 60) == 0x30c && le32(b + 64) == 19200000 && le32(b + 68) == 1 && le32(b + 72) == 0);
    n = ar_prm_clock(b, sizeof b, 2, 21, AR_CLK_TX_CORE_MCLK, 0);
    CHECK(n && gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_PRM_RELEASE && le32(b + 48) == 8 && le32(b + 60) == 0x30c);
    n = ar_prm_vote(b, sizeof b, 2, 22, AR_HW_MACRO, 1);
    CHECK(n == 24 + 16 + 20 && le32(b + 44) == 0x08001032 && le32(b + 48) == 4 && le32(b + 56) == 1);
    r.opcode = AR_OP_PRM_REQUEST_DONE; words[0] = AR_OP_PRM_REQUEST; words[1] = 0;
    n = gpr_encode(b, sizeof b, &r, words, 8);
    CHECK(ar_parse(b, n, &a) == ArPrmDone && a.status == 0);

    printf("PASS audioreach: %u checks\n", checks);
    return 0;
}
