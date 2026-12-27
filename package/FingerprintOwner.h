// SPDX-License-Identifier: BSD-2-Clause-Patent
// FPC provider only. Caller holds cmdLock throughout challenge and verification.
namespace FpOwner {
#define HW_AUTH_TARGET          3u
#define HW_AUTH_CMD_GET_CHAL    2u
#define HW_AUTH_CMD_SET_HAT     3u

/* Verified keymint.mbn (keymaster64) command IDs from PT_LOAD#1 disassembly */
#define KM_CMD_GK_ENROLL        0x00021001u
#define KM_CMD_GK_VERIFY        0x00021002u
#define SHENG_GK_MACOS_UID      10001u /* dedicated macOS slot in KMBT; never touches Android uid=0 */

/* Minimal CBOR encoder/decoder for Qualcomm KeyMint Gatekeeper IPC (0x21001 / 0x21002) */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int err;
} CborEnc;

static void cbor_put_u8(CborEnc *e, uint8_t b)
{
    if (e->pos < e->cap) e->buf[e->pos++] = b;
    else e->err = 1;
}

static void cbor_put_head(CborEnc *e, uint8_t major, uint64_t val)
{
    uint8_t m = (uint8_t)(major << 5);
    if (val < 24u) {
        cbor_put_u8(e, (uint8_t)(m | val));
    } else if (val <= 0xffu) {
        cbor_put_u8(e, (uint8_t)(m | 24u));
        cbor_put_u8(e, (uint8_t)val);
    } else if (val <= 0xffffu) {
        cbor_put_u8(e, (uint8_t)(m | 25u));
        cbor_put_u8(e, (uint8_t)(val >> 8));
        cbor_put_u8(e, (uint8_t)val);
    } else if (val <= 0xffffffffu) {
        cbor_put_u8(e, (uint8_t)(m | 26u));
        for (int s = 24; s >= 0; s -= 8) cbor_put_u8(e, (uint8_t)(val >> s));
    } else {
        cbor_put_u8(e, (uint8_t)(m | 27u));
        for (int s = 56; s >= 0; s -= 8) cbor_put_u8(e, (uint8_t)(val >> s));
    }
}

static void cbor_put_bstr(CborEnc *e, const uint8_t *data, size_t len)
{
    cbor_put_head(e, 2u, len);
    if (e->pos + len <= e->cap) {
        memcpy(e->buf + e->pos, data, len);
        e->pos += len;
    } else {
        e->err = 1;
    }
}

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} CborDec;

static int cbor_read_head(CborDec *d, uint8_t *major_out, uint64_t *val_out)
{
    if (d->pos >= d->len) return -1;
    uint8_t ib = d->buf[d->pos++];
    uint8_t major = ib >> 5;
    uint8_t ai = ib & 0x1fu;
    uint64_t v = 0;
    if (ai < 24u) {
        v = ai;
    } else if (ai == 24u) {
        if (d->pos + 1 > d->len) return -1;
        v = d->buf[d->pos++];
    } else if (ai == 25u) {
        if (d->pos + 2 > d->len) return -1;
        v = ((uint64_t)d->buf[d->pos] << 8) | d->buf[d->pos + 1];
        d->pos += 2;
    } else if (ai == 26u) {
        if (d->pos + 4 > d->len) return -1;
        for (int i = 0; i < 4; ++i) v = (v << 8) | d->buf[d->pos++];
    } else if (ai == 27u) {
        if (d->pos + 8 > d->len) return -1;
        for (int i = 0; i < 8; ++i) v = (v << 8) | d->buf[d->pos++];
    } else {
        return -1;
    }
    *major_out = major;
    *val_out = v;
    return 0;
}

static void put_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

static uint64_t get_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= ((uint64_t)p[i]) << (i * 8);
    return v;
}

// Bounded flat CBOR map. Reject conflicting fields and truncated byte strings.
static int parse(const uint8_t *rsp, uint32_t len, UnixnuFpOwnerRecord *out,
                 uint64_t challenge, uint8_t *hat)
{
    if (len < 9 || sheng_fp_get_le32(rsp)) return EACCES;
    uint32_t bytes = sheng_fp_get_le32(rsp + 4);
    if (bytes > len - 8) return EPROTO;
    CborDec d = {rsp + 8, bytes, 0};
    uint8_t type;
    uint64_t count;
    if (cbor_read_head(&d, &type, &count) || type != 5 || count > 32) return EPROTO;
    uint32_t seen = 0;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t key, v;
        if (cbor_read_head(&d, &type, &key) || type || key >= 32 ||
            (seen & (1u << key)) || cbor_read_head(&d, &type, &v)) return EPROTO;
        seen |= 1u << key;
        if (type == 2 || type == 3) {
            if (v > d.len - d.pos) return EPROTO;
        } else if (type > 1 && type != 7) return EPROTO;
        if (out && key == 6) {
            if (type != 2 || v < 32 || v > sizeof out->bytes) return EPROTO;
            memcpy(out->bytes, d.buf + d.pos, (size_t)v);
            out->length = (uint32_t)v;
        } else if (!out && key == 16) {
            if (type != 2 || v != 32) return EPROTO;
            memcpy(hat + 37, d.buf + d.pos, 32);
        } else if (!out && (key == 4 || (key >= 11 && key <= 15))) {
            if (type) return EPROTO;
            switch (key) {
                case 4:
                    if (v != challenge) return EACCES;
                    put_le64(hat + 1, v); break;
                case 11: if (v > 255) return EPROTO; hat[0] = (uint8_t)v; break;
                case 12: put_le64(hat + 9, v); break;
                case 13: put_le64(hat + 17, v); break;
                case 14: if (v > 0xffffffffu) return EPROTO; sheng_fp_put_le32(hat + 25, (uint32_t)v); break;
                case 15: put_le64(hat + 29, v); break;
            }
        }
        if (type == 2 || type == 3) d.pos += (size_t)v;
    }
    const uint32_t required = out ? (1u << 6) : ((1u << 4) | (63u << 11));
    return d.pos == d.len && (seen & required) == required ? 0 : EPROTO;
}

static int transact(const uint8_t *secret, UnixnuFpOwnerRecord &record,
                    uint64_t challenge, uint8_t *hat)
{
    uint8_t req[256];
    sheng_fp_put_le32(req, hat ? KM_CMD_GK_VERIFY : KM_CMD_GK_ENROLL);
    CborEnc e = {req + 4, sizeof(req) - 4, 0, 0};
    cbor_put_head(&e, 5, hat ? 4 : 2);
    cbor_put_head(&e, 0, 3); cbor_put_head(&e, 0, SHENG_GK_MACOS_UID);
    if (hat) {
        cbor_put_head(&e, 0, 4); cbor_put_head(&e, 0, challenge);
        cbor_put_head(&e, 0, 6); cbor_put_bstr(&e, record.bytes, record.length);
    }
    cbor_put_head(&e, 0, hat ? 9 : 8); cbor_put_bstr(&e, secret, 32);
    auto *rsp = static_cast<uint8_t *>(IOMallocData(4096));
    int rc = rsp ? EIO : ENOMEM;
    uint32_t len = 0;
    if (rsp && !e.err && !sendKmCmdLocked(req, (uint32_t)e.pos + 4, rsp, 4096, len) && len <= 4096)
        rc = parse(rsp, len, hat ? nullptr : &record, challenge, hat);
    zeroSensitive(req, sizeof req);
    if (rsp) { zeroSensitive(rsp, 4096); IOFreeData(rsp, 4096); }
    return rc;
}

static int authorize(const UnixnuFpEnrollment &input, UnixnuFpOwnerRecord &record)
{
    if (input.record.length > sizeof record.bytes ||
        (input.record.length && input.record.length < 32) ||
        (!input.record.length && input.request.blob_size)) return EINVAL;
    record = input.record;
    if (!record.length) {
        int rc = transact(input.secret, record, 0, nullptr);
        if (rc) return rc;
    }
    if (fpCommand(HW_AUTH_TARGET, HW_AUTH_CMD_GET_CHAL)) return EIO;
    uint64_t challenge = get_le64(fpBuffer() + 16);
    uint8_t hat[69] = {};
    int rc = transact(input.secret, record, challenge, hat);
    if (!rc) {
        uint8_t *b = fpBuffer();
        int32_t status = -1;
        if (!sheng_fp_pack_ta_cmd(b, gFp.qseeCmd.size, HW_AUTH_TARGET, HW_AUTH_CMD_SET_HAT, 128))
            rc = EIO;
        else {
            sheng_fp_put_le32(b + 20, sizeof hat);
            memcpy(b + 24, hat, sizeof hat);
            if (sendTaCmdLocked(128, status) || status) rc = EACCES;
        }
    }
    zeroSensitive(fpBuffer(), 128);
    zeroSensitive(hat, sizeof hat);
    return rc;
}
} // namespace FpOwner
