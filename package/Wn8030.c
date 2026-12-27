/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Wn8030.h"

static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put_le16(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);}
static void put_le32(uint8_t *p, uint32_t v) {put_le16(p, v); put_le16(p + 2, v >> 16);}
static void put_be32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;}
static void zero(uint8_t *p, uint32_t n) {for (uint32_t i = 0; i < n; ++i) p[i] = 0;}
/* A 12-bit two's complement value. */
static int16_t sext12(uint32_t v) {v &= 0xfffu; return (int16_t)(v & 0x800u ? (int32_t)v - 0x1000 : (int32_t)v);}

uint8_t wn8030_sum8(const uint8_t *bytes, uint32_t length)
{
    uint8_t sum = 0;
    for (uint32_t i = 0; i < length; ++i) sum = (uint8_t)(sum + bytes[i]);
    return sum;
}

uint32_t wn8030_sum32(const uint8_t *bytes, uint32_t length)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < length; i += 4) {
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4 && i + k < length; ++k) word |= (uint32_t)bytes[i + k] << (8 * k);
        sum += word;
    }
    return sum;
}

/* The control layout with frame byte 2 given: 0x4e for control commands, 0x4f for authentication. */
static uint32_t pack_command(uint8_t out[1 + WN8030_COMMAND_BYTES], uint8_t kind, uint8_t command, const uint8_t *payload, uint8_t length)
{
    if (length > WN8030_COMMAND_BYTES - 9u || (length && !payload)) return 0;
    uint8_t *f = out + 1;
    out[0] = WN8030_REG_WRITE;
    zero(f, WN8030_COMMAND_BYTES);
    f[0] = 0x32; f[2] = kind; f[3] = 0x31; f[4] = 0x80; f[5] = 0x38;
    f[6] = command; f[7] = length;
    for (uint32_t i = 0; i < length; ++i) f[8 + i] = payload[i];
    f[8 + length] = wn8030_sum8(f + 2, 6u + length);
    return 1 + WN8030_COMMAND_BYTES;
}

uint32_t wn8030_control(uint8_t out[1 + WN8030_COMMAND_BYTES], uint8_t command, const uint8_t *payload, uint8_t length)
{
    return pack_command(out, 0x4e, command, payload, length);
}

uint32_t wn8030_auth_init(uint8_t out[1 + WN8030_COMMAND_BYTES])
{
    return pack_command(out, 0x4f, WN8030_AUTH_INIT, (const uint8_t *)"MIAUTH", 6);
}

uint32_t wn8030_auth_s3t1(uint8_t out[1 + WN8030_COMMAND_BYTES])
{
    /* The key slot, then the host's fixed challenge. */
    static const uint8_t payload[4 + WN8030_AUTH_BYTES] = {0, 0, 0, 2, 0x80, 0x3d, 0x84, 0x36, 0x29, 0x82, 0xde, 0x6a, 0x0e, 0x68, 0x1d, 0x3d, 0x6b, 0x32, 0xa5, 0xa6};
    return pack_command(out, 0x4f, WN8030_AUTH_S3T1, payload, sizeof payload);
}

uint32_t wn8030_auth_s5t1(uint8_t out[1 + WN8030_COMMAND_BYTES], const uint8_t token[WN8030_AUTH_BYTES])
{
    return pack_command(out, 0x4f, WN8030_AUTH_S5T1, token, WN8030_AUTH_BYTES);
}

static void auth_stage(struct wn8030_auth *a, enum wn8030_auth_stage stage, uint32_t now_ms) {a->stage = (uint8_t)stage; a->since_ms = now_ms;}
static void copy16(uint8_t *to, const uint8_t *from) {for (uint32_t i = 0; i < WN8030_AUTH_BYTES; ++i) to[i] = from[i];}

enum wn8030_auth_action wn8030_auth_frame(struct wn8030_auth *a, const Wn8030Frame *f, uint32_t now_ms, int ready)
{
    switch (f->kind) {
    case Wn8030AuthRequest:
        ++a->requests;
        if (!ready) {++a->unanswered; return Wn8030AuthNothing;}
        ++a->gen;                                    /* a token still owed to an earlier round is now stale */
        auth_stage(a, Wn8030AuthSentInit, now_ms);   /* from any stage, Done included: an idle cover asks again */
        ++a->rounds;
        return Wn8030AuthSendInit;
    case Wn8030AuthInit:
        if (a->stage != Wn8030AuthSentInit || !f->uid) return Wn8030AuthNothing;
        copy16(a->uid, f->uid);
        auth_stage(a, Wn8030AuthSentChallenge, now_ms);
        return Wn8030AuthSendS3t1;
    case Wn8030AuthChallenge:
        if (a->stage != Wn8030AuthSentChallenge || !f->challenge) return Wn8030AuthNothing;
        copy16(a->challenge, f->challenge);
        auth_stage(a, Wn8030AuthWaitingToken, now_ms);
        return Wn8030AuthAskToken;
    default: return Wn8030AuthNothing;
    }
}

enum wn8030_auth_action wn8030_auth_token(struct wn8030_auth *a, uint32_t gen, int status, const uint8_t token[WN8030_AUTH_BYTES], uint32_t now_ms)
{
    if (gen != a->gen || a->stage != Wn8030AuthWaitingToken) {++a->stale; return Wn8030AuthNothing;}
    if (status != 0 || !token) {++a->failed; auth_stage(a, Wn8030AuthIdle, now_ms); return Wn8030AuthNothing;}
    copy16(a->token, token);
    return Wn8030AuthSendToken;
}

void wn8030_auth_sent_token(struct wn8030_auth *a, uint32_t now_ms) {auth_stage(a, Wn8030AuthDone, now_ms); ++a->done;}
void wn8030_auth_reset(struct wn8030_auth *a) {++a->gen; a->stage = Wn8030AuthIdle;}

void wn8030_auth_tick(struct wn8030_auth *a, uint32_t now_ms)
{
    /* Unsigned: the count may wrap. */
    if (a->stage == Wn8030AuthIdle || a->stage == Wn8030AuthDone || now_ms - a->since_ms < WN8030_AUTH_TIMEOUT_MS) return;
    a->stage = Wn8030AuthIdle;
    ++a->gen;
    ++a->timeouts;
}

int wn8030_image_check(const uint8_t *image, uint32_t size, uint32_t *code_size)
{
    static const char magic[7] = {'N', 'A', 'N', 'O', ' ', 'I', 'C'};
    if (!image || size < WN8030_IMAGE_MIN) return -1;
    const uint8_t *h = image + WN8030_IMAGE_HEADER;
    for (unsigned i = 0; i < sizeof magic; ++i) if (h[i] != (uint8_t)magic[i]) return -2;
    const uint32_t code = le32(h + 48);
    if (!code || code > size - WN8030_IMAGE_CODE) return -3;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < code; ++i) sum += image[WN8030_IMAGE_CODE + i];
    if (sum != le32(h + 52)) return -4;
    if (code_size) *code_size = code;
    return 0;
}

uint32_t wn8030_header_command(uint8_t out[1 + WN8030_HEADER_COMMAND_BYTES], const uint8_t *image, uint32_t code_size)
{
    const uint8_t *h = image + WN8030_IMAGE_HEADER;
    uint8_t *c = out + 1;
    out[0] = WN8030_REG_WRITE;
    zero(c, WN8030_HEADER_COMMAND_BYTES);
    c[0] = 0x06;
    for (unsigned i = 0; i < 7; ++i) c[1 + i] = h[i];
    put_le16(c + 8, 0x8140);                  /* the chip id the boot ROM expects */
    put_le32(c + 10, 0x2345);                 /* code source */
    put_le32(c + 14, 0x40);                   /* code destination */
    put_le32(c + 18, code_size);
    for (unsigned i = 0; i < 4; ++i) c[22 + i] = h[21 + i];   /* entry point */
    for (unsigned i = 0; i < 4; ++i) c[26 + i] = h[25 + i];   /* product and vendor id */
    c[30] = h[29]; c[31] = h[30];             /* version */
    put_le32(c + 53, wn8030_sum32(image + WN8030_IMAGE_CODE, code_size));
    c[64] = wn8030_sum8(c + 1, 63);
    return 1 + WN8030_HEADER_COMMAND_BYTES;
}

uint32_t wn8030_data_command(uint8_t out[1 + WN8030_DATA_COMMAND_BYTES], const uint8_t *image, uint32_t code_size, uint32_t offset,
                             uint32_t *next)
{
    if (offset >= code_size) return 0;
    const uint32_t n = code_size - offset < WN8030_DATA_CHUNK ? code_size - offset : WN8030_DATA_CHUNK;
    uint8_t *c = out + 1;
    out[0] = WN8030_REG_WRITE;
    zero(c, WN8030_DATA_COMMAND_BYTES);
    c[0] = 0x07;
    put_be32(c + 1, offset);
    put_be32(c + 5, n);
    for (uint32_t i = 0; i < n; ++i) c[9 + i] = image[WN8030_IMAGE_CODE + offset + i];
    if (next) *next = offset + n;
    return 1 + WN8030_DATA_COMMAND_BYTES;
}

int wn8030_parse(const uint8_t frame[WN8030_FRAME_BYTES], Wn8030Frame *out)
{
    zero((uint8_t *)out, sizeof *out);
    out->attached = -1;
    if (frame[0] != 0x57 || !frame[2]) return out->kind = Wn8030Invalid;
    out->report = frame + 3;
    switch (frame[3]) {
    case WN8030_KEYBOARD_ID: out->length = WN8030_KEYBOARD_REPORT; return out->kind = Wn8030Keyboard;
    case WN8030_CONSUMER_ID: out->length = WN8030_CONSUMER_REPORT; return out->kind = Wn8030Consumer;
    case WN8030_TOUCHPAD_ID: out->length = WN8030_TOUCHPAD_REPORT; return out->kind = Wn8030Touchpad;
    case 0x22: case 0x23: case 0x24: break;
    default: out->report = 0; return out->kind = Wn8030Other;
    }
    out->report = 0;
    if (frame[5] != 0x38 || frame[6] != 0x80) return out->kind = Wn8030Other;
    switch (frame[7]) {
    case 0x64:
        if (frame[8] != 0x06) return out->kind = Wn8030Other;
        /* 12-bit samples left-aligned in little-endian 16-bit words; the cover's y and z point the other way than the tablet's. */
        out->x = sext12((uint32_t)frame[10] << 4 | frame[9] >> 4);
        out->y = (int16_t)-sext12((uint32_t)frame[12] << 4 | frame[11] >> 4);
        out->z = (int16_t)-sext12((uint32_t)frame[14] << 4 | frame[13] >> 4);
        return out->kind = Wn8030Accel;
    case 0xa2:
        out->attached = (frame[12] & 3) == 3 ? 1 : (frame[12] & 3) == 0 ? 0 : -1;
        return out->kind = Wn8030Attach;
    case 0x24: out->auth_param = frame[9]; return out->kind = Wn8030AuthRequest;
    case 0x31: out->uid = frame + 11; return out->kind = Wn8030AuthInit;
    case 0x32: out->challenge = frame + 25; return out->kind = Wn8030AuthChallenge;
    default: return out->kind = Wn8030Other;
    }
}

void wn8030_release_reports(uint8_t keyboard[WN8030_KEYBOARD_REPORT], uint8_t consumer[WN8030_CONSUMER_REPORT],
                            uint8_t touchpad[WN8030_TOUCHPAD_REPORT])
{
    zero(keyboard, WN8030_KEYBOARD_REPORT); keyboard[0] = WN8030_KEYBOARD_ID;
    zero(consumer, WN8030_CONSUMER_REPORT); consumer[0] = WN8030_CONSUMER_ID;
    zero(touchpad, WN8030_TOUCHPAD_REPORT); touchpad[0] = WN8030_TOUCHPAD_ID;
}

struct wn8030_census native_keyboard_census = {.palm_x = {-1, -1}, .palm_y = {-1, -1}};

void wn8030_touchpad_census(struct wn8030_census *census, const uint8_t in[WN8030_TOUCHPAD_REPORT])
{
    uint32_t confident = 0, palms = 0, mask = 0, beyond = 0;
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) {
        const uint8_t *p = in + 2 + 6 * f;
        if (!(p[0] & 1u)) continue;
        if (f >= in[WN8030_TOUCHPAD_REPORT - 1]) beyond = 1;
        if (p[0] & 4u) ++confident;
        else {++palms; mask |= 1u << f;}
    }
    ++census->reports;
    census->beyond += beyond;
    if (in[WN8030_TOUCHPAD_REPORT - 1] > WN8030_TOUCHPAD_FINGERS) ++census->more;
    if (!palms) {
        if (confident) ++census->fingers;
        else ++census->idle;
        census->last_palms = 0;
        return;
    }
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) {
        if (!(mask & 1u << f)) continue;
        const uint8_t *p = in + 2 + 6 * f;
        const uint16_t x = (uint16_t)(p[2] | p[3] << 8), y = (uint16_t)(p[4] | p[5] << 8);
        if (census->palm_x[0] < 0 || x < census->palm_x[0]) census->palm_x[0] = x;
        if (x > census->palm_x[1]) census->palm_x[1] = x;
        if (census->palm_y[0] < 0 || y < census->palm_y[0]) census->palm_y[0] = y;
        if (y > census->palm_y[1]) census->palm_y[1] = y;
        if (!confident && (census->last_palms & 1u << f) && census->last_id[f] == p[1]) {
            ++census->palm_pairs;
            census->palm_travel += (uint32_t)(x > census->last_x[f] ? x - census->last_x[f] : census->last_x[f] - x) +
                                   (uint32_t)(y > census->last_y[f] ? y - census->last_y[f] : census->last_y[f] - y);
        }
        census->last_id[f] = p[1]; census->last_x[f] = x; census->last_y[f] = y;
    }
    if (confident) {
        ++census->mixed;
        census->last_palms = 0;
        return;
    }
    census->last_palms = (uint8_t)mask;
    ++census->palms[palms - 1];
    uint32_t nth = 0;
    for (uint32_t k = 0; k < WN8030_TOUCHPAD_FINGERS; ++k) nth += census->palms[k];
    if (census->samples < WN8030_PALM_SAMPLES && nth == 1u << (2 * census->samples)) {
        uint8_t *kept = census->sample[census->samples++];
        for (uint32_t i = 0; i < WN8030_TOUCHPAD_REPORT; ++i) kept[i] = in[i];
    }
}

/* 1: a report's only touching contact is kept although the controller gives it no confidence. On macOS the controller marks
 * every contact that way for 3 to 28 s at first use and the pointer did not move; the cause is not known, so this stands in for
 * it: a single contact is taken as the finger, and two or more without confidence are still lifted as resting hands. */
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
int wn8030_mac_layout = 1;
#else
int wn8030_mac_layout = 0;
#endif

void wn8030_keyboard_report(const uint8_t in[WN8030_KEYBOARD_REPORT], uint8_t out[WN8030_KEYBOARD_REPORT])
{
    for (uint32_t i = 0; i < WN8030_KEYBOARD_REPORT; ++i) out[i] = in[i];
    if (!wn8030_mac_layout || out[0] != WN8030_KEYBOARD_ID) return;
    const uint8_t m = out[1];
    uint8_t nm = (uint8_t)(m & (0x01u | 0x02u | 0x20u));
    if (m & 0x04u) nm |= 0x08u;
    if (m & 0x08u) nm |= 0x04u;
    if (m & 0x40u) nm |= 0x80u;
    if (m & (0x10u | 0x80u)) nm |= 0x40u;
    unsigned w = 3;
    for (unsigned r = 3; r < WN8030_KEYBOARD_REPORT; ++r) {
        if (out[r] == 0x65u) {
            nm |= 0x40u;
        } else {
            out[w++] = out[r];
        }
    }
    while (w < WN8030_KEYBOARD_REPORT) out[w++] = 0;
    out[1] = nm;
}

int wn8030_keep_lone_contact = 1;

unsigned wn8030_touchpad_report(const uint8_t in[WN8030_TOUCHPAD_REPORT], uint8_t out[WN8030_TOUCHPAD_REPORT])
{
    unsigned lifted = 0, touching = 0;
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) if (in[2 + 6 * f] & 1u) ++touching;
    wn8030_touchpad_census(&native_keyboard_census, in);
    for (uint32_t i = 0; i < WN8030_TOUCHPAD_REPORT; ++i) out[i] = in[i];
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) {
        uint8_t *p = out + 2 + 6 * f;
        uint32_t y = (uint32_t)p[4] | (uint32_t)p[5] << 8;
        if (y > WN8030_TOUCHPAD_Y_MAX) y = WN8030_TOUCHPAD_Y_MAX;
        put_le16(p + 4, WN8030_TOUCHPAD_Y_MAX - y);
        if ((p[0] & 1u) && !(p[0] & 4u)) {
            if (wn8030_keep_lone_contact && touching == 1) {
                p[0] |= 4u;
            } else {
                p[0] = (uint8_t)(p[0] & ~3u);
                ++lifted;
            }
        }
    }
    return lifted;
}

unsigned wn8030_gap_bucket(uint32_t ms)
{
    static const uint32_t below[WN8030_GAP_BUCKETS - 1] = {10, 20, 30, 45, 60, 100, 250};
    unsigned bucket = 0;
    while (bucket < WN8030_GAP_BUCKETS - 1 && ms >= below[bucket]) ++bucket;
    return bucket;
}

static uint32_t mt_next_ts21(struct wn8030_mt *state, uint32_t target_ms)
{
    if (!state->ts_started) {
        state->ts_started = 1;
        state->last_ts21 = target_ms;
    } else if ((int32_t)(target_ms - state->last_ts21) <= 0) {
        state->last_ts21 += 1u;
    } else {
        state->last_ts21 = target_ms;
    }
    return state->last_ts21 & 0x1fffffu;
}

static void mt_pack_header(uint8_t out[4], uint8_t button, uint32_t ts21)
{
    const uint32_t hdr = ((uint32_t)(button & 1u)) | ((ts21 & 0x1fffffu) << 3);
    out[0] = WN8030_MT_ID;
    out[1] = (uint8_t)(hdr & 0xffu);
    out[2] = (uint8_t)((hdr >> 8) & 0xffu);
    out[3] = (uint8_t)((hdr >> 16) & 0xffu);
}

static void mt_pack_contact(uint8_t c[9], uint16_t x, uint16_t y, uint8_t cstate, uint8_t pressure, uint8_t slot_id)
{
    const uint32_t cx = x > WN8030_TOUCHPAD_X_MAX ? WN8030_TOUCHPAD_X_MAX : x;
    const uint32_t cy = y > WN8030_TOUCHPAD_Y_MAX ? WN8030_TOUCHPAD_Y_MAX : y;
    const int32_t raw_x = (int32_t)((cx * 4674u + 1523u) / 3047u) - 2337;
    const int32_t raw_y = (int32_t)((cy * 2775u + 1015u) / 2031u) - 2500;
    const uint32_t ux = (uint32_t)raw_x & 0x1fffu;
    const uint32_t uy = (uint32_t)raw_y & 0x1fffu;
    c[0] = (uint8_t)(ux & 0xffu);
    c[1] = (uint8_t)(((ux >> 8) & 0x1fu) | ((uy & 0x07u) << 5));
    c[2] = (uint8_t)((uy >> 3) & 0xffu);
    c[3] = (uint8_t)(((uy >> 11) & 0x03u) | (2u << 2) | (((uint32_t)cstate & 0x07u) << 5));
    if (cstate == 7u) {
        c[4] = 0; c[5] = 0; c[6] = 0; c[7] = 0;
    } else {
        c[4] = 100u; c[5] = 100u; c[6] = 30u; c[7] = pressure;
    }
    /* Bits 5..7 are the angle, 4 for none (Linux hid-magicmouse reads (tdata[8] >> 5) - 4); bit 4 stays clear. */
    c[8] = (uint8_t)((slot_id & 0x0fu) | (4u << 5));
}

static void mt_stage_add(struct wn8030_mt_finger *list, uint8_t *count, uint8_t id, uint16_t x, uint16_t y)
{
    for (uint8_t i = 0; i < *count; ++i) {
        if (list[i].contact_id == id) {
            list[i].x = x;
            list[i].y = y;
            return;
        }
    }
    if (*count < WN8030_MT_MAX_FINGERS) {
        list[*count].contact_id = id;
        list[*count].x = x;
        list[*count].y = y;
        ++(*count);
    }
}

static void mt_commit_frame(struct wn8030_mt *state, const struct wn8030_mt_finger *fingers, uint8_t nfingers,
                            uint8_t raw_buttons, uint32_t frame_ms, struct wn8030_mt_batch *out)
{
    const uint8_t button = (raw_buttons & 3u) ? 1u : 0u;
    const int had_fingers = state->fingers_down != 0;
    const int paused = had_fingers && (frame_ms - state->at_ms > WN8030_POINTER_GAP_MS);
    if (had_fingers) ++state->gaps[wn8030_gap_bucket(frame_ms - state->at_ms)];
    state->at_ms = frame_ms;

    uint8_t matched_slot[WN8030_MT_SLOTS] = {0};
    uint8_t retired_slot[WN8030_MT_SLOTS] = {0};
    int finger_slot[WN8030_MT_MAX_FINGERS];
    for (uint8_t i = 0; i < nfingers; ++i) finger_slot[i] = -1;

    for (uint8_t i = 0; i < nfingers; ++i) {
        for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
            if (!state->slots[s].active || matched_slot[s] || retired_slot[s]) continue;
            if (state->slots[s].contact_id != fingers[i].contact_id) continue;
            const int32_t dx = (int32_t)fingers[i].x - (int32_t)state->slots[s].x;
            const int32_t dy = (int32_t)fingers[i].y - (int32_t)state->slots[s].y;
            const int32_t dist = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            if (paused && dist > WN8030_MT_JUMP_COUNTS) {
                retired_slot[s] = 1;
                ++state->restarts;
            } else {
                matched_slot[s] = 1;
                finger_slot[i] = (int)s;
            }
            break;
        }
    }
    for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
        if (state->slots[s].active && !matched_slot[s]) retired_slot[s] = 1;
    }

    uint16_t used_mask = 0;
    for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
        if (matched_slot[s] || retired_slot[s]) used_mask |= (uint16_t)(1u << s);
    }

    if (out->count >= WN8030_MT_MAX_OUT) return;
    uint8_t *frame = out->data[out->count];
    unsigned nrecords = 0;
    int had_retired = 0;

    for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
        if (!retired_slot[s]) continue;
        mt_pack_contact(frame + 4 + 9 * nrecords, state->slots[s].x, state->slots[s].y, 7u, 0u, (uint8_t)(s + 1u));
        ++nrecords;
        had_retired = 1;
        state->slots[s].active = 0;
        state->slots[s].touching = 0;
    }

    int primary_assigned = 0;
    for (uint8_t i = 0; i < nfingers; ++i) {
        int slot = finger_slot[i];
        uint8_t cstate = 4u;
        if (slot < 0) {
            /* MultitouchSupport ends a path only after a frame without its slot (mt_CleanupOldPaths): a slot the last frame
             * lifted waits one frame, unless no other slot is free. */
            for (unsigned pass = 0; pass < 2 && slot < 0; ++pass) {
                const uint16_t avoid = (uint16_t)(used_mask | (pass ? 0u : state->retired_last));
                for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
                    if (!(avoid & (uint16_t)(1u << s))) {
                        slot = (int)s;
                        used_mask |= (uint16_t)(1u << s);
                        break;
                    }
                }
            }
            if (slot < 0) continue;
            cstate = 3u;
            state->slots[slot].active = 1;
            state->slots[slot].contact_id = fingers[i].contact_id;
        }
        state->slots[slot].touching = 1;
        state->slots[slot].x = fingers[i].x;
        state->slots[slot].y = fingers[i].y;
        const uint8_t pressure = (button && !primary_assigned) ? 100u : 10u;
        primary_assigned = 1;
        mt_pack_contact(frame + 4 + 9 * nrecords, fingers[i].x, fingers[i].y, cstate, pressure, (uint8_t)(slot + 1));
        ++nrecords;
    }

    unsigned active_now = 0;
    for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
        if (state->slots[s].active) ++active_now;
    }
    state->fingers_down = (uint8_t)active_now;

    if (nrecords == 0 && button == state->buttons) return;
    state->buttons = button;
    uint16_t retired_mask = 0;
    for (unsigned s = 0; s < WN8030_MT_SLOTS; ++s) {
        if (retired_slot[s]) retired_mask |= (uint16_t)(1u << s);
    }
    state->retired_last = retired_mask;

    mt_pack_header(frame, button, mt_next_ts21(state, frame_ms));
    out->length[out->count] = 4u + 9u * nrecords;
    ++out->count;
    ++state->sent;

    if (had_retired && active_now == 0 && button == 0 && out->count < WN8030_MT_MAX_OUT) {
        uint8_t *empty = out->data[out->count];
        mt_pack_header(empty, 0u, mt_next_ts21(state, state->last_ts21 + 1u));
        out->length[out->count] = 4u;
        ++out->count;
        ++state->sent;
        state->retired_last = 0;   /* the empty frame lacks every slot */
    }
}

unsigned wn8030_mt_report(struct wn8030_mt *state, const uint8_t touchpad[WN8030_TOUCHPAD_REPORT], uint32_t now_ms,
                          struct wn8030_mt_batch *out)
{
    if (!out) return 0;
    out->count = 0;
    if (!state || !touchpad || touchpad[0] != WN8030_TOUCHPAD_ID) return 0;

    ++state->reports;
    const uint8_t raw_buttons = touchpad[1];
    const uint8_t count = touchpad[WN8030_TOUCHPAD_REPORT - 1];
    if (count > WN8030_TOUCHPAD_FINGERS) ++state->wide;

    struct wn8030_mt_finger pkt[WN8030_TOUCHPAD_FINGERS];
    uint8_t pkt_n = 0;
    for (uint32_t f = 0; f < WN8030_TOUCHPAD_FINGERS; ++f) {
        const uint8_t *p = touchpad + 2 + 6 * f;
        if (!(p[0] & 1u)) continue;
        mt_stage_add(pkt, &pkt_n, p[1], (uint16_t)(p[2] | p[3] << 8), (uint16_t)(p[4] | p[5] << 8));
    }

    if (state->staged_packets_left > 0) {
        if (count == 0 && pkt_n > 0 && now_ms - state->staged_at_ms <= WN8030_MT_STAGE_TIMEOUT_MS) {
            state->staged_buttons |= raw_buttons;
            for (uint8_t i = 0; i < pkt_n; ++i) {
                mt_stage_add(state->staged, &state->staged_count, pkt[i].contact_id, pkt[i].x, pkt[i].y);
            }
            --state->staged_packets_left;
            if (state->staged_packets_left == 0) {
                mt_commit_frame(state, state->staged, state->staged_count, state->staged_buttons, now_ms, out);
                state->staged_count = 0;
                state->staged_buttons = 0;
            }
            return out->count;
        }
        state->staged_packets_left = 0;
        mt_commit_frame(state, state->staged, state->staged_count, state->staged_buttons, state->staged_at_ms, out);
        state->staged_count = 0;
        state->staged_buttons = 0;
    }

    if (count == 0 && pkt_n > 0) return out->count;

    if (count > WN8030_TOUCHPAD_FINGERS && pkt_n > 0) {
        const uint8_t capped = count > WN8030_MT_MAX_FINGERS ? WN8030_MT_MAX_FINGERS : count;
        state->staged_count = 0;
        for (uint8_t i = 0; i < pkt_n; ++i) {
            mt_stage_add(state->staged, &state->staged_count, pkt[i].contact_id, pkt[i].x, pkt[i].y);
        }
        state->staged_buttons = raw_buttons;
        state->staged_at_ms = now_ms;
        state->staged_packets_left = (uint8_t)((capped - 1u) / WN8030_TOUCHPAD_FINGERS);
        return out->count;
    }

    mt_commit_frame(state, pkt, pkt_n, raw_buttons, now_ms, out);
    return out->count;
}
