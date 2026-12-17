// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the cover's connection reports ask of the driver (KeyboardProbe.cpp). The controller reports the cover's state in an attach
// frame (Wn8030.h Wn8030Attach): 0x23 with the cover on and 0x00 with it off on hardware, other values in between. The cover's own
// controller is powered and spoken to through the pogo pins, so what the driver told it (touchpad reports on, the LEDs, the backlight)
// is only known to hold from one announcement of the cover to the next state in between.
// - A state in between while the cover is on: the link is interrupted. The driver releases keys and fingers and keeps the HID device.
// - The cover reported again after that: the link resumed, and the driver sends the cover its state again, as after an attach.
// - The cover reported again without a state in between (one frame is read per interrupt, so that report can be lost): the same, but
//   only KB_LINK_SETTLE_MS after the last announcement, so that a report the controller sent in answer to the state cannot start
//   another round.
// A cover that only loses the link for a moment therefore needs no detach and attach by hand. Host-tested by tests/keyboard_link_host.c.
#ifndef SHENG_KEYBOARD_LINK_H
#define SHENG_KEYBOARD_LINK_H
#include <stdint.h>

#define KB_LINK_SETTLE_MS 1000u
enum kb_link_event {KbLinkNone, KbLinkAttached, KbLinkDetached, KbLinkInterrupted, KbLinkResumed, KbLinkAnnouncedAgain};
// announced_at: when the cover was last taken as announced (attach, resume, announced again); interruptions: since boot.
struct kb_link {uint8_t attached, interrupted; uint32_t announced_at, interruptions;};

// state: Wn8030.h's Wn8030Frame.attached (1 the cover is on, 0 it is off, -1 a state in between); now_ms may wrap.
static inline enum kb_link_event kb_link_report(struct kb_link *l, int state, uint32_t now_ms)
{
    if (!l->attached) {
        if (state != 1) return KbLinkNone;
        l->attached = 1; l->interrupted = 0; l->announced_at = now_ms;
        return KbLinkAttached;
    }
    if (state == 0) {l->attached = l->interrupted = 0; return KbLinkDetached;}
    if (state < 0) {
        if (l->interrupted) return KbLinkNone;
        l->interrupted = 1; ++l->interruptions;
        return KbLinkInterrupted;
    }
    if (l->interrupted) {l->interrupted = 0; l->announced_at = now_ms; return KbLinkResumed;}
    if (now_ms - l->announced_at < KB_LINK_SETTLE_MS) return KbLinkNone;
    l->announced_at = now_ms;
    return KbLinkAnnouncedAgain;
}

#endif
