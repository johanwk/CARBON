/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Chord naming for the chord dial. See chord_name.h. */
#include "chord_name.h"
#include <stdio.h>

#define B(n) (1u << (n))
#define FIFTH B(7)

// Chord shapes relative to the root, simplest first (the table order is
// the last tie-breaker). All entries include the root.
static const struct {
    uint16_t mask;
    char suffix[8];
} chord_shapes[] = {
    {B(0)|B(4)|B(7), ""},
    {B(0)|B(3)|B(7), "m"},
    {B(0)|B(3)|B(6), "dim"},
    {B(0)|B(4)|B(8), "aug"},
    {B(0)|B(2)|B(7), "sus2"},
    {B(0)|B(5)|B(7), "sus4"},
    {B(0)|B(4)|B(7)|B(10), "7"},
    {B(0)|B(4)|B(7)|B(11), "maj7"},
    {B(0)|B(3)|B(7)|B(10), "m7"},
    {B(0)|B(4)|B(7)|B(9), "6"},
    {B(0)|B(3)|B(7)|B(9), "m6"},
    {B(0)|B(3)|B(6)|B(10), "m7b5"},
    {B(0)|B(3)|B(6)|B(9), "dim7"},
    {B(0)|B(3)|B(7)|B(11), "mMaj7"},
    {B(0)|B(5)|B(7)|B(10), "7sus4"},
    {B(0)|B(4)|B(8)|B(10), "aug7"},
    {B(0)|B(4)|B(6)|B(10), "7b5"},
    {B(0)|B(2)|B(4)|B(7), "add9"},
    {B(0)|B(2)|B(3)|B(7), "madd9"},
    {B(0)|B(2)|B(4)|B(7)|B(10), "9"},
    {B(0)|B(2)|B(4)|B(7)|B(11), "maj9"},
    {B(0)|B(2)|B(3)|B(7)|B(10), "m9"},
    {B(0)|B(2)|B(4)|B(7)|B(9), "6/9"},
    {B(0)|B(1)|B(4)|B(7)|B(10), "7b9"},
    {B(0)|B(3)|B(4)|B(7)|B(10), "7#9"},
    {B(0)|B(4)|B(6)|B(7)|B(10), "7#11"},
    {B(0)|B(4)|B(6)|B(7)|B(11), "maj7#11"},
    {B(0)|B(2)|B(3)|B(5)|B(7)|B(10), "m11"},
    {B(0)|B(2)|B(4)|B(6)|B(7)|B(11), "maj9#11"},
    {B(0)|B(2)|B(4)|B(7)|B(9)|B(10), "13"},
};
#define CHORD_NUM_SHAPES ((int)(sizeof(chord_shapes) / sizeof(chord_shapes[0])))

static const char chord_pc_names[12][3] = {"C", "C#", "D", "D#", "E", "F",
    "F#", "G", "G#", "A", "A#", "B"};
static const char chord_intervals[12][3] = {"", "m2", "M2", "m3", "M3", "P4",
    "TT", "P5", "m6", "M6", "m7", "M7"};

static int chord_count(uint16_t mask) {
    int n = 0;
    for(; mask; mask &= mask - 1) n++;
    return n;
}
static uint16_t chord_rotate(uint16_t mask, int down) {
    mask &= 0xfff;
    return (uint16_t)(((mask >> down) | (mask << (12 - down))) & 0xfff);
}

int chord_name(uint16_t mask, int bass, int key_root, uint16_t scale_mask,
        char out[CHORD_NAME_LEN]) {
    int best_score = -1, best_root = -1, best_shape = -1, ambiguous = 0;
    int root_score[12];
    int r, i, n;
    mask &= 0xfff;
    for(i = 0; i < 12; i++) root_score[i] = -1;
    out[0] = 0;
    n = chord_count(mask);
    if(bass < 0 || bass > 11 || !(mask & B(bass))) {
        bass = -1;
        for(i = 0; i < 12 && bass < 0; i++) if(mask & B(i)) bass = i;
    }
    if(n < 2) return CHORD_NAME_NONE;
    if(n == 2) {
        int other = 0;
        for(i = 1; i < 12; i++) if(mask & B((bass + i) % 12)) other = i;
        snprintf(out, CHORD_NAME_LEN, "%s", chord_intervals[other]);
        return CHORD_NAME_INTERVAL;
    }
    for(i = 0; i < 12; i++) {
        r = (bass + i) % 12;
        if(!(mask & B(r))) continue;
        uint16_t rel = chord_rotate(mask, r);
        for(int s = 0; s < CHORD_NUM_SHAPES; s++) {
            uint16_t shape = chord_shapes[s].mask;
            // Only a seventh chord may drop its fifth (F A D is Dm/F, not F6).
            uint16_t optional = (shape & (B(10) | B(11))) ? (shape & FIFTH) : 0;
            if(rel & ~shape) continue;  // a note the shape cannot explain
            uint16_t missing = shape & ~rel;
            if(missing & ~optional) continue;
            // tier: bass is root, complete; detail: in scale, key root
            int tier = (r == bass) * 2 + !missing;
            int detail = (key_root >= 0 && (scale_mask & B(r))) * 2 +
                (key_root == r);
            int score = (tier * 4 + detail) * 64 + (63 - s);
            if(score > root_score[r]) root_score[r] = score;
            if(score > best_score) {best_score = score; best_root = r; best_shape = s;}
        }
    }
    if(best_shape < 0) return CHORD_NAME_NONE;
    // "~": another root fits equally well on bass and completeness, e.g.
    // symmetric chords (dim7, aug) or no candidate root in the bass.
    // Plain inversions (C6 vs Am7/C) are settled by the bass: no "~".
    for(r = 0; r < 12; r++)
        if(r != best_root && root_score[r] >= 0 &&
                (root_score[r] >> 8) == (best_score >> 8))
            ambiguous = 1;
    if(best_root == bass)
        snprintf(out, CHORD_NAME_LEN, "%s%s", chord_pc_names[best_root],
            chord_shapes[best_shape].suffix);
    else
        snprintf(out, CHORD_NAME_LEN, "%s%s/%s", chord_pc_names[best_root],
            chord_shapes[best_shape].suffix, chord_pc_names[bass]);
    return CHORD_NAME_CHORD | (ambiguous ? CHORD_NAME_AMBIGUOUS : 0);
}
