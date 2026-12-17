// SPDX-License-Identifier: BSD-2-Clause-Patent
// The touchscreen follows the keyboard cover's lid (macOS). Closed over the screen, the cover lies on the glass and the panel reports
// up to ten contacts that come and go about 120 times a second; macOS's WindowServer takes no touchscreen events ("Invalid event
// type: 11") and its gesture handling stops answering under such a stream. While the lid is closed the first frame is published with
// no contacts, so every contact lifts, and later frames are dropped; opening the cover passes frames again. The touch thread goes
// further with touch_lid_feed_step: while the lid is closed it does not read or process frames at all (the cover and the stylus-mode
// frames would poison the reference), and the first frame after opening rebuilds the reference. KeyboardProbe.cpp owns the
// lid's hall sensor (GPIO 171) and publishes it in native_keyboard_lid_closed once its thread serves the cover, so a cover that never
// comes up leaves the touchscreen as it was. Host-tested by tests/touch_lid_host.c.
#ifndef SHENG_TOUCH_LID_H
#define SHENG_TOUCH_LID_H
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

enum touch_lid_action {TouchLidPass, TouchLidRelease, TouchLidDrop};
struct touch_lid_gate {bool released;};
#define TOUCH_LID_GATE_INIT {false}

enum touch_lid_feed_action {TouchLidFeed, TouchLidLift, TouchLidSkip, TouchLidRebuild};
struct touch_lid_feed {bool lifted;};
#define TOUCH_LID_FEED_INIT {false}

// The keyboard probe's word: 1 while the lid sensor sees the cover closed over the screen.
static inline bool touch_lid_closed_word(uint32_t word) {return word == 1;}

// The display driver's panel-off word (NativeLegacyDisplay.cpp): non-zero while the panel is powered off or blanked.
static inline bool touch_panel_off_word(uint32_t word) {return word != 0;}

// One touch frame: whether to publish it to HID. Active contacts always publish; the first zero-contact frame after
// active contacts publishes once to deliver Tip-Up; subsequent idle zero-contact frames are suppressed.
static inline bool touch_should_publish(int contacts, bool *had_contacts)
{
    if (contacts > 0) {
        *had_contacts = true;
        return true;
    }
    if (*had_contacts) {
        *had_contacts = false;
        return true;
    }
    return false;
}

// One touch frame: what to do with it given the lid now.
static inline enum touch_lid_action touch_lid_gate_step(struct touch_lid_gate *gate, bool closed)
{
    if (!closed) {
        gate->released = false;
        return TouchLidPass;
    }
    if (!gate->released) {
        gate->released = true;
        return TouchLidRelease;
    }
    return TouchLidDrop;
}

// One new touch frame, before it is read in full. Closed: the first frame lifts every contact (TouchLidLift: publish no contacts,
// do not read or process it), later ones are skipped. The first frame after opening rebuilds the reference (TouchLidRebuild:
// nvt_touch_rebuild, then process it); later ones are fed.
static inline enum touch_lid_feed_action touch_lid_feed_step(struct touch_lid_feed *feed, bool closed)
{
    if (closed) {
        if (feed->lifted) return TouchLidSkip;
        feed->lifted = true;
        return TouchLidLift;
    }
    if (feed->lifted) {
        feed->lifted = false;
        return TouchLidRebuild;
    }
    return TouchLidFeed;
}

#endif
