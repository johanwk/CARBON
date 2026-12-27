/*
 * CARBON MIDI Output Processing
 *
 * Written by: Andrew Kilpatrick
 * Copyright 2015: Kilpatrick Audio
 *
 * CARBON is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * CARBON is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with CARBON.  If not, see <http://www.gnu.org/licenses/>.
 *
 */
#ifndef OUTPROC_H
#define OUTPROC_H

#include "../midi/midi_utils.h"
#include <inttypes.h>

// output delivery
#define OUTPROC_DELIVER_A 0
#define OUTPROC_DELIVER_B 1
#define OUTPROC_DELIVER_BOTH 2
// outproc processing state
#define OUTPROC_OUTPUT_RAW 0
#define OUTPROC_OUTPUT_PROCESSED 1

// init the output processor
void outproc_init(void);
// Read-only pitch calculation shared by output and grid preview.
int outproc_preview_pitch(int track, int note);
// Release track priority at song/scene/position boundaries; keep sounding ramps.
void outproc_reset_glide_owners(void);

// the transpose changed on a track
void outproc_transpose_changed(int scene, int track);

// the tonality changed on a track
void outproc_tonality_changed(int scene, int track);

// Refresh pitch parameters together; held voices retain their output pitches.
void outproc_pitch_changed(int scene, int track);
void outproc_root_changed(void);

// deliver a track message to assigned outputs
void outproc_deliver_msg(int scene, int track, 
    struct midi_msg *msg, int deliver, int process);

// Sequenced attack with captured step-local glide settings.
void outproc_deliver_glide(int scene, int track, struct midi_msg *msg, int duration, int curve);
void outproc_deliver_arp(int scene,int track,struct midi_msg *msg,int duration,int curve,int rotate);
void outproc_check_cv_routes(void);

// stop all notes on a track
void outproc_stop_all_notes(int track);

// Display only (chord dial). Note sets are 128 bits, bit n = output note n.
// Notes sounding now on a track (after scale/root/transpose).
void outproc_get_sounding(int track, uint32_t notes[4]);
// Notes attacked since the previous call (cleared by the read).
void outproc_take_heard(int track, uint32_t notes[4]);
// Key that quantizes the track now: root 0-11 or -1 (off), tonality SCALE_*.
void outproc_get_key(int track, int *root, int *tonality);

#endif

