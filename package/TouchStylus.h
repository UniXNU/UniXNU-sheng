/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Clean-room Xiaomi Pad 6S Pro (sheng, Novatek NT36532E) dual-model OEM stylus protocol and HID digitizer codec:
 * - Xiaomi Focus Pen (M80p, BLE 0x0022:0x4d80, NT36532E switch 1, 13-bit 0..8191 pressure, barrel/focus keys)
 * - Xiaomi Focus Pen Pro (P81c, BLE 0x0022:0x5081, NT36532E switch 3, 14-bit 0..16383 pressure, pinch/double-tap/slide
 *   gestures, barrel twist 0..359 deg, and GATT 0xfe11 haptic/IMU control commands)
 * Hardware packet offsets and sensor pitch tables follow the Apache-2.0 ianchb/xiaomi-sheng-thp specification.
 * Pure C11, zero dynamic allocation, bounded stack footprint for XNU arm64e kernel threads. */
#ifndef SHENG_TOUCH_STYLUS_H
#define SHENG_TOUCH_STYLUS_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_STYLUS_BLE_BUS 0x0005u
#define SHENG_STYLUS_BLE_VENDOR_XIAOMI 0x0022u
#define SHENG_STYLUS_BLE_PRODUCT_M80P 0x4d80u
#define SHENG_STYLUS_BLE_PRODUCT_P81C 0x5081u

#define SHENG_STYLUS_HOST_CMD_SWITCH 0x7bu
#define SHENG_STYLUS_THP_PAYLOAD_LEN 5160u
#define SHENG_STYLUS_THP_FORMAT_OFFSET 8u
#define SHENG_STYLUS_THP_FORMAT_A 0x00000505u
#define SHENG_STYLUS_THP_FORMAT_B 0x000004bbu
#define SHENG_STYLUS_KIND_OFFSET 0x38u
#define SHENG_STYLUS_KIND_BYTE 0x1du
#define SHENG_STYLUS_SPECIAL_OFFSET 0x40u
#define SHENG_STYLUS_SPECIAL_BYTES 36u
#define SHENG_STYLUS_MUTUAL_IDX_OFFSET (SHENG_STYLUS_SPECIAL_OFFSET + 11u)
#define SHENG_STYLUS_SPECIAL_STATE_OFFSET (SHENG_STYLUS_SPECIAL_OFFSET + 16u)
#define SHENG_STYLUS_PLANE_OFFSET (SHENG_STYLUS_SPECIAL_OFFSET + SHENG_STYLUS_SPECIAL_BYTES)
#define SHENG_STYLUS_PLANE_NODES 480u
#define SHENG_STYLUS_PLANE_BYTES (SHENG_STYLUS_PLANE_NODES * 2u)
#define SHENG_STYLUS_MUTUAL_OFFSET 0x0f78u
#define SHENG_STYLUS_MUTUAL_BLOCK_NODES 600u
#define SHENG_STYLUS_MUTUAL_BLOCK_BYTES (SHENG_STYLUS_MUTUAL_BLOCK_NODES * 2u)
#define SHENG_STYLUS_MUTUAL_BLOCKS 4u
#define SHENG_STYLUS_MUTUAL_TOTAL_NODES (SHENG_STYLUS_MUTUAL_BLOCK_NODES * SHENG_STYLUS_MUTUAL_BLOCKS)

#define SHENG_STYLUS_X_MAX 30479
#define SHENG_STYLUS_Y_MAX 20319
#define SHENG_STYLUS_M80P_PRESSURE_MAX 8191u
#define SHENG_STYLUS_P81C_PRESSURE_MAX 16383u
#define SHENG_STYLUS_BLE_KEY_REPORT_ID 0x02u
#define SHENG_STYLUS_BLE_PRESSURE_REPORT_ID 0x05u
#define SHENG_STYLUS_BLE_PRESSURE_REPORT_BYTES 15u
#define SHENG_STYLUS_PRESSURE_FIFO_CAP 10u
#define SHENG_STYLUS_PRESSURE_TIMEOUT_NS 500000000ull

#define SHENG_STYLUS_HID_REPORT_ID 0x04u
#define SHENG_STYLUS_HID_REPORT_BYTES 12u
#define SHENG_STYLUS_HID_AXIS_MAX 32767u
#define SHENG_STYLUS_HID_PRESSURE_MAX 16383u

#define SHENG_STYLUS_P81C_FE11_UUID "0000fe11-aa6c-462a-964a-7f2ed5b3e512"

typedef enum {
    ShengStylusNone = 0,
    ShengStylusM80p = 1, /* Xiaomi Focus Pen */
    ShengStylusP81c = 2  /* Xiaomi Focus Pen Pro */
} sheng_stylus_model_t;

/* HID switch / gesture flags shared between BLE key decoding and HID report packing. */
enum {
    ShengStylusFlagInRange    = 1u << 0,
    ShengStylusFlagTip        = 1u << 1,
    ShengStylusFlagBarrel     = 1u << 2, /* M80p side key A (0x4e) or P81c pinch/squeeze (0x6e) */
    ShengStylusFlagSecondary  = 1u << 3, /* M80p side key B (0x4b) or P81c double-tap (0x58) */
    ShengStylusFlagInvert     = 1u << 4,
    ShengStylusFlagEraser     = 1u << 5,
    ShengStylusFlagFocus      = 1u << 6, /* M80p top focus button (0x6e) */
    ShengStylusFlagSlideUp    = 1u << 7, /* P81c barrel slide up (0x61) */
    ShengStylusFlagSlideDown  = 1u << 8  /* P81c barrel slide down (0x5b) */
};

struct sheng_stylus_profile {
    sheng_stylus_model_t model;
    uint8_t controller_switch; /* NT36532E host cmd 0x7b payload: 0 off, 1 M80p, 3 P81c */
    uint16_t ble_vendor_id;
    uint16_t ble_product_id;
    uint16_t max_pressure;
    uint8_t has_barrel_buttons;
    uint8_t has_pro_gestures;
    uint8_t has_barrel_roll;
    uint16_t tilt_distances[6]; /* 0.1-pitch units mapping to {0, 15, 30, 45, 60, 70} degrees */
};

struct sheng_stylus_point {
    int32_t x;           /* 0..30479 (panel long axis) */
    int32_t y;           /* 0..20319 (panel short axis, top-origin) */
    int8_t tilt_x;       /* -70..+70 degrees */
    int8_t tilt_y;       /* -70..+70 degrees */
    uint8_t ring_valid;  /* 1 if ring planes had valid coaxial energy */
    uint8_t mutual_block;/* 0..3 quarter-matrix index carried by this THP frame */
    uint8_t special_state;
};

/* Assembles 4 consecutive THP stylus frames (blocks 0..3, 600 nodes each at payload+0xf78) into a 40x60 mutual matrix. */
struct sheng_stylus_mutual {
    uint8_t mask;
    uint8_t expected;
    int16_t nodes[SHENG_STYLUS_MUTUAL_TOTAL_NODES];
};

struct sheng_stylus_pressure_fifo {
    uint16_t samples[SHENG_STYLUS_PRESSURE_FIFO_CAP];
    uint8_t head;
    uint8_t count;
    uint16_t last_raw;
    uint16_t last_hid14;
    uint64_t last_timestamp_ns;
};

struct sheng_stylus_key_state {
    uint32_t flags;             /* ShengStylusFlagBarrel..ShengStylusFlagSlideDown */
    uint32_t double_tap_events; /* P81c double-tap rising edges (for haptic feedback / tool toggle) */
    uint32_t slide_events;      /* P81c slide-up / slide-down rising edges */
};

struct sheng_stylus_hid_sample {
    int32_t x;            /* 0..30479 */
    int32_t y;            /* 0..20319 */
    uint16_t pressure_14; /* 0..16383 normalized pressure */
    uint32_t flags;       /* ShengStylusFlag* */
    int8_t tilt_x;        /* -90..+90 degrees */
    int8_t tilt_y;        /* -90..+90 degrees */
    uint16_t twist_deg;   /* 0..359 degrees (P81c barrel roll; 0 for M80p) */
};

const struct sheng_stylus_profile *sheng_stylus_get_profile(sheng_stylus_model_t model);
sheng_stylus_model_t sheng_stylus_identify_ble(uint16_t bus, uint16_t vendor_id, uint16_t product_id);

/* Builds the 2-byte NT36532E NVT_EVENT_HOST_CMD (offset 0x50) switch payload {0x7b, mode}. */
void sheng_stylus_host_switch_cmd(sheng_stylus_model_t model, uint8_t out[2]);

/* Checks the NT36532E THP format word at payload+8 (0x0505 or 0x04bb) and stylus data kind (0x1d at payload+0x38). */
int sheng_stylus_thp_format_valid(const uint8_t *payload, size_t length);
int sheng_stylus_is_pen_payload(const uint8_t *payload, size_t length);

/* Decodes tip X/Y and guide-aligned per-model tilt X/Y from a 5160-byte NT36532E THP payload. Returns 1 on valid pen sample. */
int sheng_stylus_decode_thp(sheng_stylus_model_t model, const uint8_t *payload, size_t length,
                            int tracking, struct sheng_stylus_point *out);

void sheng_stylus_mutual_reset(struct sheng_stylus_mutual *mutual);
/* Feeds one THP pen payload's 600-node mutual block; returns 1 when blocks 0..3 complete mutual->nodes[2400]. */
int sheng_stylus_mutual_feed(struct sheng_stylus_mutual *mutual, const uint8_t *payload, size_t length);

/* BLE Report 5 pressure decode, bounded 10-slot FIFO, and 500 ms freshness check. */
uint16_t sheng_stylus_scale_pressure_hid14(sheng_stylus_model_t model, uint16_t raw_pressure);
int sheng_stylus_decode_ble_pressure(sheng_stylus_model_t model, const uint8_t *report, size_t length,
                                     uint16_t *out_raw, uint16_t *out_hid14);
void sheng_stylus_pressure_reset(struct sheng_stylus_pressure_fifo *fifo);
int sheng_stylus_pressure_push(struct sheng_stylus_pressure_fifo *fifo, sheng_stylus_model_t model,
                               const uint8_t *report, size_t length, uint64_t now_ns);
uint16_t sheng_stylus_pressure_consume_hid14(struct sheng_stylus_pressure_fifo *fifo, sheng_stylus_model_t model,
                                             uint64_t now_ns, uint64_t max_age_ns);

/* Decodes active USB HID Keyboard Page (0x07) usages from a BLE key report for M80p or P81c.
 * Physical 0005:0022:4D80 Focus Pen descriptor emits 2-byte Report ID 0x02 frames [0x02, keycode] (1-byte array 0x4b..0x6e);
 * sheng_stylus_decode_ble_key_report accepts both 2-byte hardware array frames and 9-byte boot-keyboard frames. */
void sheng_stylus_keys_reset(struct sheng_stylus_key_state *state);
int sheng_stylus_decode_ble_keys(sheng_stylus_model_t model, struct sheng_stylus_key_state *state,
                                 const uint8_t *usages, size_t usage_count);
int sheng_stylus_decode_ble_key_report(sheng_stylus_model_t model, struct sheng_stylus_key_state *state,
                                       const uint8_t *report, size_t length, int *out_changed);

/* P81c Focus Pen Pro BLE GATT 0xfe11 control packet builders. */
unsigned sheng_stylus_p81c_init_commands(int screen_on, uint8_t out[5][6], uint8_t lengths[5]);
unsigned sheng_stylus_p81c_screen_command(int screen_on, uint8_t out[3]);
unsigned sheng_stylus_p81c_imu_command(int enable, uint8_t out[3]);
unsigned sheng_stylus_p81c_haptic_command(uint8_t kind, uint8_t amplitude, uint8_t out[4]);

/* Cross-OS HID Digitizer Stylus report descriptor (iPadOS 27 IOHIDEventDriver / UITouchTypePencil & macOS 27) and 12-byte packer. */
const uint8_t *sheng_stylus_hid_descriptor(size_t *out_length);
unsigned sheng_stylus_pack_hid_report(const struct sheng_stylus_hid_sample *sample,
                                      uint8_t out[SHENG_STYLUS_HID_REPORT_BYTES]);
unsigned sheng_stylus_pack_hid_release(int32_t last_x, int32_t last_y,
                                       uint8_t out[SHENG_STYLUS_HID_REPORT_BYTES]);

#ifdef __cplusplus
}
#endif
#endif
