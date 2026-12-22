// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the touch controller check after a display wake (package/TouchWake.h).
#include <stdio.h>
#include <stdlib.h>
#include "../TouchWake.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void moving_counter_is_live(void)
{
    const struct touch_wake_peek steady[TOUCH_WAKE_PEEKS] = {{true, 100}, {true, 101}, {true, 102}};
    const struct touch_wake_peek late[TOUCH_WAKE_PEEKS] = {{true, 100}, {true, 100}, {true, 101}};
    const struct touch_wake_peek wrap[TOUCH_WAKE_PEEKS] = {{true, 0xffff}, {true, 0}, {true, 1}};
    CHECK(touch_wake_scan_live(true, steady, TOUCH_WAKE_PEEKS));
    CHECK(touch_wake_scan_live(true, late, TOUCH_WAKE_PEEKS));
    CHECK(touch_wake_scan_live(true, wrap, TOUCH_WAKE_PEEKS));
}

// The regression: the panel-on notification rebuilds the reference before the wake check, which used to compare one peek
// with the counter that rebuild had just cleared. A stopped controller then passed on every wake and was never reloaded.
static void stopped_controller_is_not_live(void)
{
    const struct touch_wake_peek frozen[TOUCH_WAKE_PEEKS] = {{true, 4321}, {true, 4321}, {true, 4321}};
    const struct touch_wake_peek zero[TOUCH_WAKE_PEEKS] = {{true, 0}, {true, 0}, {true, 0}};
    CHECK(!touch_wake_scan_live(true, frozen, TOUCH_WAKE_PEEKS));
    CHECK(!touch_wake_scan_live(true, zero, TOUCH_WAKE_PEEKS));
}

static void unreadable_controller_is_not_live(void)
{
    const struct touch_wake_peek moving[TOUCH_WAKE_PEEKS] = {{true, 1}, {true, 2}, {true, 3}};
    const struct touch_wake_peek none[TOUCH_WAKE_PEEKS] = {{false, 1}, {false, 2}, {false, 3}};
    const struct touch_wake_peek one[TOUCH_WAKE_PEEKS] = {{false, 1}, {true, 2}, {false, 3}};
    const struct touch_wake_peek gap[TOUCH_WAKE_PEEKS] = {{true, 1}, {false, 9}, {true, 3}};
    CHECK(!touch_wake_scan_live(false, moving, TOUCH_WAKE_PEEKS));
    CHECK(!touch_wake_scan_live(true, none, TOUCH_WAKE_PEEKS));
    CHECK(!touch_wake_scan_live(true, one, TOUCH_WAKE_PEEKS));
    CHECK(touch_wake_scan_live(true, gap, TOUCH_WAKE_PEEKS));
    CHECK(!touch_wake_scan_live(true, moving, 1));
    CHECK(!touch_wake_scan_live(true, moving, 0));
}

int main(void)
{
    moving_counter_is_live();
    stopped_controller_is_not_live();
    unreadable_controller_is_not_live();
    printf("checks %u\n", checks);
    return 0;
}
