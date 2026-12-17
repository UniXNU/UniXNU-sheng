// SPDX-License-Identifier: BSD-2-Clause-Patent
// kern.unixnu_touch_diag (BootDiagExport.c): what the touch thread (TouchProbe.cpp) saw in one frame, as text: its counters, the
// fingers it tracks, and the frame's difference from the reference, node by node. A reader asks, the touch thread fills a snapshot
// after the next frame it processes, and the reader turns it into text here. Host-tested by tests/touch_diag_export_host.c.
#ifndef SHENG_TOUCH_DIAG_EXPORT_H
#define SHENG_TOUCH_DIAG_EXPORT_H
#include <stddef.h>
#include <stdint.h>

#define SHENG_TOUCH_DIAG_ROWS 40
#define SHENG_TOUCH_DIAG_COLUMNS 60
#define SHENG_TOUCH_DIAG_NODES (SHENG_TOUCH_DIAG_ROWS * SHENG_TOUCH_DIAG_COLUMNS)
#define SHENG_TOUCH_DIAG_SLOTS 12
#define SHENG_TOUCH_DIAG_ENDS 5
// Room for every node at seven characters and the lines before them.
#define SHENG_TOUCH_DIAG_TEXT 20480u

struct sheng_touch_snapshot {
    uint32_t frames;              // frames processed so far, this one included
    uint32_t type;                // this frame's type, 2 or 4
    int32_t contacts;             // contacts reported for it; -1 while the startup reference is collected
    uint32_t have_reference;
    uint32_t quiet_frames;        // frames since the last finger or palm, counted up to the settle time
    uint32_t reference_frames;    // frames that moved the reference
    uint32_t frames_by_type[2];   // type 2, type 4
    uint32_t holds_bridged, ends[SHENG_TOUCH_DIAG_ENDS], merges, peaks_max, peak_overflows;
    uint32_t rebuilds_lid, rebuilds_heal;   // reference rebuilds after the lid opened, and after abnormal frames
    uint32_t abnormal_frames, stylus_frames, lid_skipped, lid_stylus;   // the current run of consecutive abnormal frames, stylus frames, frames not read while the lid was closed, and stylus frames among those
    struct {int32_t tracking_id, age, missed, x, y;} slots[SHENG_TOUCH_DIAG_SLOTS];   // tracking_id 0: no finger
    int16_t reference[SHENG_TOUCH_DIAG_NODES];
    int16_t matrix[SHENG_TOUCH_DIAG_NODES];
};

static inline size_t sheng_touch_diag_str(char *line, size_t at, size_t cap, const char *text)
{
    while (*text && at < cap) line[at++] = *text++;
    return at;
}

// `name` (its separator and '=' included) and the value in decimal.
static inline size_t sheng_touch_diag_field(char *line, size_t at, size_t cap, const char *name, long value)
{
    char digits[24];
    unsigned count = 0;
    unsigned long rest = value < 0 ? 0ul - (unsigned long)value : (unsigned long)value;
    at = sheng_touch_diag_str(line, at, cap, name);
    do {digits[count++] = (char)('0' + rest % 10); rest /= 10;} while (rest);
    if (value < 0 && at < cap) line[at++] = '-';
    while (count && at < cap) line[at++] = digits[--count];
    return at;
}

// Adds the line and its newline to out when both fit; 0 when they do not.
static inline int sheng_touch_diag_line(char *out, size_t *total, size_t cap, const char *line, size_t length)
{
    if (*total + length + 1 > cap) return 0;
    for (size_t i = 0; i < length; ++i) out[*total + i] = line[i];
    *total += length;
    out[(*total)++] = '\n';
    return 1;
}

// The snapshot as text in out, whole lines only; the bytes written (at most cap). doze: requests, requests the firmware refused,
// wakes since the last request, the type of the last frame announced. fresh: the snapshot is of a frame that came after the reader
// asked. Lines: "touch frame", "touch ends", "touch rebuilds", "touch doze", "touch delta" (the frame minus the reference: its extremes as
// value@row,column and the nodes at or beyond the noise, peak and down thresholds in either direction), "slot N" for each tracked
// finger (0.1 px), then "row N:" with the delta of each of its sixty nodes.
static inline size_t sheng_touch_diag_text(const struct sheng_touch_snapshot *snapshot, const uint32_t doze[4], int fresh, char *out,
                                           size_t cap)
{
    static const char *const ends[SHENG_TOUCH_DIAG_ENDS] = {"touch ends none=", " far=", " weak=", " palm=", " taken="};
    static const int thresholds[3] = {100, 220, 300};
    char line[512];
    size_t total = 0, at;
    if (!snapshot || !doze || !out) return 0;

    at = sheng_touch_diag_field(line, 0, sizeof line, "touch frame fresh=", fresh ? 1 : 0);
    at = sheng_touch_diag_field(line, at, sizeof line, " frames=", snapshot->frames);
    at = sheng_touch_diag_field(line, at, sizeof line, " type=", snapshot->type);
    at = sheng_touch_diag_field(line, at, sizeof line, " contacts=", snapshot->contacts);
    at = sheng_touch_diag_field(line, at, sizeof line, " reference=", snapshot->have_reference);
    at = sheng_touch_diag_field(line, at, sizeof line, " quiet=", snapshot->quiet_frames);
    at = sheng_touch_diag_field(line, at, sizeof line, " reference-frames=", snapshot->reference_frames);
    at = sheng_touch_diag_field(line, at, sizeof line, " type2=", snapshot->frames_by_type[0]);
    at = sheng_touch_diag_field(line, at, sizeof line, " type4=", snapshot->frames_by_type[1]);
    if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;

    at = 0;
    for (unsigned i = 0; i < SHENG_TOUCH_DIAG_ENDS; ++i) at = sheng_touch_diag_field(line, at, sizeof line, ends[i], snapshot->ends[i]);
    at = sheng_touch_diag_field(line, at, sizeof line, " bridged=", snapshot->holds_bridged);
    at = sheng_touch_diag_field(line, at, sizeof line, " merges=", snapshot->merges);
    at = sheng_touch_diag_field(line, at, sizeof line, " peaks-max=", snapshot->peaks_max);
    at = sheng_touch_diag_field(line, at, sizeof line, " overflows=", snapshot->peak_overflows);
    if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;

    at = sheng_touch_diag_field(line, 0, sizeof line, "touch rebuilds lid=", snapshot->rebuilds_lid);
    at = sheng_touch_diag_field(line, at, sizeof line, " heal=", snapshot->rebuilds_heal);
    at = sheng_touch_diag_field(line, at, sizeof line, " abnormal-run=", snapshot->abnormal_frames);
    at = sheng_touch_diag_field(line, at, sizeof line, " stylus=", snapshot->stylus_frames);
    at = sheng_touch_diag_field(line, at, sizeof line, " lid-skipped=", snapshot->lid_skipped);
    at = sheng_touch_diag_field(line, at, sizeof line, " lid-stylus=", snapshot->lid_stylus);
    if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;

    at = sheng_touch_diag_field(line, 0, sizeof line, "touch doze requests=", doze[0]);
    at = sheng_touch_diag_field(line, at, sizeof line, " refused=", doze[1]);
    at = sheng_touch_diag_field(line, at, sizeof line, " wakes=", doze[2]);
    at = sheng_touch_diag_field(line, at, sizeof line, " announced=", doze[3]);
    if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;

    int low = 0, high = 0, low_at = 0, high_at = 0;
    unsigned over[3] = {0, 0, 0}, under[3] = {0, 0, 0};
    for (int i = 0; i < SHENG_TOUCH_DIAG_NODES; ++i) {
        const int delta = (int)snapshot->matrix[i] - (int)snapshot->reference[i];
        if (!i || delta < low) {low = delta; low_at = i;}
        if (!i || delta > high) {high = delta; high_at = i;}
        for (unsigned t = 0; t < 3; ++t) {
            if (delta >= thresholds[t]) ++over[t];
            if (delta <= -thresholds[t]) ++under[t];
        }
    }
    at = sheng_touch_diag_field(line, 0, sizeof line, "touch delta min=", low);
    at = sheng_touch_diag_field(line, at, sizeof line, "@", low_at / SHENG_TOUCH_DIAG_COLUMNS);
    at = sheng_touch_diag_field(line, at, sizeof line, ",", low_at % SHENG_TOUCH_DIAG_COLUMNS);
    at = sheng_touch_diag_field(line, at, sizeof line, " max=", high);
    at = sheng_touch_diag_field(line, at, sizeof line, "@", high_at / SHENG_TOUCH_DIAG_COLUMNS);
    at = sheng_touch_diag_field(line, at, sizeof line, ",", high_at % SHENG_TOUCH_DIAG_COLUMNS);
    at = sheng_touch_diag_field(line, at, sizeof line, " over100=", over[0]);
    at = sheng_touch_diag_field(line, at, sizeof line, " over220=", over[1]);
    at = sheng_touch_diag_field(line, at, sizeof line, " over300=", over[2]);
    at = sheng_touch_diag_field(line, at, sizeof line, " under100=", under[0]);
    at = sheng_touch_diag_field(line, at, sizeof line, " under220=", under[1]);
    at = sheng_touch_diag_field(line, at, sizeof line, " under300=", under[2]);
    if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;

    for (int slot = 0; slot < SHENG_TOUCH_DIAG_SLOTS; ++slot) {
        if (!snapshot->slots[slot].tracking_id) continue;
        at = sheng_touch_diag_field(line, 0, sizeof line, "slot ", slot);
        at = sheng_touch_diag_field(line, at, sizeof line, " id=", snapshot->slots[slot].tracking_id);
        at = sheng_touch_diag_field(line, at, sizeof line, " age=", snapshot->slots[slot].age);
        at = sheng_touch_diag_field(line, at, sizeof line, " missed=", snapshot->slots[slot].missed);
        at = sheng_touch_diag_field(line, at, sizeof line, " x=", snapshot->slots[slot].x);
        at = sheng_touch_diag_field(line, at, sizeof line, " y=", snapshot->slots[slot].y);
        if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;
    }
    for (int row = 0; row < SHENG_TOUCH_DIAG_ROWS; ++row) {
        at = sheng_touch_diag_field(line, 0, sizeof line, "row ", row);
        at = sheng_touch_diag_str(line, at, sizeof line, ":");
        for (int column = 0; column < SHENG_TOUCH_DIAG_COLUMNS; ++column) {
            const int node = row * SHENG_TOUCH_DIAG_COLUMNS + column;
            at = sheng_touch_diag_field(line, at, sizeof line, " ", (int)snapshot->matrix[node] - (int)snapshot->reference[node]);
        }
        if (!sheng_touch_diag_line(out, &total, cap, line, at)) return total;
    }
    return total;
}

#endif
