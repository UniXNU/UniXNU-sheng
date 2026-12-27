/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Nanosic WN8030 keyboard controller of the sheng keyboard cover: I2C client 0x4c on QUP2 SE1. Its boot ROM takes a RAM image over I2C,
 * then the firmware raises GPIO 62 for every 68-byte frame it has; the host reads the frame with register 0x4c. Frames carry the keyboard
 * (report 5), consumer (report 6) and touchpad (report 0x19) input reports of the cover, and vendor messages (attach state, the cover's
 * accelerometer, authentication). Host commands are 66-byte writes to register 0x5c. This is the message codec only: no I/O, no waits. */
#ifndef WN8030_H
#define WN8030_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WN8030_ADDRESS 0x4cu
#define WN8030_REG_WRITE 0x5cu
#define WN8030_REG_READ 0x4cu
#define WN8030_FRAME_BYTES 68u
#define WN8030_COMMAND_BYTES 66u        /* after the register byte */
#define WN8030_BOOT_ID 0xc8u
/* Boot ROM commands, written as {0x5c, command}; the state is read back as register 0x5c after {0x5c, 0x05}. */
#define WN8030_ROM_ID 0x04u
#define WN8030_ROM_STATE 0x05u
#define WN8030_ROM_VERIFY 0x08u
#define WN8030_ROM_BOOT 0x09u
enum {Wn8030RomIdle = 0, Wn8030RomHeader = 1, Wn8030RomVerified = 3};

/* The RAM image: a 64-byte header at 0x7fc0 ("NANO IC"), the code from 0x8000. */
#define WN8030_IMAGE_HEADER 0x7fc0u
#define WN8030_IMAGE_CODE 0x8000u
#define WN8030_IMAGE_MIN 0xa000u
#define WN8030_HEADER_COMMAND_BYTES 65u
#define WN8030_DATA_COMMAND_BYTES 512u
#define WN8030_DATA_CHUNK 503u

/* Control commands (66-byte frames {0x32, 0, 0x4e, 0x31, 0x80, 0x38, command, length, payload, checksum}). */
#define WN8030_CMD_TOUCHPAD 0x21u       /* 1 enables the touchpad reports */
#define WN8030_CMD_BACKLIGHT 0x23u      /* 0..100 */
#define WN8030_CMD_KEYBOARD_POWER 0x25u /* 1 keeps the cover's own controller awake */
#define WN8030_CMD_INDICATOR 0x2eu      /* one of the indicator values below */
#define WN8030_LED_CAPS_ON 0xfdu
#define WN8030_LED_CAPS_OFF 0xfcu
#define WN8030_LED_MIC_ON 0xf7u
#define WN8030_LED_MIC_OFF 0xf3u
#define WN8030_BACKLIGHT_MAX 100u

/* Input report sizes, report ID included. */
#define WN8030_KEYBOARD_REPORT 9u
#define WN8030_CONSUMER_REPORT 3u
#define WN8030_TOUCHPAD_REPORT 21u
/* Touchpad report: buttons, three fingers of {flags (bit 0 tip, 1 in range, 2 confidence), contact id, X, Y (little-endian)}, count. */
#define WN8030_TOUCHPAD_FINGERS 3u
#define WN8030_TOUCHPAD_X_MAX 3047u
#define WN8030_TOUCHPAD_Y_MAX 2031u
#define WN8030_KEYBOARD_ID 0x05u
#define WN8030_CONSUMER_ID 0x06u
#define WN8030_TOUCHPAD_ID 0x19u

enum {
    Wn8030Invalid = 0,      /* no frame (bad magic or empty) */
    Wn8030Keyboard,         /* report points at WN8030_KEYBOARD_REPORT bytes */
    Wn8030Consumer,
    Wn8030Touchpad,
    Wn8030Attach,           /* attached: 1 the cover is on, 0 it is off, -1 a state change in progress */
    Wn8030Accel,            /* the cover's accelerometer: x, y, z in 1/256 g, axes of the tablet */
    Wn8030AuthRequest,      /* the cover asks for authentication */
    Wn8030AuthInit,
    Wn8030AuthChallenge,
    Wn8030Other
};

typedef struct {
    int kind;
    const uint8_t *report;
    uint32_t length;
    int attached;
    int16_t x, y, z;
    uint8_t auth_param;         /* AuthRequest: frame byte 9 */
    const uint8_t *uid;         /* AuthInit: the cover's 16-byte uid (inside the frame) */
    const uint8_t *challenge;   /* AuthChallenge: the cover's 16-byte challenge (inside the frame) */
} Wn8030Frame;

uint8_t wn8030_sum8(const uint8_t *bytes, uint32_t length);
/* The sum of little-endian 32-bit words over length bytes (bytes past the end read as zero). */
uint32_t wn8030_sum32(const uint8_t *bytes, uint32_t length);

/* A control command with its register byte: out[0] = 0x5c, then the 66-byte frame. Returns the bytes to write (67), 0 for a payload
 * over 57 bytes. */
uint32_t wn8030_control(uint8_t out[1 + WN8030_COMMAND_BYTES], uint8_t command, const uint8_t *payload, uint8_t length);

/* Authentication (the cover locks its input after 7 requests that go unanswered). A round: the cover asks (0x24), the host sends 0x31
 * "MIAUTH", the cover answers with its uid (0x31), the host sends 0x32 with the key slot and a fixed challenge, the cover answers with
 * its challenge (0x32), the host sends 0x33 with the 16-byte token computed from both. */
#define WN8030_AUTH_INIT 0x31u
#define WN8030_AUTH_S3T1 0x32u
#define WN8030_AUTH_S5T1 0x33u
#define WN8030_AUTH_BYTES 16u
#define WN8030_AUTH_TIMEOUT_MS 5000u
/* Authentication commands with the register byte (67 bytes): the control layout, but frame byte 2 is 0x4f, not 0x4e. */
uint32_t wn8030_auth_init(uint8_t out[1 + WN8030_COMMAND_BYTES]);
uint32_t wn8030_auth_s3t1(uint8_t out[1 + WN8030_COMMAND_BYTES]);
uint32_t wn8030_auth_s5t1(uint8_t out[1 + WN8030_COMMAND_BYTES], const uint8_t token[WN8030_AUTH_BYTES]);
enum wn8030_auth_stage {Wn8030AuthIdle, Wn8030AuthSentInit, Wn8030AuthSentChallenge, Wn8030AuthWaitingToken, Wn8030AuthDone};
enum wn8030_auth_action {Wn8030AuthNothing, Wn8030AuthSendInit, Wn8030AuthSendS3t1, Wn8030AuthAskToken, Wn8030AuthSendToken};
struct wn8030_auth {
    uint32_t gen;                         /* bumped when a round starts, times out, or the cover goes away: a token for an older gen is dropped */
    uint8_t stage;                        /* enum wn8030_auth_stage */
    uint32_t since_ms;                    /* when the current stage began */
    uint8_t uid[WN8030_AUTH_BYTES], challenge[WN8030_AUTH_BYTES], token[WN8030_AUTH_BYTES];
    uint32_t requests, unanswered, rounds, done, timeouts, stale, failed;   /* counters for the log and ioreg */
};
/* One cover frame (kind AuthRequest/AuthInit/AuthChallenge; others return Nothing). ready: the token service can take a request. */
enum wn8030_auth_action wn8030_auth_frame(struct wn8030_auth *a, const Wn8030Frame *f, uint32_t now_ms, int ready);
/* The token service answered for gen; returns SendToken (a->token holds it) only for the current gen while WaitingToken and status 0.
 * It keeps returning SendToken until wn8030_auth_sent_token is called (the caller is serial). A token that is not taken for gen or
 * stage counts as stale; a failed one (status not 0 or no token) counts as failed and ends the round. */
enum wn8030_auth_action wn8030_auth_token(struct wn8030_auth *a, uint32_t gen, int status, const uint8_t token[WN8030_AUTH_BYTES], uint32_t now_ms);
void wn8030_auth_sent_token(struct wn8030_auth *a, uint32_t now_ms);   /* stage Done, ++done */
void wn8030_auth_reset(struct wn8030_auth *a);                          /* detach / link interrupted: ++gen, stage Idle; since_ms and the counters stay */
void wn8030_auth_tick(struct wn8030_auth *a, uint32_t now_ms);         /* a stage other than Idle/Done older than the timeout: Idle, ++timeouts */

/* Checks a RAM image (size, header magic, code inside the file, the header's byte sum of the code); returns 0 and the code size, or a
 * negative step: -1 size, -2 magic, -3 code size, -4 code checksum. */
int wn8030_image_check(const uint8_t *image, uint32_t size, uint32_t *code_size);
/* The header command with its register byte (66 bytes). */
uint32_t wn8030_header_command(uint8_t out[1 + WN8030_HEADER_COMMAND_BYTES], const uint8_t *image, uint32_t code_size);
/* The data command for the code at offset with its register byte (513 bytes); *next is the offset of the following chunk. */
uint32_t wn8030_data_command(uint8_t out[1 + WN8030_DATA_COMMAND_BYTES], const uint8_t *image, uint32_t code_size, uint32_t offset,
                             uint32_t *next);

/* Classifies one frame read from register 0x4c. */
int wn8030_parse(const uint8_t frame[WN8030_FRAME_BYTES], Wn8030Frame *out);

/* The touchpad report as the host's device takes it: Y counted from the other edge (the controller's Y grows toward the hinge) and a
 * touching contact without confidence (a palm) sent as lifted, since iPadOS's trackpad filter fails on a touching palm that is the last
 * contact of a frame. Returns the number of contacts sent as lifted. Each report is also counted in native_keyboard_census. */
unsigned wn8030_touchpad_report(const uint8_t in[WN8030_TOUCHPAD_REPORT], uint8_t out[WN8030_TOUCHPAD_REPORT]);
extern int wn8030_keep_lone_contact;   /* 1: keep a report's only touching contact without confidence (boot argument keyboard-lone=1) */

/* Remaps a 9-byte keyboard report (report ID 0x05) when wn8030_mac_layout is non-zero so the cover's bottom-row modifiers
 * flanking Space match an Apple MacBook layout (CapsLock, Control, Option, Command, Space, Command, Option): Left Alt (0x04) and
 * Left GUI (0x08) swap, Right Alt (0x40) becomes Right Command (0x80), and Right Control (0x10), Right GUI (0x80) or the physical
 * Menu key (usage 0x65 in bytes 3..8, compacted out of the key array) becomes Right Option (0x40). */
void wn8030_keyboard_report(const uint8_t in[WN8030_KEYBOARD_REPORT], uint8_t out[WN8030_KEYBOARD_REPORT]);
extern int wn8030_mac_layout;          /* 1: MacBook modifier layout (default on macOS; boot argument keyboard-mac-layout=0|1) */

/* What the touchpad's reports carried, for the boot log. A touching contact without confidence is one the controller itself takes for
 * a palm, so a report whose touching contacts all lack confidence moves nothing on the host: whether those contacts lie still (a hand
 * at rest) or travel like a finger is what the pairs, their travel and the kept reports show. */
#define WN8030_PALM_SAMPLES 6u
struct wn8030_census {
    uint32_t reports;                          /* touchpad reports */
    uint32_t idle;                             /* nothing touching */
    uint32_t fingers;                          /* touching contacts, all with confidence */
    uint32_t mixed;                            /* touching contacts with and without confidence */
    uint32_t palms[WN8030_TOUCHPAD_FINGERS];   /* touching contacts, none with confidence: one, two, three of them */
    uint32_t beyond;                           /* reports with a touching contact in a slot past the report's own contact count */
    uint32_t more;                             /* reports whose contact count is above the three contacts a report holds: a frame
                                                * of more contacts than one report carries, while this driver takes every report
                                                * for a whole frame */
    uint32_t palm_pairs;                       /* a palm with the same contact id in the same slot of the report before */
    uint32_t palm_travel;                      /* the counts those palms moved between the two reports, X and Y summed */
    int32_t palm_x[2], palm_y[2];              /* the palms' range as the controller sent them: minimum, maximum (-1 before the first) */
    uint32_t samples;                          /* reports kept in sample[] */
    uint8_t sample[WN8030_PALM_SAMPLES][WN8030_TOUCHPAD_REPORT];   /* the 1st, 4th, 16th, 64th, 256th and 1024th report with palms only */
    uint8_t last_palms;                        /* bit per slot: a palm in the report before, which had palms only */
    uint8_t last_id[WN8030_TOUCHPAD_FINGERS];
    uint16_t last_x[WN8030_TOUCHPAD_FINGERS], last_y[WN8030_TOUCHPAD_FINGERS];
};
void wn8030_touchpad_census(struct wn8030_census *census, const uint8_t in[WN8030_TOUCHPAD_REPORT]);
/* The census of every report wn8030_touchpad_report has processed (one caller thread; the boot log reads it without a lock). */
extern struct wn8030_census native_keyboard_census;

/* The bucket of a gap between two touchpad reports (wn8030_gap_bucket): under 10, 20, 30, 45, 60, 100, 250 ms, then the rest. */
#define WN8030_GAP_BUCKETS 8u
#define WN8030_POINTER_GAP_MS 60u
unsigned wn8030_gap_bucket(uint32_t ms);

/* The reports that release every key, consumer usage and finger (input gated off). */
void wn8030_release_reports(uint8_t keyboard[WN8030_KEYBOARD_REPORT], uint8_t consumer[WN8030_CONSUMER_REPORT],
                            uint8_t touchpad[WN8030_TOUCHPAD_REPORT]);

/* Native Apple Multitouch trackpad framing (MTCompactV7, report ID 0x31) for macOS: assembles 1..8-finger PTP hybrid packets,
 * maps controller contacts onto slot IDs 1..15, retires contacts that jump across the pad after > 60 ms, and appends a 4-byte
 * empty convergence frame whenever the last touching contact lifts with no button held. */
#define WN8030_MT_ID 0x31u
#define WN8030_MT_SLOTS 15u
#define WN8030_MT_MAX_FINGERS 8u
#define WN8030_MT_MAX_REPORT 144u
#define WN8030_MT_MAX_OUT 3u
#define WN8030_MT_JUMP_COUNTS 300
#define WN8030_MT_STAGE_TIMEOUT_MS 8u

struct wn8030_mt_slot {
    uint8_t active, contact_id, touching;
    uint16_t x, y;
};
struct wn8030_mt_finger {
    uint8_t contact_id;
    uint16_t x, y;
};
struct wn8030_mt {
    struct wn8030_mt_slot slots[WN8030_MT_SLOTS];
    struct wn8030_mt_finger staged[WN8030_MT_MAX_FINGERS];
    uint8_t staged_count, staged_packets_left, staged_buttons;
    uint32_t staged_at_ms;
    uint8_t buttons, fingers_down, ts_started;
    /* The slots the last frame sent lifted (state 7): a landing contact takes another while one is free. */
    uint16_t retired_last;
    uint32_t at_ms, last_ts21;
    uint32_t reports, sent, restarts, wide;
    uint32_t gaps[WN8030_GAP_BUCKETS];
};
struct wn8030_mt_batch {
    unsigned count;
    uint32_t length[WN8030_MT_MAX_OUT];
    uint8_t data[WN8030_MT_MAX_OUT][WN8030_MT_MAX_REPORT];
};
unsigned wn8030_mt_report(struct wn8030_mt *state, const uint8_t touchpad[WN8030_TOUCHPAD_REPORT], uint32_t now_ms,
                          struct wn8030_mt_batch *out);

/* Keyboard backlight idle auto-off, mic indicator LED, typing palm window, and user-activity rate-limit policies. */
#define WN8030_BACKLIGHT_IDLE_MS 30000u
#define WN8030_TYPING_PALM_MS 250u
#define WN8030_USER_ACTIVITY_MIN_MS 3000u

static inline uint8_t wn8030_effective_backlight(uint32_t level, int input_enabled, int display_off, int sleeping, int idle_off)
{
    if (!input_enabled || display_off || sleeping || idle_off) return 0u;
    return (uint8_t)(level > WN8030_BACKLIGHT_MAX ? WN8030_BACKLIGHT_MAX : level);
}

static inline int wn8030_backlight_idle_expired(uint32_t level, uint64_t last_input_ms, uint64_t now_ms)
{
    if (level == 0u || now_ms < last_input_ms) return 0;
    return (now_ms - last_input_ms) >= WN8030_BACKLIGHT_IDLE_MS ? 1 : 0;
}

static inline uint8_t wn8030_effective_mic_led(int input_enabled, int display_off, int sleeping, uint32_t mic_active)
{
    return (input_enabled && !display_off && !sleeping && mic_active != 0u) ? WN8030_LED_MIC_ON : WN8030_LED_MIC_OFF;
}

static inline int wn8030_rate_limit_elapsed(uint64_t last_ms, uint64_t now_ms, uint32_t interval_ms)
{
    if (last_ms == 0u) return 1;
    if (now_ms < last_ms) return 0;
    return (now_ms - last_ms) >= interval_ms ? 1 : 0;
}

/* Returns 1 when a keyboard report has any non-modifier key pressed (bytes 3..8), leaving pure modifier holds alone for Cmd+click. */
static inline int wn8030_is_typing_key(const uint8_t report[WN8030_KEYBOARD_REPORT])
{
    if (!report || report[0] != WN8030_KEYBOARD_ID) return 0;
    for (unsigned i = 3u; i < WN8030_KEYBOARD_REPORT; ++i) {
        if (report[i] != 0u) return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif
