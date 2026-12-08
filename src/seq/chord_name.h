/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Chord naming for the chord dial (display only; see CHORD-DIAL.org).
 *
 * Input is a 12-bit pitch-class mask (bit 0 = C), the bass pitch class
 * and the key (root -1 = none, scale mask relative to C). Every sounding
 * pitch class must be explained by the chord shape; only the fifth of a
 * chord with a seventh may be missing. Tie-breakers, in order: the
 * bass is the root, the root is in the scale, the root is the key root,
 * the simpler chord. Pure integer code, no state.
 */
#ifndef CHORD_NAME_H
#define CHORD_NAME_H

#include <inttypes.h>

#define CHORD_NAME_LEN 16  // longest: "C#maj9#11/G#" + NUL

// result flags
#define CHORD_NAME_NONE 0       // nothing to show (0-1 pitch classes, no match)
#define CHORD_NAME_CHORD 1      // a chord name
#define CHORD_NAME_INTERVAL 2   // two pitch classes: interval from the bass
#define CHORD_NAME_AMBIGUOUS 4  // with CHORD: a different root scored nearly as well

// Name the pitch classes in mask. bass = lowest sounding pitch class
// (0-11; -1 = unknown). key_root -1 = no key; scale_mask = pitch classes
// of the key, absolute (bit 0 = C). out receives "" for CHORD_NAME_NONE.
int chord_name(uint16_t mask, int bass, int key_root, uint16_t scale_mask,
    char out[CHORD_NAME_LEN]);

#endif
