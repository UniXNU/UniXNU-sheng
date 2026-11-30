#include <stdio.h>
#include <stdlib.h>
#include "../TouchDoze.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void success_and_wake(void)
{
    struct touch_doze_state state = {0, 0, false};
    CHECK(touch_doze_wake(&state, 9, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 10, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, 10, true);
    CHECK(state.asked);
    CHECK(touch_doze_wake(&state, 11, 10, false) == TouchDozeWake);
}

static void failure_then_retry(void)
{
    struct touch_doze_state state = {0, 0, false};
    CHECK(touch_doze_wake(&state, 9, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 10, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, 10, false);
    CHECK(!state.asked);
    for (uint64_t now = 11; now < 20; ++now)
        CHECK(touch_doze_wake(&state, now, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 20, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, 20, true);
    CHECK(touch_doze_wake(&state, 21, 10, false) == TouchDozeWake);
}

static void sustained_failure(void)
{
    struct touch_doze_state state = {0, 0, false};
    unsigned attempts = 0;
    for (uint64_t now = 1; now <= 1200; ++now) {
        enum touch_doze_action action = touch_doze_wake(&state, now, 120, false);
        CHECK(action != TouchDozeWake);
        if (action == TouchDozeAttempt) {
            CHECK(now == (uint64_t)(attempts + 1) * 120);
            ++attempts;
            touch_doze_result(&state, now, false);
        }
    }
    CHECK(attempts == 10);
}

static void resets(void)
{
    struct touch_doze_state state = {0, 0, false};
    CHECK(touch_doze_wake(&state, 9, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 10, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, 10, true);
    touch_doze_contact(&state, 11);
    CHECK(!state.asked);
    CHECK(touch_doze_wake(&state, 11, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 18, 10, false) == TouchDozeNone);
    /* now - last_contact == 10 (>= 10) and now - last_wake == 3 (< 10): only scripted_down blocks doze */
    CHECK(touch_doze_wake(&state, 21, 10, true) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 22, 10, false) == TouchDozeAttempt);
    touch_doze_contact(&state, 22);
    CHECK(touch_doze_wake(&state, 23, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 32, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, 32, true);
    CHECK(touch_doze_wake(&state, 42, 10, false) == TouchDozeNone);
    CHECK(!state.asked);
    CHECK(state.last_contact == 42);
    CHECK(touch_doze_wake(&state, 51, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, 52, 10, false) == TouchDozeAttempt);
}

static void wraparound(void)
{
    const uint64_t base = UINT64_MAX - 4;
    struct touch_doze_state state = {base, base, false};
    CHECK(touch_doze_wake(&state, base + 9, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, base + 10, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, base + 10, false);
    CHECK(!state.asked);
    CHECK(touch_doze_wake(&state, base + 19, 10, false) == TouchDozeNone);
    CHECK(touch_doze_wake(&state, base + 20, 10, false) == TouchDozeAttempt);
    touch_doze_result(&state, base + 20, true);
    CHECK(touch_doze_wake(&state, base + 21, 10, false) == TouchDozeWake);
}

int main(void)
{
    success_and_wake();
    failure_then_retry();
    sustained_failure();
    resets();
    wraparound();
    printf("checks %u\n", checks);
    return 0;
}
