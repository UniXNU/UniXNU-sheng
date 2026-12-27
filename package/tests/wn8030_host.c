// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the WN8030 keyboard controller codec (package/Wn8030.c). With a firmware path argument, the image's header and data
// commands are also printed as hex lines for scripts/check-wn8030-host.py to compare with its own encoding.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../Wn8030.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void hex(const char *tag, const uint8_t *p, uint32_t n)
{
    printf("%s ", tag);
    for (uint32_t i = 0; i < n; ++i) printf("%02x", p[i]);
    printf("\n");
}

static uint8_t *load(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc((size_t)n);
    if (!p || fread(p, 1, (size_t)n, f) != (size_t)n) {fclose(f); free(p); return NULL;}
    fclose(f);
    *size = (uint32_t)n;
    return p;
}

/* A touchpad report with n fingers pressed (slots 0..n-1, state 7) and the contact count `count`. */
static void swipe_report(uint8_t r[21], uint8_t count, unsigned n, const uint16_t x[], const uint16_t y[], const uint8_t id[])
{
    memset(r, 0, WN8030_TOUCHPAD_REPORT);
    r[0] = WN8030_TOUCHPAD_ID;
    for (unsigned f = 0; f < n; ++f) {
        uint8_t *p = r + 2 + 6 * f;
        p[0] = 7; p[1] = id[f];
        p[2] = (uint8_t)x[f]; p[3] = (uint8_t)(x[f] >> 8);
        p[4] = (uint8_t)y[f]; p[5] = (uint8_t)(y[f] >> 8);
    }
    r[20] = count;
}

struct v7_contact {
    int32_t mt_x, mt_y;
    uint8_t finger, state, major, minor, size, pressure, slot_id, flags, orientation;
};

struct v7_frame {
    uint8_t button, flags;
    uint32_t ts21;
    unsigned count;
    struct v7_contact c[15];
};

static int unpack_v7(const uint8_t *buf, uint32_t len, struct v7_frame *out)
{
    memset(out, 0, sizeof *out);
    if (len < 4 || buf[0] != 0x31 || (len - 4) % 9 != 0) return 0;
    const unsigned n = (len - 4) / 9;
    if (n > 15) return 0;
    const uint32_t hdr = (uint32_t)buf[1] | (uint32_t)buf[2] << 8 | (uint32_t)buf[3] << 16;
    out->button = (uint8_t)(hdr & 1u);
    out->flags = (uint8_t)((hdr >> 1) & 3u);
    out->ts21 = (hdr >> 3) & 0x1fffffu;
    out->count = n;
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t *p = buf + 4 + 9 * i;
        const uint32_t ux = (uint32_t)p[0] | ((uint32_t)(p[1] & 0x1fu) << 8);
        const uint32_t uy = ((uint32_t)(p[1] >> 5) & 0x07u) | ((uint32_t)p[2] << 3) | ((uint32_t)(p[3] & 0x03u) << 11);
        const int32_t sx = ux & 0x1000u ? (int32_t)ux - 0x2000 : (int32_t)ux;
        const int32_t sy = uy & 0x1000u ? (int32_t)uy - 0x2000 : (int32_t)uy;
        out->c[i].mt_x = sx * 2;
        out->c[i].mt_y = sy * 2 + 5000;
        out->c[i].finger = (uint8_t)((p[3] >> 2) & 0x07u);
        out->c[i].state = (uint8_t)((p[3] >> 5) & 0x07u);
        out->c[i].major = p[4];
        out->c[i].minor = p[5];
        out->c[i].size = p[6];
        out->c[i].pressure = p[7];
        out->c[i].slot_id = (uint8_t)(p[8] & 0x0fu);
        out->c[i].flags = (uint8_t)((p[8] >> 4) & 1u);
        out->c[i].orientation = (uint8_t)(p[8] >> 5);   /* Linux hid-magicmouse: (tdata[8] >> 5) - 4, so 4 is no angle */
    }
    return 1;
}

int main(int argc, char **argv)
{
    uint8_t out[1 + WN8030_DATA_COMMAND_BYTES];

    /* Sums. */
    const uint8_t s[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    CHECK(wn8030_sum8(s, 9) == 45 && wn8030_sum32(s, 8) == 0x04030201u + 0x08070605u && wn8030_sum32(s, 9) == 0x04030201u + 0x08070605u + 9u);

    /* Control commands: register byte, the 66-byte frame, the checksum over bytes 2 .. 7 + length of the frame. */
    const uint8_t on = 1;
    CHECK(wn8030_control(out, WN8030_CMD_TOUCHPAD, &on, 1) == 67);
    const uint8_t touchpad[] = {0x5c, 0x32, 0x00, 0x4e, 0x31, 0x80, 0x38, 0x21, 0x01, 0x01, 0x5a};
    CHECK(memcmp(out, touchpad, sizeof touchpad) == 0);
    for (unsigned i = sizeof touchpad; i < 67; ++i) CHECK(out[i] == 0);
    const uint8_t caps = WN8030_LED_CAPS_ON;
    CHECK(wn8030_control(out, WN8030_CMD_INDICATOR, &caps, 1) == 67 && out[7] == 0x2e && out[9] == 0xfd &&
          out[10] == (uint8_t)(0x4e + 0x31 + 0x80 + 0x38 + 0x2e + 0x01 + 0xfd));
    uint8_t long_payload[58] = {0};
    CHECK(wn8030_control(out, 0x40, long_payload, 57) == 67 && wn8030_control(out, 0x40, long_payload, 58) == 0);
    CHECK(wn8030_control(out, 0x40, NULL, 1) == 0 && wn8030_control(out, WN8030_CMD_KEYBOARD_POWER, &on, 1) == 67 && out[7] == 0x25);

    /* A synthetic image: magic, a code size, the byte sum of the code. */
    static uint8_t image[0xa400];
    memset(image, 0, sizeof image);
    memcpy(image + WN8030_IMAGE_HEADER, "NANO IC", 7);
    const uint32_t code = 0x2000 + 17;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < code; ++i) {image[WN8030_IMAGE_CODE + i] = (uint8_t)(i * 13 + 1); sum += image[WN8030_IMAGE_CODE + i];}
    uint8_t *h = image + WN8030_IMAGE_HEADER;
    h[48] = (uint8_t)code; h[49] = (uint8_t)(code >> 8);
    h[52] = (uint8_t)sum; h[53] = (uint8_t)(sum >> 8); h[54] = (uint8_t)(sum >> 16); h[55] = (uint8_t)(sum >> 24);
    h[21] = 0x44; h[24] = 0x1f; h[25] = 0x4c; h[26] = 0x12; h[27] = 0x06; h[28] = 0x32; h[29] = 37; h[30] = 1;
    uint32_t size = 0;
    CHECK(wn8030_image_check(image, sizeof image, &size) == 0 && size == code);
    CHECK(wn8030_image_check(image, WN8030_IMAGE_MIN - 1, NULL) == -1);
    image[WN8030_IMAGE_HEADER] = 'X'; CHECK(wn8030_image_check(image, sizeof image, NULL) == -2); image[WN8030_IMAGE_HEADER] = 'N';
    h[50] = 1; CHECK(wn8030_image_check(image, sizeof image, NULL) == -3); h[50] = 0;
    image[WN8030_IMAGE_CODE] ^= 1; CHECK(wn8030_image_check(image, sizeof image, NULL) == -4); image[WN8030_IMAGE_CODE] ^= 1;

    CHECK(wn8030_header_command(out, image, code) == 66 && out[0] == 0x5c && out[1] == 0x06 && memcmp(out + 2, "NANO IC", 7) == 0);
    CHECK(out[9] == 0x40 && out[10] == 0x81 && out[11] == 0x45 && out[12] == 0x23 && out[15] == 0x40 && out[19] == (uint8_t)code);
    CHECK(out[23] == 0x44 && out[26] == 0x1f && out[27] == 0x4c && out[29] == 0x06 && out[31] == 37 && out[32] == 1);
    CHECK(out[65] == wn8030_sum8(out + 2, 63));
    const uint32_t sum32 = wn8030_sum32(image + WN8030_IMAGE_CODE, code);
    CHECK(out[54] == (uint8_t)sum32 && out[57] == (uint8_t)(sum32 >> 24));

    /* Data commands: 503 bytes per chunk, offset and size big-endian, the last chunk short, nothing past the end. */
    uint32_t offset = 0, next = 0, chunks = 0, sent = 0;
    while (wn8030_data_command(out, image, code, offset, &next) == 513) {
        const uint32_t n = (uint32_t)out[6] << 24 | (uint32_t)out[7] << 16 | (uint32_t)out[8] << 8 | out[9];
        CHECK(out[0] == 0x5c && out[1] == 0x07 && ((uint32_t)out[2] << 24 | (uint32_t)out[3] << 16 | (uint32_t)out[4] << 8 | out[5]) == offset);
        CHECK(n == (code - offset < 503 ? code - offset : 503) && memcmp(out + 10, image + WN8030_IMAGE_CODE + offset, n) == 0);
        for (uint32_t i = 10 + n; i < 513; ++i) CHECK(out[i] == 0);
        sent += n; offset = next; ++chunks;
    }
    CHECK(sent == code && chunks == (code + 502) / 503 && wn8030_data_command(out, image, code, code, &next) == 0);

    /* Frames. */
    uint8_t frame[WN8030_FRAME_BYTES] = {0};
    Wn8030Frame f;
    CHECK(wn8030_parse(frame, &f) == Wn8030Invalid);
    frame[0] = 0x57; CHECK(wn8030_parse(frame, &f) == Wn8030Invalid);   /* empty */
    frame[2] = 0x0a; frame[3] = 0x05; frame[5] = 0x04;
    CHECK(wn8030_parse(frame, &f) == Wn8030Keyboard && f.report == frame + 3 && f.length == 9 && f.report[2] == 0x04);
    frame[3] = 0x06; CHECK(wn8030_parse(frame, &f) == Wn8030Consumer && f.length == 3);
    frame[3] = 0x19; CHECK(wn8030_parse(frame, &f) == Wn8030Touchpad && f.length == 21);
    frame[3] = 0x33; CHECK(wn8030_parse(frame, &f) == Wn8030Other && !f.report);
    /* Attach state. */
    memset(frame, 0, sizeof frame);
    frame[0] = 0x57; frame[2] = 0x10; frame[3] = 0x24; frame[5] = 0x38; frame[6] = 0x80; frame[7] = 0xa2;
    frame[12] = 0x03; CHECK(wn8030_parse(frame, &f) == Wn8030Attach && f.attached == 1 && !f.report);
    frame[12] = 0x00; CHECK(wn8030_parse(frame, &f) == Wn8030Attach && f.attached == 0);
    frame[12] = 0x01; CHECK(wn8030_parse(frame, &f) == Wn8030Attach && f.attached == -1);
    frame[12] = 0xf3; CHECK(wn8030_parse(frame, &f) == Wn8030Attach && f.attached == 1);
    frame[6] = 0x81; CHECK(wn8030_parse(frame, &f) == Wn8030Other); frame[6] = 0x80;
    frame[7] = 0x24; CHECK(wn8030_parse(frame, &f) == Wn8030AuthRequest);
    frame[7] = 0x31; CHECK(wn8030_parse(frame, &f) == Wn8030AuthInit);
    frame[7] = 0x32; CHECK(wn8030_parse(frame, &f) == Wn8030AuthChallenge);
    /* Accelerometer: x = +256 (1 g), y = -1, z = -2048 in the cover's axes; the tablet's y and z are the negated ones. */
    frame[7] = 0x64; frame[8] = 0x06;
    frame[9] = 0x00; frame[10] = 0x10;      /* 0x100 */
    frame[11] = 0xf0; frame[12] = 0xff;     /* 0xfff = -1 */
    frame[13] = 0x00; frame[14] = 0x80;     /* 0x800 = -2048 */
    CHECK(wn8030_parse(frame, &f) == Wn8030Accel && f.x == 256 && f.y == 1 && f.z == 2048);
    frame[8] = 0x05; CHECK(wn8030_parse(frame, &f) == Wn8030Other);

    uint8_t kb[9], cs[3], tp[21];
    memset(kb, 0xff, sizeof kb); memset(cs, 0xff, sizeof cs); memset(tp, 0xff, sizeof tp);
    wn8030_release_reports(kb, cs, tp);
    CHECK(kb[0] == 5 && cs[0] == 6 && tp[0] == 0x19);
    for (unsigned i = 1; i < 9; ++i) CHECK(!kb[i]);
    for (unsigned i = 1; i < 21; ++i) CHECK(!tp[i]);
    CHECK(!cs[1] && !cs[2]);

    /* Touchpad reports: Y from the other edge, X, ids, buttons and count unchanged; a touching palm goes out lifted. */
    {
        uint8_t in[21] = {0x19, 0x01}, out[21];
        const struct {uint8_t flags, id; uint16_t x, y;} fingers[3] = {{0x07, 3, 100, 0}, {0x03, 4, 3047, 2031}, {0x00, 0, 5, 3000}};
        for (unsigned f = 0; f < 3; ++f) {
            uint8_t *p = in + 2 + 6 * f;
            p[0] = fingers[f].flags; p[1] = fingers[f].id;
            p[2] = (uint8_t)fingers[f].x; p[3] = (uint8_t)(fingers[f].x >> 8);
            p[4] = (uint8_t)fingers[f].y; p[5] = (uint8_t)(fingers[f].y >> 8);
        }
        in[20] = 2;
        CHECK(wn8030_touchpad_report(in, out) == 1);
        CHECK(out[0] == 0x19 && out[1] == 0x01 && out[20] == 2);
        CHECK(out[2] == 0x07 && out[3] == 3 && (out[4] | out[5] << 8) == 100 && (out[6] | out[7] << 8) == 2031);
        CHECK(out[8] == 0x00 && out[9] == 4 && (out[10] | out[11] << 8) == 3047 && (out[12] | out[13] << 8) == 0);   /* palm: lifted */
        CHECK(out[14] == 0x00 && (out[18] | out[19] << 8) == 0);   /* an idle slot past the range clamps to the edge */
        in[8] = 0x06;   /* in range, confident, not touching: unchanged */
        CHECK(wn8030_touchpad_report(in, out) == 0 && out[8] == 0x06);
        for (unsigned y = 0; y <= 2031; ++y) {
            in[6] = (uint8_t)y; in[7] = (uint8_t)(y >> 8);
            wn8030_touchpad_report(in, out);
            CHECK((unsigned)(out[6] | out[7] << 8) == 2031 - y);
        }
    }

    /* The pinned image, when given. */
    if (argc > 1) {
        uint32_t bytes = 0;
        uint8_t *fw = load(argv[1], &bytes);
        CHECK(fw != NULL);
        uint32_t fw_code = 0;
        CHECK(wn8030_image_check(fw, bytes, &fw_code) == 0);
        CHECK(wn8030_header_command(out, fw, fw_code) == 66);
        hex("HEADER", out, 66);
        uint32_t at = 0, after = 0, count = 0;
        while (wn8030_data_command(out, fw, fw_code, at, &after) == 513) {
            if (count == 0 || after == fw_code) hex(count == 0 ? "FIRST" : "LAST", out, 513);
            at = after; ++count;
        }
        printf("CHUNKS %u CODE %u\n", count, fw_code);
        free(fw);
    }
    /* Gap buckets used by ShengTouchpadTiming. */
    CHECK(wn8030_gap_bucket(0) == 0 && wn8030_gap_bucket(9) == 0 && wn8030_gap_bucket(10) == 1 && wn8030_gap_bucket(19) == 1);
    CHECK(wn8030_gap_bucket(20) == 2 && wn8030_gap_bucket(29) == 2 && wn8030_gap_bucket(30) == 3 && wn8030_gap_bucket(44) == 3);
    CHECK(wn8030_gap_bucket(45) == 4 && wn8030_gap_bucket(59) == 4 && wn8030_gap_bucket(60) == 5 && wn8030_gap_bucket(99) == 5);
    CHECK(wn8030_gap_bucket(100) == 6 && wn8030_gap_bucket(249) == 6 && wn8030_gap_bucket(250) == 7);
    CHECK(wn8030_gap_bucket(0xffffffffu) == WN8030_GAP_BUCKETS - 1);
    {   /* The census of the touchpad's reports: contacts with and without confidence, the palms' travel and the kept reports. */
        struct wn8030_census c; memset(&c, 0, sizeof c);
        c.palm_x[0] = c.palm_x[1] = c.palm_y[0] = c.palm_y[1] = -1;
        uint8_t r[WN8030_TOUCHPAD_REPORT], o[WN8030_TOUCHPAD_REPORT];
        memset(r, 0, sizeof r); r[0] = WN8030_TOUCHPAD_ID;
#define CONTACT(i, flags, id, x, y) do {uint8_t *f = r + 2 + 6 * (i); f[0] = (flags); f[1] = (id); f[2] = (uint8_t)(x); f[3] = (uint8_t)((x) >> 8); \
                                        f[4] = (uint8_t)(y); f[5] = (uint8_t)((y) >> 8);} while (0)
        wn8030_touchpad_census(&c, r);
        CHECK(c.reports == 1 && c.idle == 1 && c.palm_x[0] == -1);
        CONTACT(0, 7, 1, 100, 200); r[20] = 1;
        wn8030_touchpad_census(&c, r);
        CHECK(c.fingers == 1 && !c.samples && !c.beyond);
        CONTACT(1, 3, 2, 2962, 40);                          /* a palm beside the finger, in a slot the contact count does not cover */
        wn8030_touchpad_census(&c, r);
        CHECK(c.mixed == 1 && c.palm_x[0] == 2962 && c.palm_x[1] == 2962 && c.palm_y[0] == 40 && !c.palm_pairs && !c.samples);
        CHECK(c.beyond == 1);
        r[20] = 3;
        CONTACT(0, 3, 1, 100, 200);                          /* both without confidence: the first report with palms only is kept */
        wn8030_touchpad_census(&c, r);
        CHECK(c.palms[1] == 1 && c.samples == 1 && memcmp(c.sample[0], r, sizeof r) == 0 && !c.palm_pairs);
        CHECK(c.palm_x[0] == 100 && c.palm_x[1] == 2962 && c.palm_y[0] == 40 && c.palm_y[1] == 200);
        CONTACT(0, 3, 1, 110, 195);                          /* one of them moves 10 + 5, the other lies still */
        wn8030_touchpad_census(&c, r);
        CHECK(c.palms[1] == 2 && c.palm_pairs == 2 && c.palm_travel == 15 && c.samples == 1);
        CONTACT(1, 3, 9, 2962, 40);                          /* another contact in the slot is not a pair */
        wn8030_touchpad_census(&c, r);
        CHECK(c.palms[1] == 3 && c.palm_pairs == 3 && c.palm_travel == 15);
        CONTACT(1, 0, 0, 0, 0);
        wn8030_touchpad_census(&c, r);                       /* the fourth report with palms only is kept as well */
        CHECK(c.palms[0] == 1 && c.palm_pairs == 4 && c.samples == 2 && memcmp(c.sample[1], r, sizeof r) == 0);
        CONTACT(0, 7, 1, 110, 195);                          /* confident again: the next palm starts a new pair */
        wn8030_touchpad_census(&c, r);
        CONTACT(0, 3, 1, 300, 195);
        wn8030_touchpad_census(&c, r);
        CHECK(c.fingers == 2 && c.palms[0] == 2 && c.palm_pairs == 4 && c.palm_travel == 15);
        for (unsigned i = 0; i < 2000; ++i) wn8030_touchpad_census(&c, r);
        CHECK(c.samples == WN8030_PALM_SAMPLES && c.palm_pairs == 2004 && c.palm_travel == 15 && c.reports == 2009);
        CHECK(c.reports == c.idle + c.fingers + c.mixed + c.palms[0] + c.palms[1] + c.palms[2] && c.beyond == 1 && !c.more);
        r[20] = 5;                                           /* five contacts in the frame: a report holds three of them */
        wn8030_touchpad_census(&c, r);
        CHECK(c.more == 1 && c.beyond == 1 && c.reports == 2010);
        r[20] = 3;
        /* wn8030_touchpad_report counts what it is given, before it changes anything. */
        const struct wn8030_census before = native_keyboard_census;
        /* Default wn8030_keep_lone_contact == 1 promotes a single unconfident contact instead of lifting it. */
        CHECK(wn8030_keep_lone_contact == 1);
        CHECK(wn8030_touchpad_report(r, o) == 0 && (o[2] & 4u) && native_keyboard_census.reports == before.reports + 1 &&
              native_keyboard_census.palms[0] == before.palms[0] + 1);
        wn8030_keep_lone_contact = 0;
        CHECK(wn8030_touchpad_report(r, o) == 1 && !(o[2] & 3u));
        wn8030_keep_lone_contact = 1;
#undef CONTACT
    }
    /* Authentication commands: the control layout with 0x4f as frame byte 2. */
    {
        static const uint8_t host_challenge[16] = {0x80, 0x3d, 0x84, 0x36, 0x29, 0x82, 0xde, 0x6a, 0x0e, 0x68, 0x1d, 0x3d, 0x6b, 0x32, 0xa5, 0xa6};
        uint8_t c[1 + WN8030_COMMAND_BYTES], token[16];
        for (unsigned i = 0; i < 16; ++i) token[i] = (uint8_t)(0xc0 + i);
        const uint8_t head[] = {0x5c, 0x32, 0x00, 0x4f, 0x31, 0x80, 0x38};
        CHECK(wn8030_auth_init(c) == 67 && memcmp(c, head, sizeof head) == 0 && c[7] == 0x31 && c[8] == 6 &&
              memcmp(c + 9, "MIAUTH", 6) == 0 && c[15] == wn8030_sum8(c + 3, 12) && c[15] == 0x37);   /* the plain byte sum */
        for (unsigned i = 16; i < 67; ++i) CHECK(c[i] == 0);
        CHECK(wn8030_auth_s3t1(c) == 67 && memcmp(c, head, sizeof head) == 0 && c[7] == 0x32 && c[8] == 20 && c[9] == 0 && c[10] == 0 && c[11] == 0 && c[12] == 2 &&
              memcmp(c + 13, host_challenge, 16) == 0 && c[29] == wn8030_sum8(c + 3, 26));
        for (unsigned i = 30; i < 67; ++i) CHECK(c[i] == 0);
        CHECK(wn8030_auth_s5t1(c, token) == 67 && memcmp(c, head, sizeof head) == 0 && c[7] == 0x33 && c[8] == 16 && memcmp(c + 9, token, 16) == 0 &&
              c[25] == wn8030_sum8(c + 3, 22));
        for (unsigned i = 26; i < 67; ++i) CHECK(c[i] == 0);
    }
    /* Authentication frames parse. */
    {
        uint8_t fr[WN8030_FRAME_BYTES] = {0};
        Wn8030Frame pf;
        fr[0] = 0x57; fr[2] = 0x10; fr[3] = 0x24; fr[5] = 0x38; fr[6] = 0x80; fr[7] = 0x24; fr[9] = 0x64;
        CHECK(wn8030_parse(fr, &pf) == Wn8030AuthRequest && pf.auth_param == 0x64 && !pf.uid && !pf.challenge);
        fr[7] = 0x31; for (unsigned i = 0; i < 16; ++i) fr[11 + i] = (uint8_t)i;
        CHECK(wn8030_parse(fr, &pf) == Wn8030AuthInit && pf.uid == fr + 11 && pf.uid[15] == 15 && !pf.challenge);
        fr[7] = 0x32; for (unsigned i = 0; i < 16; ++i) fr[25 + i] = (uint8_t)(0xa0 + i);
        CHECK(wn8030_parse(fr, &pf) == Wn8030AuthChallenge && pf.challenge == fr + 25 && pf.challenge[0] == 0xa0 && pf.challenge[15] == 0xaf && !pf.uid);
    }
    /* The handshake. */
    {
        uint8_t uid[16], chal[16], tok[16];
        Wn8030Frame req, init, ch;
        for (unsigned i = 0; i < 16; ++i) {uid[i] = (uint8_t)i; chal[i] = (uint8_t)(0xa0 + i); tok[i] = (uint8_t)(0x50 + i);}
        req = (Wn8030Frame){.kind = Wn8030AuthRequest, .auth_param = 0x64};
        init = (Wn8030Frame){.kind = Wn8030AuthInit, .uid = uid};
        ch = (Wn8030Frame){.kind = Wn8030AuthChallenge, .challenge = chal};
        struct wn8030_auth a;
        memset(&a, 0, sizeof a);
        /* a full round */
        CHECK(wn8030_auth_frame(&a, &req, 100, 1) == Wn8030AuthSendInit && a.stage == Wn8030AuthSentInit && a.requests == 1 && a.rounds == 1 && a.since_ms == 100);
        CHECK(wn8030_auth_frame(&a, &init, 110, 1) == Wn8030AuthSendS3t1 && a.stage == Wn8030AuthSentChallenge && memcmp(a.uid, uid, 16) == 0);
        CHECK(wn8030_auth_frame(&a, &ch, 120, 1) == Wn8030AuthAskToken && a.stage == Wn8030AuthWaitingToken && memcmp(a.challenge, chal, 16) == 0);
        CHECK(wn8030_auth_token(&a, a.gen, 0, tok, 130) == Wn8030AuthSendToken && memcmp(a.token, tok, 16) == 0);
        wn8030_auth_sent_token(&a, 140);
        CHECK(a.stage == Wn8030AuthDone && a.done == 1);
        /* an idle cover asks again */
        CHECK(wn8030_auth_frame(&a, &req, 60000, 1) == Wn8030AuthSendInit && a.rounds == 2 && a.stage == Wn8030AuthSentInit && a.requests == 2);
        /* a request restarts a round in any stage */
        CHECK(wn8030_auth_frame(&a, &init, 60010, 1) == Wn8030AuthSendS3t1);
        CHECK(wn8030_auth_frame(&a, &req, 60020, 1) == Wn8030AuthSendInit && a.rounds == 3 && a.stage == Wn8030AuthSentInit);
        /* out of order frames are ignored */
        wn8030_auth_reset(&a);
        CHECK(a.stage == Wn8030AuthIdle && wn8030_auth_frame(&a, &init, 1, 1) == Wn8030AuthNothing && wn8030_auth_frame(&a, &ch, 1, 1) == Wn8030AuthNothing && a.stage == Wn8030AuthIdle);
        CHECK(wn8030_auth_frame(&a, &req, 2, 1) == Wn8030AuthSendInit);
        CHECK(wn8030_auth_frame(&a, &ch, 3, 1) == Wn8030AuthNothing && a.stage == Wn8030AuthSentInit);
        CHECK(wn8030_auth_frame(&a, &init, 4, 1) == Wn8030AuthSendS3t1);
        CHECK(wn8030_auth_frame(&a, &init, 5, 1) == Wn8030AuthNothing && a.stage == Wn8030AuthSentChallenge);
        CHECK(wn8030_auth_frame(&a, &(Wn8030Frame){.kind = Wn8030Keyboard}, 6, 1) == Wn8030AuthNothing && a.stage == Wn8030AuthSentChallenge);
        /* not ready: no answer, the next request completes */
        memset(&a, 0, sizeof a);
        CHECK(wn8030_auth_frame(&a, &req, 10, 0) == Wn8030AuthNothing && a.unanswered == 1 && a.requests == 1 && a.rounds == 0 && a.stage == Wn8030AuthIdle);
        CHECK(wn8030_auth_frame(&a, &req, 20, 0) == Wn8030AuthNothing && a.unanswered == 2);
        CHECK(wn8030_auth_frame(&a, &req, 30, 1) == Wn8030AuthSendInit && a.unanswered == 2 && a.rounds == 1);
        CHECK(wn8030_auth_frame(&a, &init, 31, 1) == Wn8030AuthSendS3t1 && wn8030_auth_frame(&a, &ch, 32, 1) == Wn8030AuthAskToken);
        CHECK(wn8030_auth_token(&a, a.gen, 0, tok, 33) == Wn8030AuthSendToken);
        wn8030_auth_sent_token(&a, 34);
        CHECK(a.done == 1 && a.stage == Wn8030AuthDone);
        /* a detach drops the token in flight */
        memset(&a, 0, sizeof a);
        wn8030_auth_frame(&a, &req, 0, 1); wn8030_auth_frame(&a, &init, 1, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 2, 1) == Wn8030AuthAskToken);
        const uint32_t old = a.gen;
        wn8030_auth_reset(&a);
        CHECK(a.gen == old + 1 && a.stage == Wn8030AuthIdle);
        CHECK(wn8030_auth_token(&a, old, 0, tok, 3) == Wn8030AuthNothing && a.stale == 1 && a.stage == Wn8030AuthIdle);
        /* a stuck round times out */
        wn8030_auth_frame(&a, &req, 1000, 1); wn8030_auth_frame(&a, &init, 1001, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 1002, 1) == Wn8030AuthAskToken);
        const uint32_t gen = a.gen;
        wn8030_auth_tick(&a, 1002 + 4999);
        CHECK(a.stage == Wn8030AuthWaitingToken && a.timeouts == 0);
        wn8030_auth_tick(&a, 1002 + 5000);
        CHECK(a.stage == Wn8030AuthIdle && a.timeouts == 1);
        CHECK(wn8030_auth_token(&a, gen, 0, tok, 7000) == Wn8030AuthNothing && a.stage == Wn8030AuthIdle);
        wn8030_auth_tick(&a, 99999);
        CHECK(a.timeouts == 1);                                   /* Idle and Done never time out */
        /* the timeout counts from the stage's start, across a wrapped clock */
        wn8030_auth_frame(&a, &req, 0xfffffff0u, 1);
        wn8030_auth_tick(&a, 0xfffffff0u + 4999u);
        CHECK(a.stage == Wn8030AuthSentInit);
        wn8030_auth_tick(&a, 0xfffffff0u + 5000u);
        CHECK(a.stage == Wn8030AuthIdle && a.timeouts == 2);
        /* a failed token */
        const uint32_t stale_before = a.stale;
        wn8030_auth_frame(&a, &req, 10, 1); wn8030_auth_frame(&a, &init, 11, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 12, 1) == Wn8030AuthAskToken);
        CHECK(wn8030_auth_token(&a, a.gen, -5, tok, 13) == Wn8030AuthNothing && a.stage == Wn8030AuthIdle);
        CHECK(a.failed == 1 && a.stale == stale_before);
        /* a token from an abandoned round is dropped */
        memset(&a, 0, sizeof a);
        wn8030_auth_frame(&a, &req, 0, 1); wn8030_auth_frame(&a, &init, 1, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 2, 1) == Wn8030AuthAskToken);
        const uint32_t g1 = a.gen;
        wn8030_auth_frame(&a, &req, 3, 1); wn8030_auth_frame(&a, &init, 4, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 5, 1) == Wn8030AuthAskToken && a.gen != g1);
        CHECK(wn8030_auth_token(&a, g1, 0, tok, 6) == Wn8030AuthNothing && a.stale == 1);
        CHECK(wn8030_auth_token(&a, a.gen, 0, tok, 7) == Wn8030AuthSendToken);
        /* the same after a timeout */
        memset(&a, 0, sizeof a);
        wn8030_auth_frame(&a, &req, 0, 1); wn8030_auth_frame(&a, &init, 1, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 2, 1) == Wn8030AuthAskToken);
        const uint32_t g2 = a.gen;
        wn8030_auth_tick(&a, 2 + 5000);
        CHECK(a.stage == Wn8030AuthIdle && a.gen != g2);
        wn8030_auth_frame(&a, &req, 6000, 1); wn8030_auth_frame(&a, &init, 6001, 1);
        CHECK(wn8030_auth_frame(&a, &ch, 6002, 1) == Wn8030AuthAskToken);
        CHECK(wn8030_auth_token(&a, g2, 0, tok, 6003) == Wn8030AuthNothing && a.stale == 1);
        CHECK(wn8030_auth_token(&a, a.gen, 0, tok, 6004) == Wn8030AuthSendToken);
    }
    /* Apple MTCompactV7 (0x31) multi-packet assembler and 1..15 slot state machine. */
    {
        struct wn8030_mt mt;
        struct wn8030_mt_batch b;
        struct v7_frame f0, f1, f2;
        uint8_t r[WN8030_TOUCHPAD_REPORT];

        /* 1. Four-corner extrema, center mapping, and out-of-range contact_id (0, 200) -> slot_id in [1, 15]. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t xs[3] = {0, 3047, 1523}, ys[3] = {0, 2031, 1015};
            const uint8_t ids[3] = {0, 200, 7};
            swipe_report(r, 3, 3, xs, ys, ids);
            CHECK(wn8030_mt_report(&mt, r, 1000, &b) == 1 && b.count == 1 && b.length[0] == 4 + 3 * 9);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 3 && f0.button == 0 && f0.flags == 0 && f0.ts21 == 1000);
            CHECK(f0.c[0].mt_x == -4674 && f0.c[0].mt_y == 0);
            CHECK(f0.c[1].mt_x == 4674 && f0.c[1].mt_y == 5550);
            CHECK(f0.c[2].mt_x >= -2 && f0.c[2].mt_x <= 2 && f0.c[2].mt_y == 2774);
            for (unsigned i = 0; i < 3; ++i) {
                CHECK(f0.c[i].slot_id >= 1 && f0.c[i].slot_id <= 15 && f0.c[i].flags == 0 && f0.c[i].orientation == 4);
                CHECK(f0.c[i].finger == 2 && f0.c[i].state == 3);
                CHECK(f0.c[i].major == 100 && f0.c[i].minor == 100 && f0.c[i].size == 30 && f0.c[i].pressure == 10);
            }
            CHECK(f0.c[0].slot_id != f0.c[1].slot_id && f0.c[0].slot_id != f0.c[2].slot_id && f0.c[1].slot_id != f0.c[2].slot_id);
        }

        /* 2. Single-finger lifecycle, 21-bit timestamp wrap, single-packet liftoff + trailing 4B empty frame, and idle suppression. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t x0 = 1200, y0 = 900, x1 = 1240, y1 = 920;
            const uint8_t id = 5;
            swipe_report(r, 1, 1, &x0, &y0, &id);
            CHECK(wn8030_mt_report(&mt, r, 0x1ffff8u, &b) == 1 && b.length[0] == 13);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 1 && f0.ts21 == 0x1ffff8u && f0.c[0].state == 3);
            const uint8_t slot = f0.c[0].slot_id;
            CHECK(slot >= 1 && slot <= 15);

            swipe_report(r, 1, 1, &x1, &y1, &id);
            CHECK(wn8030_mt_report(&mt, r, 0x1ffff8u + 13u, &b) == 1 && b.length[0] == 13);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 1 && f0.ts21 == 5u);
            CHECK(f0.c[0].slot_id == slot && f0.c[0].state == 4 && f0.c[0].pressure == 10);

            /* Single-packet liftoff must emit state=7 AND trailing 4-byte empty convergence frame in the SAME call. */
            memset(r, 0, sizeof r); r[0] = WN8030_TOUCHPAD_ID;
            CHECK(wn8030_mt_report(&mt, r, 0x1ffff8u + 26u, &b) == 2 && b.count == 2);
            CHECK(b.length[0] == 13 && unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 1 && f0.ts21 == 18u);
            CHECK(f0.c[0].slot_id == slot && f0.c[0].state == 7);
            CHECK(f0.c[0].major == 0 && f0.c[0].minor == 0 && f0.c[0].size == 0 && f0.c[0].pressure == 0 && f0.c[0].orientation == 4);
            CHECK(b.length[1] == 4 && unpack_v7(b.data[1], b.length[1], &f1) && f1.count == 0 && f1.button == 0 && f1.ts21 == 19u);

            /* Subsequent idle empty reports are suppressed. */
            CHECK(wn8030_mt_report(&mt, r, 0x1ffff8u + 39u, &b) == 0 && b.count == 0);
        }

        /* 3. Physical button press & two-finger secondary click force distribution (200g primary + 20g secondary = 220g < 300g). */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t xs[2] = {1000, 1500}, ys[2] = {1000, 1000};
            const uint8_t ids[2] = {2, 3};
            swipe_report(r, 2, 2, xs, ys, ids);
            CHECK(wn8030_mt_report(&mt, r, 500, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0));
            CHECK(f0.button == 0 && f0.count == 2 && f0.c[0].pressure == 10 && f0.c[1].pressure == 10);

            r[1] = 1;
            CHECK(wn8030_mt_report(&mt, r, 513, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0));
            CHECK(f0.button == 1 && f0.count == 2 && f0.c[0].pressure == 100 && f0.c[1].pressure == 10);

            r[1] = 0;
            CHECK(wn8030_mt_report(&mt, r, 526, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0));
            CHECK(f0.button == 0 && f0.count == 2 && f0.c[0].pressure == 10 && f0.c[1].pressure == 10);
        }

        /* 4a. Standard 4-finger hybrid two-packet assembly. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t x_a[3] = {600, 1000, 1400}, y_a[3] = {900, 950, 950};
            const uint8_t id_a[3] = {1, 2, 3};
            const uint16_t x_b[1] = {1800}, y_b[1] = {900};
            const uint8_t id_b[1] = {4};
            swipe_report(r, 4, 3, x_a, y_a, id_a);
            CHECK(wn8030_mt_report(&mt, r, 2000, &b) == 0 && mt.wide == 1);
            swipe_report(r, 0, 1, x_b, y_b, id_b);
            CHECK(wn8030_mt_report(&mt, r, 2002, &b) == 1 && b.length[0] == 4 + 4 * 9);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 4);
            for (unsigned i = 0; i < 4; ++i) CHECK(f0.c[i].state == 3);
        }

        /* 4b. Hybrid 4-finger where packet 1 had a lifted palm (only 2 valid contacts left): does NOT stall waiting for 4th finger. */
        memset(&mt, 0, sizeof mt);
        {
            uint8_t raw[WN8030_TOUCHPAD_REPORT];
            const uint16_t x_a[3] = {600, 1000, 2900}, y_a[3] = {900, 950, 200};
            const uint8_t id_a[3] = {1, 2, 9};
            const uint16_t x_b[1] = {1800}, y_b[1] = {900};
            const uint8_t id_b[1] = {4};
            swipe_report(raw, 4, 3, x_a, y_a, id_a);
            raw[2 + 12] = 0x03;   /* palm without confidence in slot 2 */
            CHECK(wn8030_touchpad_report(raw, r) == 1);
            CHECK(wn8030_mt_report(&mt, r, 3000, &b) == 0);
            swipe_report(r, 0, 1, x_b, y_b, id_b);
            CHECK(wn8030_mt_report(&mt, r, 3002, &b) == 1 && b.length[0] == 4 + 3 * 9);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 3);
        }

        /* 4c. Wide report without continuation flushes on next count > 0, and full release hits WN8030_MT_MAX_OUT == 3. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t x_a[3] = {700, 1100, 1500}, y_a[3] = {1000, 1000, 1000};
            const uint16_t x_b[3] = {730, 1130, 1530};
            const uint8_t ids[3] = {1, 2, 3};
            swipe_report(r, 4, 3, x_a, y_a, ids);
            CHECK(wn8030_mt_report(&mt, r, 4000, &b) == 0);
            /* Firmware sends next count=4 directly without a count=0 continuation: previous 3-finger frame flushes immediately. */
            swipe_report(r, 4, 3, x_b, y_a, ids);
            CHECK(wn8030_mt_report(&mt, r, 4013, &b) == 1 && b.length[0] == 31);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 3 && f0.c[0].state == 3);
            /* Now an immediate all-lifted report arrives while the second count=4 frame is staged:
             * [0] flushed 3-finger Touching frame, [1] 3-finger state=7 liftoff frame, [2] 4B empty convergence frame! */
            memset(r, 0, sizeof r); r[0] = WN8030_TOUCHPAD_ID;
            CHECK(wn8030_mt_report(&mt, r, 4020, &b) == 3 && b.count == WN8030_MT_MAX_OUT);
            CHECK(b.length[0] == 31 && unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 3 && f0.c[0].state == 4);
            CHECK(b.length[1] == 31 && unpack_v7(b.data[1], b.length[1], &f1) && f1.count == 3 && f1.c[0].state == 7);
            CHECK(b.length[2] == 4 && unpack_v7(b.data[2], b.length[2], &f2) && f2.count == 0);
            CHECK(f0.ts21 < f1.ts21 && f1.ts21 < f2.ts21);
        }

        /* 5a. Stationary hold over 60 ms (200 ms gap, 20 counts <= 300) preserves slot_id and state=4 without restart. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t x0 = 1500, y0 = 1000, x1 = 1512, y1 = 1008;
            const uint8_t id = 6;
            swipe_report(r, 1, 1, &x0, &y0, &id);
            CHECK(wn8030_mt_report(&mt, r, 5000, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0));
            const uint8_t slot = f0.c[0].slot_id;
            swipe_report(r, 1, 1, &x1, &y1, &id);
            CHECK(wn8030_mt_report(&mt, r, 5200, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f1));
            CHECK(f1.c[0].slot_id == slot && f1.c[0].state == 4 && mt.restarts == 0 && mt.gaps[6] == 1);
        }

        /* 5b. Five-finger jump after > 60 ms retires 5 old slots (state=7) and lands 5 new slots (state=3) -> 10 records (94B) in one report. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t x1_a[3] = {400, 700, 1000}, y1_a[3] = {800, 800, 800};
            const uint16_t x1_b[2] = {1300, 1600}, y1_b[2] = {800, 800};
            const uint16_t x2_a[3] = {800, 1100, 1400}, y2_a[3] = {900, 900, 900};   /* |dx|+|dy| = 500 > 300 */
            const uint16_t x2_b[2] = {1700, 2000}, y2_b[2] = {900, 900};
            const uint8_t id_a[3] = {1, 2, 3}, id_b[2] = {4, 5};

            swipe_report(r, 5, 3, x1_a, y1_a, id_a);
            CHECK(wn8030_mt_report(&mt, r, 6000, &b) == 0);
            swipe_report(r, 0, 2, x1_b, y1_b, id_b);
            CHECK(wn8030_mt_report(&mt, r, 6002, &b) == 1 && b.length[0] == 4 + 5 * 9);
            CHECK(unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 5);
            uint16_t old_mask = 0;
            for (unsigned i = 0; i < 5; ++i) {
                CHECK(f0.c[i].state == 3);
                old_mask |= (uint16_t)(1u << f0.c[i].slot_id);
            }

            /* 100 ms later (> 60 ms), same 5 contact_ids jump by +500 counts. */
            swipe_report(r, 5, 3, x2_a, y2_a, id_a);
            CHECK(wn8030_mt_report(&mt, r, 6102, &b) == 0);
            swipe_report(r, 0, 2, x2_b, y2_b, id_b);
            CHECK(wn8030_mt_report(&mt, r, 6104, &b) == 1 && b.length[0] == 4 + 10 * 9);
            CHECK(unpack_v7(b.data[0], b.length[0], &f1) && f1.count == 10 && mt.restarts >= 5);
            unsigned retired = 0, landed = 0;
            uint16_t new_mask = 0;
            for (unsigned i = 0; i < 10; ++i) {
                if (f1.c[i].state == 7) {
                    ++retired;
                    CHECK((old_mask & (1u << f1.c[i].slot_id)) != 0);
                    CHECK(f1.c[i].major == 0 && f1.c[i].pressure == 0);
                } else {
                    CHECK(f1.c[i].state == 3);
                    ++landed;
                    CHECK((old_mask & (1u << f1.c[i].slot_id)) == 0);
                    new_mask |= (uint16_t)(1u << f1.c[i].slot_id);
                }
            }
            CHECK(retired == 5 && landed == 5 && (old_mask & new_mask) == 0);
        }
        /* 6. A slot lifted in one frame is not taken by a contact that lands in the next frame (MultitouchSupport ends a path
         * only after a frame without its slot): thumb rests, index taps twice. */
        memset(&mt, 0, sizeof mt);
        {
            const uint16_t xs[2] = {600, 1500}, ys[2] = {400, 1200};
            const uint8_t ids[2] = {1, 2};
            swipe_report(r, 2, 2, xs, ys, ids);
            CHECK(wn8030_mt_report(&mt, r, 7000, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 2);
            const uint8_t thumb = f0.c[0].slot_id, index = f0.c[1].slot_id;
            swipe_report(r, 1, 1, xs, ys, ids);   /* the index lifts */
            CHECK(wn8030_mt_report(&mt, r, 7013, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0) && f0.count == 2);
            CHECK(f0.c[0].slot_id == index && f0.c[0].state == 7 && f0.c[1].slot_id == thumb && f0.c[1].state == 4);
            const uint8_t ids2[2] = {1, 3};
            swipe_report(r, 2, 2, xs, ys, ids2);   /* the index lands again at once */
            CHECK(wn8030_mt_report(&mt, r, 7026, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f1) && f1.count == 2);
            CHECK(f1.c[0].slot_id == thumb && f1.c[0].state == 4);
            CHECK(f1.c[1].state == 3 && f1.c[1].slot_id != index && f1.c[1].slot_id != thumb);
            const uint8_t second = f1.c[1].slot_id;
            swipe_report(r, 1, 1, xs, ys, ids2);   /* and lifts */
            CHECK(wn8030_mt_report(&mt, r, 7039, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f0));
            CHECK(f0.count == 2 && f0.c[0].slot_id == second && f0.c[0].state == 7);
            const uint8_t ids3[2] = {1, 4};
            swipe_report(r, 2, 2, xs, ys, ids3);   /* the second tap's slot rests one frame too; the first one's is free again */
            CHECK(wn8030_mt_report(&mt, r, 7052, &b) == 1 && unpack_v7(b.data[0], b.length[0], &f2) && f2.count == 2);
            CHECK(f2.c[1].state == 3 && f2.c[1].slot_id != second && f2.c[1].slot_id != thumb);
        }
    }
    /* Runtime backlight policy, 30 s idle auto-off, mic LED policy, typing-key detector, and 3 s user-activity rate-limit. */
    {
        CHECK(wn8030_effective_backlight(80, 1, 0, 0, 0) == 80);
        CHECK(wn8030_effective_backlight(150, 1, 0, 0, 0) == WN8030_BACKLIGHT_MAX);
        CHECK(wn8030_effective_backlight(80, 0, 0, 0, 0) == 0);   /* lid closed / tablet mode */
        CHECK(wn8030_effective_backlight(80, 1, 1, 0, 0) == 0);   /* display blanked */
        CHECK(wn8030_effective_backlight(80, 1, 0, 1, 0) == 0);   /* sleeping */
        CHECK(wn8030_effective_backlight(80, 1, 0, 0, 1) == 0);   /* 30 s idle auto-off */

        CHECK(!wn8030_backlight_idle_expired(0, 1000, 99999));
        CHECK(!wn8030_backlight_idle_expired(50, 1000, 1000 + WN8030_BACKLIGHT_IDLE_MS - 1));
        CHECK( wn8030_backlight_idle_expired(50, 1000, 1000 + WN8030_BACKLIGHT_IDLE_MS));
        CHECK(!wn8030_backlight_idle_expired(50, 5000, 4000));    /* clock guard */

        CHECK(wn8030_effective_mic_led(1, 0, 0, 1) == WN8030_LED_MIC_ON);
        CHECK(wn8030_effective_mic_led(1, 0, 0, 0) == WN8030_LED_MIC_OFF);
        CHECK(wn8030_effective_mic_led(0, 0, 0, 1) == WN8030_LED_MIC_OFF);
        CHECK(wn8030_effective_mic_led(1, 1, 0, 1) == WN8030_LED_MIC_OFF);
        CHECK(wn8030_effective_mic_led(1, 0, 1, 1) == WN8030_LED_MIC_OFF);

        CHECK( wn8030_rate_limit_elapsed(0, 100, WN8030_USER_ACTIVITY_MIN_MS));
        CHECK(!wn8030_rate_limit_elapsed(1000, 3999, WN8030_USER_ACTIVITY_MIN_MS));
        CHECK( wn8030_rate_limit_elapsed(1000, 4000, WN8030_USER_ACTIVITY_MIN_MS));
        CHECK(!wn8030_rate_limit_elapsed(4000, 3500, WN8030_USER_ACTIVITY_MIN_MS));

        const uint8_t mod_only[WN8030_KEYBOARD_REPORT] = {WN8030_KEYBOARD_ID, 0x08, 0, 0, 0, 0, 0, 0, 0};
        const uint8_t key_a[WN8030_KEYBOARD_REPORT]    = {WN8030_KEYBOARD_ID, 0x00, 0, 0x04, 0, 0, 0, 0, 0};
        CHECK(!wn8030_is_typing_key(mod_only) && wn8030_is_typing_key(key_a));
    }
    /* MacBook modifier layout remapping (keyboard-mac-layout): enabled vs disabled across left and right modifiers flanking Space. */
    {
        const int initial_mac_layout = wn8030_mac_layout;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        CHECK(initial_mac_layout == 1);
#else
        CHECK(initial_mac_layout == 0);
#endif
        static const struct {
            uint8_t in[WN8030_KEYBOARD_REPORT];
            uint8_t mac[WN8030_KEYBOARD_REPORT];
        } cases[] = {
            /* Preserved modifiers and keys: LCtrl (0x01), LShift (0x02), RShift (0x20), CapsLock (0x39), Space (0x2c) */
            {{5, 0x01, 0, 0x06, 0, 0, 0, 0, 0}, {5, 0x01, 0, 0x06, 0, 0, 0, 0, 0}},
            {{5, 0x02, 0, 0x39, 0, 0, 0, 0, 0}, {5, 0x02, 0, 0x39, 0, 0, 0, 0, 0}},
            {{5, 0x20, 0, 0x2c, 0, 0, 0, 0, 0}, {5, 0x20, 0, 0x2c, 0, 0, 0, 0, 0}},
            /* Left of Space: LAlt (0x04) -> LCmd (0x08), LGUI (0x08) -> LOpt (0x04) */
            {{5, 0x04, 0, 0x06, 0, 0, 0, 0, 0}, {5, 0x08, 0, 0x06, 0, 0, 0, 0, 0}},
            {{5, 0x08, 0, 0x2b, 0, 0, 0, 0, 0}, {5, 0x04, 0, 0x2b, 0, 0, 0, 0, 0}},
            /* Right of Space: RAlt (0x40) -> RCmd (0x80), RCtrl (0x10) / RGUI (0x80) -> ROpt (0x40) */
            {{5, 0x40, 0, 0x14, 0, 0, 0, 0, 0}, {5, 0x80, 0, 0x14, 0, 0, 0, 0, 0}},
            {{5, 0x10, 0, 0x04, 0, 0, 0, 0, 0}, {5, 0x40, 0, 0x04, 0, 0, 0, 0, 0}},
            {{5, 0x80, 0, 0x04, 0, 0, 0, 0, 0}, {5, 0x40, 0, 0x04, 0, 0, 0, 0, 0}},
            /* Multi-modifier chords flanking Space */
            {{5, 0x06, 0, 0x16, 0, 0, 0, 0, 0}, {5, 0x0a, 0, 0x16, 0, 0, 0, 0, 0}},
            {{5, 0x0c, 0, 0x29, 0, 0, 0, 0, 0}, {5, 0x0c, 0, 0x29, 0, 0, 0, 0, 0}},
            {{5, 0x65, 0, 0x07, 0, 0, 0, 0, 0}, {5, 0xa9, 0, 0x07, 0, 0, 0, 0, 0}},
            {{5, 0xff, 0, 0x04, 0, 0, 0, 0, 0}, {5, 0xef, 0, 0x04, 0, 0, 0, 0, 0}},
            /* Physical Menu/Application key (0x65) right of RAlt -> ROpt (0x40) + key slot compaction across bytes 3..8 */
            {{5, 0x00, 0, 0x65, 0, 0, 0, 0, 0}, {5, 0x40, 0, 0, 0, 0, 0, 0, 0}},
            {{5, 0x04, 0, 0x65, 0x04, 0x05, 0, 0, 0}, {5, 0x48, 0, 0x04, 0x05, 0, 0, 0, 0}},
            {{5, 0x00, 0, 0x04, 0x65, 0x05, 0x06, 0, 0}, {5, 0x40, 0, 0x04, 0x05, 0x06, 0, 0, 0}},
            {{5, 0x02, 0, 0x04, 0x05, 0x06, 0x07, 0x08, 0x65}, {5, 0x42, 0, 0x04, 0x05, 0x06, 0x07, 0x08, 0}},
            {{5, 0x00, 0, 0x65, 0x09, 0x65, 0x0a, 0x65, 0x0b}, {5, 0x40, 0, 0x09, 0x0a, 0x0b, 0, 0, 0}},
            /* ErrorRollOver {1,1,1,1,1,1} and non-keyboard report IDs */
            {{5, 0x04, 0, 1, 1, 1, 1, 1, 1}, {5, 0x08, 0, 1, 1, 1, 1, 1, 1}},
            {{6, 0x54, 0, 0x65, 0x04, 0, 0, 0, 0}, {6, 0x54, 0, 0x65, 0x04, 0, 0, 0, 0}},
        };
        uint8_t mapped[WN8030_KEYBOARD_REPORT];
        wn8030_mac_layout = 0;
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            memset(mapped, 0xaa, sizeof mapped);
            wn8030_keyboard_report(cases[i].in, mapped);
            CHECK(memcmp(mapped, cases[i].in, WN8030_KEYBOARD_REPORT) == 0);
        }
        wn8030_mac_layout = 1;
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            memset(mapped, 0xaa, sizeof mapped);
            wn8030_keyboard_report(cases[i].in, mapped);
            CHECK(memcmp(mapped, cases[i].mac, WN8030_KEYBOARD_REPORT) == 0);
            memcpy(mapped, cases[i].in, WN8030_KEYBOARD_REPORT);
            wn8030_keyboard_report(mapped, mapped);
            CHECK(memcmp(mapped, cases[i].mac, WN8030_KEYBOARD_REPORT) == 0);
        }
        /* Holding Right Option (physical 0x65 Menu key) alone leaves key slots 3..8 empty so Option+click is not treated as typing. */
        const uint8_t menu_only[WN8030_KEYBOARD_REPORT] = {5, 0x00, 0, 0x65, 0, 0, 0, 0, 0};
        wn8030_keyboard_report(menu_only, mapped);
        CHECK(mapped[1] == 0x40u && !wn8030_is_typing_key(mapped));
        wn8030_mac_layout = 0;
        wn8030_keyboard_report(menu_only, mapped);
        CHECK(mapped[1] == 0x00u && mapped[3] == 0x65u && wn8030_is_typing_key(mapped));
        wn8030_mac_layout = initial_mac_layout;
    }
    printf("PASS WN8030: %u checks\n", checks);
    return 0;
}
