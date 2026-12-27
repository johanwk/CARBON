/*
 * CARBON Sequencer Engine
 *
 * Written by: Andrew Kilpatrick
 * Copyright 2015: Kilpatrick Audio
 *
 * This file is part of CARBON.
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
#ifndef SEQ_ENGINE_H
#define SEQ_ENGINE_H
#include "humanize.h"

int seq_engine_humanize_get(int track, int param);
int seq_engine_humanize_arp_delay(int track);
int seq_engine_humanize_arp_velocity(int track, int velocity);
void seq_engine_humanize_set(int track, int param, int value);

#include "seq_ctrl.h"
#include "../midi/midi_utils.h"
#include <inttypes.h>

//
// song mode state
//
struct song_mode_state {
    int enable;  // 0 = disable, 1 = enable
    int current_entry;  // the current song list entry to play from (or -1 if null)
    int current_scene;  // the current scene associated with this entry
    int beat_count;  // number of beats that has been played on this entry
    int total_beats;  // total number of beats to play for this entry
};

// init the sequencer engine
void seq_engine_init(void);

// realtime tasks for the engine - handling keyboard input
void seq_engine_timer_task(void);

// run the sequencer - called on each clock tick
void seq_engine_run(uint32_t tick_count);

// the sequencer has been started or stopped
void seq_engine_set_run_state(int run);

// stop notes on a particular track
// this is used when changing MIDI channels or ports
void seq_engine_stop_notes(int track);

// stop live notes
// this is used when adjusting the key split, etc.
void seq_engine_stop_live_notes(void);

// reset an individual track
// this resets the playback position of a track
void seq_engine_reset_track(int track);

// get the current scene
int seq_engine_get_current_scene(void);
// Live recording timing (device preference, not stored in the song):
// STEP = nearest step, no delay (classic); FINE = step played in plus a
// step-relative delay (1/8..7/8).
#define SEQ_REC_TIMING_STEP 0
#define SEQ_REC_TIMING_FINE 1
#define SEQ_REC_TIMING_MAX 1
void seq_engine_set_rec_timing(int mode);
int seq_engine_get_rec_timing(void);
// Place a recorded attack: rel = ticks from the first region step's start
// (may be negative, down to -size/2). Returns the region index 0..len-1
// and the note delay (SEQ_START_DELAY_INHERIT = on the step).
int seq_engine_record_place(int mode, int rel, int size, int len, int *delay);
// Pending realtime take on a DRUM track (display only): fills up to max
// hits (pitch, step, velocity) that the end-of-pass write would place.
// Returns 0 unless track is the recorded track and RT recording is active.
int seq_engine_record_preview(int track, uint8_t *pitch, uint8_t *step,
    uint8_t *velocity, int max);

// effective runtime parameters (including transient internal CC automation)
int seq_engine_get_effective_motion_start(int track);
// Elapsed ticks within the current step (the engine advances step_pos ahead).
int seq_engine_step_elapsed(int track);
int seq_engine_get_effective_motion_length(int track);
int seq_engine_get_effective_pattern_type(int track);
int seq_engine_get_effective_euclidean_density(int track);
int seq_engine_get_effective_euclidean_rotation(int track);

// Transient Hrm values for the active scene; saved defaults otherwise.
int seq_engine_get_effective_root(int scene);
int seq_engine_get_effective_tonality(int scene, int track);

// External transient harmony values in Hrm's direct-choice encoding.
void seq_engine_remote_harmony_scale(int track, int value);
void seq_engine_remote_harmony_root(int value);

// External transient voicing controls (direct track, no Bias fan-out).
void seq_engine_remote_inversion(int track, int rotations);
void seq_engine_remote_compact(int track, int compact);

// change the scene
void seq_engine_change_scene(int scene);

// handle state change
void seq_engine_handle_state_change(int event_type, int *data, int data_len);

// the step record position was manually changed
void seq_engine_step_rec_pos_changed(int change);

// recording was started or stopped by the user
void seq_engine_record_mode_changed(int oldval, int newval);

// get the song mode state (for display)
struct song_mode_state *seq_engine_get_song_mode_state(void);

// True if there is no entry for Song Mode to start from.
int seq_engine_song_list_empty(void);

// reset the song mode to the beginning
void seq_engine_song_mode_reset(void);

// set the KB transpose
void seq_engine_set_kbtrans(int kbtrans);

//
// arp note control - for output from arp
//
// start an arp note on correct tracks
void seq_engine_arp_start_note(int track, struct midi_msg *msg, int rotate);

// stop an arp note on correct tracks
void seq_engine_arp_stop_note(int track, struct midi_msg *msg);

//
// MIDI input
//
// handle MIDI input from a controller / keyboard
void seq_engine_midi_rx_msg(struct midi_msg *msg);

// Effective transient internal control (stored fallback when not overridden).
int seq_engine_get_internal_cc(int track, int cc, int stored_value);

// Current-state potential notes; no condition evaluation or runtime mutation.
struct seq_step_preview {
    unsigned char count;
    unsigned char pitch[6];
    unsigned char delay[6]; // normalized 0..255 of current step; >=boundary clipped
};
void seq_engine_preview_step(int track, int step, struct seq_step_preview *preview);

// One RAM snapshot: capture immediately; recall next bar or now if stopped.
// Capture before one destructive operation; non-recording callers only.
int seq_engine_undo_capture(void);
int seq_engine_undo_recall(void);
void seq_engine_undo_cancel(void);
int seq_engine_undo_status(void); // 0=empty, 1=ready, 2=queued
int seq_engine_snapshot_capture(void);
int seq_engine_snapshot_recall(void);
void seq_engine_snapshot_cancel(void);
int seq_engine_snapshot_status(void); // 0=empty, 1=ready, 2=queued

// Manual pitch ladder, independent of Straight timing.
int seq_engine_pitch_mode(void);
void seq_engine_set_pitch_mode(int mode);
int seq_engine_pitch_pending(int track);
int seq_engine_pitch_value(int scene, int track);
int seq_engine_pitch_choice(int current, int reference, int mode, int change);
void seq_engine_adjust_pitch(int track, int change);

// Manual performance timing: kind0=step length, kind1=arp speed.
int seq_engine_straight_enabled(void);
void seq_engine_set_straight(int enabled);
int seq_engine_timing_value(int scene, int track, int kind);
int seq_engine_timing_pending(int track, int kind);
void seq_engine_adjust_timing(int track, int kind, int value);
int seq_engine_straight_choice(int current, int change);

#endif
