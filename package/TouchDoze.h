#ifndef SHENG_TOUCH_DOZE_H
#define SHENG_TOUCH_DOZE_H

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

struct touch_doze_state {
    uint64_t last_contact;
    uint64_t last_wake;
    bool asked;
};

static inline void touch_doze_contact(struct touch_doze_state *state, uint64_t now)
{
    state->last_contact = now;
    state->asked = false;
}

enum touch_doze_action {TouchDozeNone, TouchDozeAttempt, TouchDozeWake};

static inline enum touch_doze_action touch_doze_wake(struct touch_doze_state *state, uint64_t now,
                                                      uint64_t doze_after, bool scripted_down)
{
    if (now - state->last_wake >= doze_after) touch_doze_contact(state, now);
    state->last_wake = now;
    if (state->asked) return TouchDozeWake;
    if (!scripted_down && now - state->last_contact >= doze_after) return TouchDozeAttempt;
    return TouchDozeNone;
}

static inline void touch_doze_result(struct touch_doze_state *state, uint64_t now, bool success)
{
    if (success) state->asked = true;
    else state->last_contact = now;
}

#endif
