/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef VOICE_LEADING_H
#define VOICE_LEADING_H
#include <stdint.h>

// Rows are attacks in arrival order; columns are physical voices. Distance is
// signed, in 1/64 semitones. A negative position is valid (below middle C).
struct voice_costs {
    int16_t distance[4][4];
    int16_t position[4];
    uint8_t pitch[4];
    unsigned available, history;
};

// Enumerate injections, not nearest neighbours. At most 4! complete choices.
// Visit lower output indices first; exact ties keep that deterministic order.
static inline void voice_lead(const struct voice_costs *cost, int count, uint8_t result[4]) {
    uint8_t trial[4] = {0};
    unsigned used = 0, best_new = 5, best_motion = 0, best_moves = 0, best_cross = 0;
    int depth = 0;
    while(depth >= 0) {
        if(depth == count) {
            unsigned fresh = 0, motion = 0, moves = 0, cross = 0;
            for(int i=0; i<count; i++) {
                int a = trial[i];
                if(!(cost->history & (1u<<a))) { fresh++; continue; }
                int d = cost->distance[i][a];
                motion += d*d;
                moves += d != 0;
                for(int j=0; j<i; j++) {
                    int b = trial[j];
                    if((cost->history & (1u<<b)) && (cost->position[a]-cost->position[b]) *
                            (cost->pitch[i]-cost->pitch[j]) < 0) cross++;
                }
            }
            if(fresh < best_new || (fresh == best_new && (motion < best_motion ||
                    (motion == best_motion && (moves < best_moves ||
                    (moves == best_moves && cross < best_cross)))))) {
                best_new=fresh; best_motion=motion; best_moves=moves; best_cross=cross;
                for(int i=0; i<count; i++) result[i]=trial[i];
            }
        } else {
            while(trial[depth]<4 && !((cost->available & ~used) & (1u<<trial[depth]))) trial[depth]++;
            if(trial[depth]<4) {
                used |= 1u<<trial[depth];
                if(++depth < count) trial[depth]=0;
                continue;
            }
        }
        if(--depth >= 0) {
            used &= ~(1u<<trial[depth]);
            trial[depth]++;
        }
    }
}
#endif
