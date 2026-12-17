// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of kern.unixnu_touch_diag's text (package/TouchDiagExport.h): one frame of the touch thread, its counters and fingers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../TouchDiagExport.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static struct sheng_touch_snapshot snapshot;
static char text[SHENG_TOUCH_DIAG_TEXT + 1];

// The line that starts with `prefix`, without its newline, or NULL.
static const char *line(const char *prefix)
{
    static char found[1024];
    const size_t length = strlen(prefix);
    for (const char *at = text; *at;) {
        const char *end = strchr(at, '\n');
        if (!end) break;
        if ((size_t)(end - at) >= length && !memcmp(at, prefix, length)) {
            const size_t bytes = (size_t)(end - at) < sizeof found - 1 ? (size_t)(end - at) : sizeof found - 1;
            memcpy(found, at, bytes);
            found[bytes] = 0;
            return found;
        }
        at = end + 1;
    }
    return NULL;
}

int main(void)
{
    const uint32_t doze[4] = {7, 1, 3, 4};
    snapshot.frames = 1234; snapshot.type = 4; snapshot.contacts = 2; snapshot.have_reference = 1;
    snapshot.quiet_frames = 0; snapshot.reference_frames = 456;
    snapshot.frames_by_type[0] = 34; snapshot.frames_by_type[1] = 1200;
    snapshot.holds_bridged = 3; snapshot.merges = 4; snapshot.peaks_max = 5; snapshot.peak_overflows = 6;
    snapshot.rebuilds_lid = 2; snapshot.rebuilds_heal = 1; snapshot.abnormal_frames = 17; snapshot.stylus_frames = 345; snapshot.lid_skipped = 6789; snapshot.lid_stylus = 42;
    for (unsigned i = 0; i < SHENG_TOUCH_DIAG_ENDS; ++i) snapshot.ends[i] = 10 + i;
    snapshot.slots[0].tracking_id = 1; snapshot.slots[0].age = 400; snapshot.slots[0].x = 15240; snapshot.slots[0].y = 10160;
    snapshot.slots[5].tracking_id = 2; snapshot.slots[5].age = 9; snapshot.slots[5].missed = 2; snapshot.slots[5].x = 30000;
    snapshot.slots[5].y = 12;
    for (unsigned i = 0; i < SHENG_TOUCH_DIAG_NODES; ++i) {snapshot.reference[i] = 5000; snapshot.matrix[i] = 5000;}
    snapshot.matrix[20 * SHENG_TOUCH_DIAG_COLUMNS + 30] = 5912;   // a finger: 912, 310 and 230 above the reference
    snapshot.matrix[20 * SHENG_TOUCH_DIAG_COLUMNS + 31] = 5310;
    snapshot.matrix[21 * SHENG_TOUCH_DIAG_COLUMNS + 30] = 5230;
    snapshot.matrix[19 * SHENG_TOUCH_DIAG_COLUMNS + 30] = 5100;
    snapshot.matrix[8 * SHENG_TOUCH_DIAG_COLUMNS + 50] = 4650;    // far nodes below it: -350, -220, -100
    snapshot.matrix[8 * SHENG_TOUCH_DIAG_COLUMNS + 51] = 4780;
    snapshot.matrix[9 * SHENG_TOUCH_DIAG_COLUMNS + 50] = 4900;
    snapshot.matrix[39 * SHENG_TOUCH_DIAG_COLUMNS + 59] = 4999;

    size_t length = sheng_touch_diag_text(&snapshot, doze, 1, text, SHENG_TOUCH_DIAG_TEXT);
    CHECK(length > 0 && length <= SHENG_TOUCH_DIAG_TEXT && text[length - 1] == '\n');
    text[length] = 0;
    CHECK(!strcmp(line("touch frame "), "touch frame fresh=1 frames=1234 type=4 contacts=2 reference=1 quiet=0 reference-frames=456 type2=34 type4=1200"));
    CHECK(!strcmp(line("touch ends "), "touch ends none=10 far=11 weak=12 palm=13 taken=14 bridged=3 merges=4 peaks-max=5 overflows=6"));
    CHECK(!strcmp(line("touch rebuilds "), "touch rebuilds lid=2 heal=1 abnormal-run=17 stylus=345 lid-skipped=6789 lid-stylus=42"));
    CHECK(!strcmp(line("touch doze "), "touch doze requests=7 refused=1 wakes=3 announced=4"));
    // Where the frame is furthest from the reference (row,column), and how many nodes are beyond each threshold.
    CHECK(!strcmp(line("touch delta "),
                  "touch delta min=-350@8,50 max=912@20,30 over100=4 over220=3 over300=2 under100=3 under220=2 under300=1"));
    CHECK(!strcmp(line("slot 0 "), "slot 0 id=1 age=400 missed=0 x=15240 y=10160"));
    CHECK(!strcmp(line("slot 5 "), "slot 5 id=2 age=9 missed=2 x=30000 y=12"));
    CHECK(!line("slot 1 "));
    // Every row of the delta, sixty values each.
    unsigned rows = 0;
    for (unsigned row = 0; row < SHENG_TOUCH_DIAG_ROWS; ++row) {
        char prefix[16];
        snprintf(prefix, sizeof prefix, "row %u:", row);
        const char *found = line(prefix);
        CHECK(found);
        unsigned values = 0;
        for (const char *at = strchr(found, ':') + 1; *at; ++at) if (*at == ' ') ++values;
        CHECK(values == SHENG_TOUCH_DIAG_COLUMNS);
        ++rows;
    }
    CHECK(rows == SHENG_TOUCH_DIAG_ROWS);
    CHECK(strstr(line("row 20:"), " 0 912 310 0 "));
    CHECK(strstr(line("row 8:"), " 0 -350 -220 0 "));
    const char *last = line("row 39:");
    CHECK(!strcmp(last + strlen(last) - 5, " 0 -1"));

    // A frame from before the reader asked says so, and a negative contact count (the startup reference) is printed as it is.
    snapshot.contacts = -1;
    length = sheng_touch_diag_text(&snapshot, doze, 0, text, SHENG_TOUCH_DIAG_TEXT);
    text[length] = 0;
    CHECK(strstr(line("touch frame "), "fresh=0 ") && strstr(line("touch frame "), " contacts=-1 "));

    // Every node at its widest still fits.
    for (unsigned i = 0; i < SHENG_TOUCH_DIAG_NODES; ++i) {snapshot.reference[i] = 32767; snapshot.matrix[i] = -32768;}
    length = sheng_touch_diag_text(&snapshot, doze, 1, text, SHENG_TOUCH_DIAG_TEXT);
    CHECK(length <= SHENG_TOUCH_DIAG_TEXT);
    text[length] = 0;
    CHECK(line("row 39:") && strstr(line("row 39:"), " -65535 -65535"));

    // Too little room keeps whole lines; none at all, or nothing to read, writes nothing.
    length = sheng_touch_diag_text(&snapshot, doze, 1, text, 300);
    CHECK(length > 0 && length <= 300 && text[length - 1] == '\n');
    CHECK(sheng_touch_diag_text(&snapshot, doze, 1, text, 0) == 0);
    CHECK(sheng_touch_diag_text(NULL, doze, 1, text, SHENG_TOUCH_DIAG_TEXT) == 0);
    CHECK(sheng_touch_diag_text(&snapshot, doze, 1, NULL, SHENG_TOUCH_DIAG_TEXT) == 0);
    printf("touch diag export: %u checks\n", checks);
    return 0;
}
