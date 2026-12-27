/* CARBON glide choices and bounded fixed-point curves.
 * Copyright 2026 Johan W. SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef GLIDE_H
#define GLIDE_H
#include <stdint.h>
#define GLIDE_MAX 8
#define GLIDE_LINEAR 64
// Private CV-only Note On encoding: len=flag|curve, data0=choice<<7|note.
#define GLIDE_CV_FLAG 0x80
// Private CV-only drum hit (DRUM track, ABCD): len=DRUM_CV_LEN; the pair
// shows velocity on CV and the gate, whatever the pair's SYS mode.
#define DRUM_CV_LEN 0x40
static inline int glide_ticks(int choice) {
    return choice > 0 && choice <= GLIDE_MAX ? 3 << (choice - 1) : 0;
}
static inline const char *glide_label(int choice) {
    static const char *const labels[] = {
        "Off", "1/128", "1/64", "1/32", "1/16", "1/8", "1/4", "1/2", "1/1"
    };
    return choice >= 0 && choice <= GLIDE_MAX ? labels[choice] : "?";
}
/* Q16 progress, inclusive endpoints. Keep the original quadratic blend
 * through the middle half; fade the outer ranges towards eighth-power
 * easing. Mirror time for fast starts. No floating point in the CV tick. */
static inline uint32_t glide_curve(uint32_t u, unsigned curve) {
    uint32_t bend;
    if(u >= 65536) return 65536;
    if(curve > 127) curve = 127;
    bend = (uint64_t)u * (65536 - u) >> 16;
    uint32_t base = curve < 64 ? u - bend * (64 - curve) / 64
        : u + bend * (curve - 64) / 63;
    if((curve >= 32 && curve <= 96) || !u) return base;
    // Interior values are strictly below 65536, so each square fits uint32_t.
    uint32_t x = curve < 64 ? u : 65536 - u;
    for(int i=0; i<3; i++) x = (x*x + 32768u) >> 16;
    uint32_t extreme = curve < 64 ? x : 65536 - x;
    unsigned weight = curve < 64 ? 32 - curve : curve - 96;
    unsigned span = curve < 64 ? 32 : 31;
    return (base*(span-weight) + extreme*weight + span/2) / span;
}
#endif
