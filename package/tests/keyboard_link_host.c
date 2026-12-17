// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of what the cover's connection reports ask of the driver (package/KeyboardLink.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../KeyboardLink.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void a_cover_that_is_off_only_attaches(void)
{
    struct kb_link l; memset(&l, 0, sizeof l);
    CHECK(kb_link_report(&l, 0, 100) == KbLinkNone && !l.attached);
    CHECK(kb_link_report(&l, -1, 200) == KbLinkNone && !l.attached && !l.interrupted && !l.interruptions);
    CHECK(kb_link_report(&l, 1, 300) == KbLinkAttached && l.attached && !l.interrupted);
}

static void a_cover_that_leaves_detaches(void)
{
    struct kb_link l; memset(&l, 0, sizeof l);
    kb_link_report(&l, 1, 300);
    CHECK(kb_link_report(&l, 0, 5000) == KbLinkDetached && !l.attached);
    CHECK(kb_link_report(&l, 0, 5001) == KbLinkNone);
    CHECK(kb_link_report(&l, 1, 5600) == KbLinkAttached);
}

// The failure this is for: the controller reports a state in between and then the cover again, without ever reporting it off.
static void a_link_that_drops_and_returns_resumes(void)
{
    struct kb_link l; memset(&l, 0, sizeof l);
    kb_link_report(&l, 1, 300);
    CHECK(kb_link_report(&l, -1, 60000) == KbLinkInterrupted && l.attached && l.interrupted && l.interruptions == 1);
    CHECK(kb_link_report(&l, -1, 60010) == KbLinkNone && l.interruptions == 1);   // reported once per interruption
    CHECK(kb_link_report(&l, 1, 60020) == KbLinkResumed && l.attached && !l.interrupted);   // however soon it returns
    CHECK(kb_link_report(&l, -1, 90000) == KbLinkInterrupted && l.interruptions == 2);
    CHECK(kb_link_report(&l, 1, 90500) == KbLinkResumed);
}

static void a_link_that_drops_and_then_leaves_detaches(void)
{
    struct kb_link l; memset(&l, 0, sizeof l);
    kb_link_report(&l, 1, 300);
    CHECK(kb_link_report(&l, -1, 60000) == KbLinkInterrupted);
    CHECK(kb_link_report(&l, 0, 60100) == KbLinkDetached && !l.attached && !l.interrupted);
    CHECK(kb_link_report(&l, 1, 61000) == KbLinkAttached && !l.interrupted);   // a new attach, not a resume
}

// An in-between report can be lost (one frame is read per interrupt): the cover announced again while it is on counts as well.
// The state the driver then sends must not start another round, so an announcement within a second of the last one is not one.
static void a_cover_announced_again_gets_its_state_again(void)
{
    struct kb_link l; memset(&l, 0, sizeof l);
    kb_link_report(&l, 1, 300);
    CHECK(kb_link_report(&l, 1, 800) == KbLinkNone);
    CHECK(kb_link_report(&l, 1, 300 + KB_LINK_SETTLE_MS - 1) == KbLinkNone);
    CHECK(kb_link_report(&l, 1, 300 + KB_LINK_SETTLE_MS) == KbLinkAnnouncedAgain && l.attached && !l.interrupted);
    CHECK(kb_link_report(&l, 1, 300 + KB_LINK_SETTLE_MS + 5) == KbLinkNone);
    // After a resume too.
    CHECK(kb_link_report(&l, -1, 50000) == KbLinkInterrupted);
    CHECK(kb_link_report(&l, 1, 50100) == KbLinkResumed);
    CHECK(kb_link_report(&l, 1, 50110) == KbLinkNone);
    CHECK(kb_link_report(&l, 1, 50100 + KB_LINK_SETTLE_MS) == KbLinkAnnouncedAgain);
    CHECK(l.interruptions == 1);
}

static void the_millisecond_count_may_wrap(void)
{
    struct kb_link l; memset(&l, 0, sizeof l);
    kb_link_report(&l, 1, 0xfffffe00u);
    CHECK(kb_link_report(&l, 1, 0xffffff00u) == KbLinkNone);              // 256 ms later
    CHECK(kb_link_report(&l, 1, 0x00000300u) == KbLinkAnnouncedAgain);    // 1280 ms later, past the wrap
}

int main(void)
{
    a_cover_that_is_off_only_attaches();
    a_cover_that_leaves_detaches();
    a_link_that_drops_and_returns_resumes();
    a_link_that_drops_and_then_leaves_detaches();
    a_cover_announced_again_gets_its_state_again();
    the_millisecond_count_may_wrap();
    printf("checks %u\n", checks);
    return 0;
}
