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
#include "seq_engine.h"
#include <string.h>
#include "conditional.h"
#include "../util/probability_seed.h"
#include "seq_ctrl.h"
#include "arp.h"
#include "metronome.h"
#include "midi_ctrl.h"
#include "song.h"
#include "scale.h"
#include "voicing.h"
#include "pattern.h"
#include "outproc.h"
#include "sysex.h"
#include "../gfx.h"
#include "../gui/gui.h"
#include "../gui/panel.h"
#include "../gui/step_edit.h"
#include "../midi/midi_clock.h"
#include "../midi/midi_stream.h"
#include "../midi/midi_utils.h"
#include "../util/log.h"
#include "../util/seq_utils.h"
#include "../util/state_change.h"
#include "../util/state_change_events.h"
#include <limits.h>
#include "humanize.h"

// internal settings
#define SEQ_ENGINE_MAX_NOTES 16  // active notes per track
#define SEQ_ENGINE_KEYBOARD_Q_LEN 16  // number of events in the keyboard queue

// setting
#define SEQ_ENGINE_RECORD_EVENTS_MAX (SEQ_NUM_STEPS * SEQ_TRACK_POLY)  // number of events for recording

// A bar-relative step length divides one 4/4 bar into equal parts.
#define SEQ_ENGINE_BAR_TICKS (MIDI_CLOCK_PPQ * 4)

// active note state
struct seq_engine_active_note {
    struct midi_event note;  // active note
    uint8_t glide_duration, glide_curve;
    int16_t start_delay_countdown;  // number of ticks before event start
    int8_t ratchet_note_count;  // number of notes to play
    int8_t ratchet_note_countdown;  // number of remaining ratchets remaining
    int16_t ratchet_note_length;  // length of each ratchet part (based on total note len)
    int16_t ratchet_note_length_countdown;  // tick countdown for each ratchet repeat time
    int16_t ratchet_gate_length;  // gate time for each ratchet note (must be <= note length)
    int16_t ratchet_gate_length_countdown;  // tick countdown for each ratchet gate
};

//
// engine state
//
struct seq_engine_state {
    // local cache for stuff we need to check a lot
    int midi_clock_source;  // see lookup in song.h
    int beat_cross;  // a downbeat was crossed
    int scene_current;  // current scene (set in engine loop)
    int scene_next;  // next scene to be changed to (set by external control)
    int first_track;  // which track is the first input
    int key_velocity_scale;  // scale for input velocity - -100 to +100
    int key_split[SEQ_NUM_TRACKS];  // 0 = off, 1 = left, 2 = right
    int bias_track_map[SEQ_NUM_TRACKS];  // source of bias - -1 = disable, 0-5 = track 1-6
    int arp_enable[SEQ_NUM_TRACKS];  // 0 = off, 1 = on
    int step_size[SEQ_NUM_TRACKS];  // step size in ticks
    int motion_start[SEQ_NUM_TRACKS];  // 0-63 = start
    int motion_len[SEQ_NUM_TRACKS];  // 1-64 = length
    int dir_reverse[SEQ_NUM_TRACKS];  // 0 = normal, 1 = reverse
    int gate_time[SEQ_NUM_TRACKS];  // gate time in ticks
    int track_type[SEQ_NUM_TRACKS];  // track type
    int track_mute[SEQ_NUM_TRACKS];  // track mute
    // playback state
    int clock_div_count[SEQ_NUM_TRACKS];  // clock divider count
    int bar_divisions[SEQ_NUM_TRACKS];  // equal divisions per 4/4 bar, or 0
    int bar_div_remainder[SEQ_NUM_TRACKS];  // fractional-tick error for bar divisions
    int step_pos[SEQ_NUM_TRACKS];  // current step position
    int bias_track_output[SEQ_NUM_TRACKS];  // bias track output
    struct conditional_state conditions[SEQ_NUM_TRACKS];
    struct humanize_settings humanize[SEQ_NUM_TRACKS];
    uint32_t humanize_random[SEQ_NUM_TRACKS];
    int16_t internal_cc[SEQ_NUM_TRACKS][14];  // CC 16-29; -1 = inactive
    uint8_t pitch_mode; // 0=Off, 1=Octaves, 2=Octaves+5ths
    uint8_t pitch_reference_valid;
    int8_t pitch_reference[SEQ_NUM_TRACKS];
    uint8_t pitch_pending[SEQ_NUM_TRACKS]; // transpose - MIN + 1, zero=none
    uint8_t straight;
    uint8_t timing_pending[SEQ_NUM_TRACKS][2]; // choice+1, zero=none
    uint8_t timing_scene;
    uint8_t magic_pending;
    struct { uint8_t next, remaining, source; } magic[SEQ_NUM_TRACKS];
    uint8_t glide_duration[SEQ_NUM_TRACKS];
    uint8_t glide_curve[SEQ_NUM_TRACKS];
    uint8_t scheduling_glide[SEQ_NUM_TRACKS];
    uint8_t scheduling_curve[SEQ_NUM_TRACKS];
    uint8_t inversion[SEQ_NUM_TRACKS];
    uint8_t compact[SEQ_NUM_TRACKS];
    int harmony_active;
    int harmony_root;  // -2: stored scene/song root; -1: Off; 0--11: C--B
    int8_t harmony_scale[SEQ_NUM_TRACKS];  // -1: stored scale
    int kbtrans;  // keyboard transpose state for tracks (no effect during song mode)
    int autolive;  // the autolive state
    // song mode
    struct song_mode_state sngmode;  // the song mode current data
    // record state
    int record_pos;  // step recording = step position
                     // RT recording = recording start tick per track
    int record_event_count;  // number of recorded events in live mode
    // live state
    uint8_t live_damper_pedal[SEQ_NUM_TRACKS];  // 0 = no hold, 1 = hold
    uint8_t live_active_bend[SEQ_NUM_TRACKS];  // pitch bend activated on this track
    // note timeouts and event queues
    struct seq_engine_active_note track_active_notes[SEQ_NUM_TRACKS][SEQ_ENGINE_MAX_NOTES];  // active play notes
    struct midi_msg live_active_notes[SEQ_NUM_TRACKS][SEQ_ENGINE_MAX_NOTES];  // stores note on msgs
    struct midi_event record_events[SEQ_ENGINE_RECORD_EVENTS_MAX];  // recording temp notes
};
struct seq_engine_state sestate;

// Musical controls only: no active voice lists, countdowns or PRNG rewind.
struct musical_checkpoint {
    int scene, kbtrans, live_mode;
    int16_t internal_cc[SEQ_NUM_TRACKS][14];
    int bias[SEQ_NUM_TRACKS];
    uint8_t glide_duration[SEQ_NUM_TRACKS], glide_curve[SEQ_NUM_TRACKS];
    uint8_t inversion[SEQ_NUM_TRACKS], compact[SEQ_NUM_TRACKS];
    int harmony_active, harmony_root;
    int8_t harmony_scale[SEQ_NUM_TRACKS];
    struct song_mode_state songmode;
};
static struct musical_checkpoint musical_snapshot, musical_undo;
static int snapshot_queued, undo_queued, record_undo_captured;
static int seq_engine_checkpoint_apply(int undo);
static void seq_engine_checkpoint_capture(struct musical_checkpoint *saved);
static int seq_engine_record_undo(void);

//
// local functions
//
// MIDI handlers
void seq_engine_handle_midi_msg(struct midi_msg *msg);
// song mode
void seq_engine_song_mode_process(void);
void seq_engine_song_mode_enable_changed(int enable);
int seq_engine_song_mode_find_next_scene(int current_entry);
int seq_engine_song_mode_load_entry(int entry);
// track event handlers
struct seq_engine_step_visit {
    struct track_event events[SEQ_TRACK_POLY];
    uint8_t slots;
    uint8_t prepared;
};
static void seq_engine_prepare_step(int track, struct seq_engine_step_visit *visit);
void seq_engine_track_play_step(int track, int step,
    const struct seq_engine_step_visit *visit);
static void seq_engine_prepare_visits(struct seq_engine_step_visit *visits);
static void seq_engine_resolve_harmony(const struct seq_engine_step_visit *visits);
static void seq_engine_set_direction(int track, int reverse);
void seq_engine_track_start_note(int track, int step, int length, int delay, struct midi_msg *on_msg);
void seq_engine_track_manage_notes(int track);
void seq_engine_track_stop_all_notes(int track);
static void seq_engine_track_cancel_pending(int track);
void seq_engine_track_set_bias_output(int track, int bias_note);
int seq_engine_get_internal_cc(int track, int controller, int fallback);
void seq_engine_apply_internal_cc(int source_track, int controller, int value);
void seq_engine_refresh_internal_cc_target(int track, int controller);
void seq_engine_clear_internal_cc(void);
// live input handling
void seq_engine_live_send_msg(int track, struct midi_msg *msg);
int seq_engine_live_enqueue_note(int track, struct midi_msg *on_msg);
void seq_engine_live_dequeue_note(int track, struct midi_msg *off_msg);
int seq_engine_live_get_num_notes(int track);
void seq_engine_live_stop_all_notes(int track);
void seq_engine_live_passthrough(int track, struct midi_msg *msg);
// recording stuff
void seq_engine_record_event(struct midi_msg *msg);
void seq_engine_step_sequence_advance(void);
void seq_engine_step_sequence_shuttle(int change);
void seq_engine_record_write_tracks(void);
// change event handlers
void seq_engine_live_mode_changed(int newval);
void seq_engine_autolive_mode_changed(int newval);
void seq_engine_track_select_changed(int track, int newval);
void seq_engine_mute_select_changed(int scene, int track, int newval);
void seq_engine_cvgate_mode_changed(void);
void seq_engine_key_split_changed(int track, int mode);
void seq_engine_arp_type_changed(int scene, int track, int type);
void seq_engine_arp_speed_changed(int scene, int track, int speed);
void seq_engine_arp_gate_time_changed(int scene, int track, int time);
void seq_engine_arp_enable_changed(int scene, int track, int enable);
// misc
void seq_engine_song_loaded(int song);
void seq_engine_recalc_params(void);
int seq_engine_is_first_step(int track);
int seq_engine_move_to_next_step(int track);
int seq_engine_compute_next_pos(int track, int *pos, int change);
int seq_engine_change_scene_synced(void);
void seq_engine_cancel_pending_scene_change(void);
void seq_engine_reset_all_tracks_pos(void);
void seq_engine_schedule_bar_div_step(int track);
void seq_engine_send_program(int track, int mapnum);
void seq_engine_send_all_notes_off(int track);
void seq_engine_highlight_step_record_pos();
int seq_engine_check_key_split_range(int mode, int note);

// init the sequencer engine
void seq_engine_init(void) {
    int i, j;
    uint32_t probability_seed = probability_startup_seed();

    // init submodules
    arp_init();
    metronome_init();
    outproc_init();
    midi_ctrl_init();

    // reset the note lists
    for(j = 0; j < SEQ_NUM_TRACKS; j ++) {
        for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
            sestate.track_active_notes[j][i].note.msg.status = 0;
            sestate.live_active_notes[j][i].status = 0;
        }
        sestate.live_active_bend[j] = 0;
    }

    // reset record info
    sestate.record_pos = 0;
    sestate.record_event_count = 0;

    // reset playback info
    for(j = 0; j < SEQ_NUM_TRACKS; j ++) {
        conditional_seed(&sestate.conditions[j], j, probability_seed);
        memset(&sestate.humanize[j], 0, sizeof(sestate.humanize[j]));
        sestate.humanize_random[j] = humanize_seed(probability_seed, j);
        sestate.bias_track_output[j] = 0;
        sestate.bar_divisions[j] = 0;
        sestate.bar_div_remainder[j] = 0;
    }
    seq_engine_clear_internal_cc();

    // reset live info
    for(j = 0; j < SEQ_NUM_TRACKS; j ++) {
        sestate.live_damper_pedal[j] = 0;
    }
    seq_engine_set_kbtrans(0);
    sestate.autolive = 0;

    // reset song mode info
    sestate.sngmode.enable = 0;
    sestate.sngmode.current_entry = -1;
    sestate.sngmode.current_scene = 0;
    sestate.sngmode.beat_count = 0;
    sestate.sngmode.total_beats = 0;

    // make sure the first scene is selected
    sestate.scene_current = SEQ_NUM_SCENES - 1;  // force scene to change later

    // reset misc stuff
    sestate.beat_cross = 0;

    // build the cache
    seq_engine_recalc_params();
    for(j = 0; j < SEQ_NUM_TRACKS; j ++) {
        conditional_reset(&sestate.conditions[j], j);
    }

    // register for events
    state_change_register(seq_engine_handle_state_change, SCEC_SONG);
    state_change_register(seq_engine_handle_state_change, SCEC_CTRL);
}

static void seq_engine_magic_task(void) {
    static unsigned round_robin;
    if(!sestate.magic_pending) return;
    if(!midi_clock_get_running() || seq_ctrl_get_record_mode()!=SEQ_CTRL_RECORD_IDLE ||
            !song_snapshot_idle()) {
        sestate.magic_pending=0;
        return;
    }
    // One candidate step per millisecond. Repeated triggers coalesce while busy.
    for(int i=0;i<SEQ_NUM_TRACKS;i++) {
        int t=round_robin;
        round_robin=(round_robin+1)%SEQ_NUM_TRACKS;
        if(!(sestate.magic_pending & (1u<<t))) continue;
        if(sestate.bias_track_map[t]!=sestate.magic[t].source) {
            sestate.magic_pending &= ~(1u<<t);
            continue;
        }
        seq_ctrl_magic_candidate(sestate.scene_current,t,sestate.magic[t].next);
        sestate.magic[t].next=(sestate.magic[t].next+1)&(SEQ_NUM_STEPS-1);
        if(!--sestate.magic[t].remaining) sestate.magic_pending &= ~(1u<<t);
        break;
    }
}

// realtime tasks for the engine - handling keyboard input
void seq_engine_timer_task(void) {
    struct midi_msg msg;
    static int count = 0;
#ifdef GFX_REMLCD_MODE
    int tx_byte, tx_count;
#endif

    //
    // handle MIDI inputs
    //
    // make sure we're not in a locked out situation
    if(!seq_ctrl_is_run_lockout()) {
        // DIN 1 IN - performance and clock input
        while(midi_stream_data_available(MIDI_PORT_DIN1_IN)) {
            midi_stream_receive_msg(MIDI_PORT_DIN1_IN, &msg);
//            log_debug("di - l: %d - %02x %02x %02x", msg.len, msg.status, msg.data0, msg.data1);
            // performance
            seq_engine_handle_midi_msg(&msg);
        }
        // USB device IN1 (from PC) - performance, clock and SYSEX input
        while(midi_stream_data_available(MIDI_PORT_USB_DEV_IN1)) {
            midi_stream_receive_msg(MIDI_PORT_USB_DEV_IN1, &msg);
            // SYSEX
            if(midi_utils_is_sysex_msg(&msg) && msg.port == MIDI_PORT_SYSEX_IN) {
                sysex_handle_msg(&msg);
            }
            // performance
            else {
                seq_engine_handle_midi_msg(&msg);
            }
        }
        // USB device IN2 (from PC) - unused in normal mode
        while(midi_stream_data_available(MIDI_PORT_USB_DEV_IN2)) {
            midi_stream_receive_msg(MIDI_PORT_USB_DEV_IN2, &msg);
        }
        // USB device IN3 (from PC) - unused in normal mode
        while(midi_stream_data_available(MIDI_PORT_USB_DEV_IN3)) {
            midi_stream_receive_msg(MIDI_PORT_USB_DEV_IN3, &msg);
        }
        // USB device IN4 (from PC) - unused in normal mode
        while(midi_stream_data_available(MIDI_PORT_USB_DEV_IN4)) {
            midi_stream_receive_msg(MIDI_PORT_USB_DEV_IN4, &msg);
        }
        // USB host IN (USB device) - performance and clock input
        while(midi_stream_data_available(MIDI_PORT_USB_HOST_IN)) {
            midi_stream_receive_msg(MIDI_PORT_USB_HOST_IN, &msg);
            // performance
            seq_engine_handle_midi_msg(&msg);
        }
    }

    // Only after playback has frozen all visits for this tick. Spread even
    // a six-track, 64-step mutation over timer passes, not the clock callback.
    seq_engine_magic_task();
    // other tasks
    metronome_timer_task();
    // recalculate stuff often - must be responsive enough to work well in
    // performance but not too often to create a huge CPU overhead
    if((count & 0x3f) == 0) {
        seq_engine_recalc_params();
    }
    count ++;

#ifdef GFX_REMLCD_MODE
    // deliver bytes destined for the remote LCD port
    for(tx_count = 0; tx_count < GFX_REMLCD_BYTES_PER_MS; tx_count ++) {
        // send_byte consumes parser state even when its output queue is full.
        if(!midi_stream_free_slots(GFX_REMLCD_MIDI_PORT)) break;
        tx_byte = gfx_remlcd_get_byte();
        if(tx_byte == -1) {
            break;
        }
        midi_stream_send_byte(GFX_REMLCD_MIDI_PORT, tx_byte);
    }
#endif
}

// run the sequencer - called on each clock tick
static void seq_engine_pitch_reference(void) {
    if(sestate.pitch_reference_valid) return;
    for(int track=0;track<SEQ_NUM_TRACKS;track++)
        sestate.pitch_reference[track] = song_get_transpose(sestate.scene_current, track);
    sestate.pitch_reference_valid = 1;
}
int seq_engine_pitch_mode(void) { return sestate.pitch_mode; }
void seq_engine_set_pitch_mode(int mode) {
    if(mode < 0 || mode > 2 || mode == sestate.pitch_mode) return;
    memset(sestate.pitch_pending, 0, sizeof(sestate.pitch_pending));
    sestate.pitch_mode = mode;
    sestate.pitch_reference_valid = 0;
    if(mode) seq_engine_pitch_reference();
}
int seq_engine_pitch_pending(int track) {
    return track >= 0 && track < SEQ_NUM_TRACKS && sestate.pitch_pending[track];
}
int seq_engine_pitch_value(int scene, int track) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) return 0;
    return scene == sestate.scene_current && seq_engine_pitch_pending(track)
        ? sestate.pitch_pending[track] + SEQ_TRANSPOSE_MIN - 1
        : song_get_transpose(scene, track);
}
int seq_engine_pitch_choice(int current, int reference, int mode, int change) {
    int moves = seq_utils_clamp(change, -128, 128), direction = change > 0 ? 1 : -1;
    if(mode < 1 || mode > 2) return current;
    if(moves < 0) moves = -moves;
    while(moves--) {
        int next = current;
        for(int candidate=current+direction; candidate>=SEQ_TRANSPOSE_MIN && candidate<=SEQ_TRANSPOSE_MAX; candidate+=direction) {
            int degree = ((candidate-reference)%12+12)%12;
            if(degree == 0 || (mode == 2 && degree == 7)) {next=candidate;break;}
        }
        if(next == current) break; // never clamp to an off-ladder interval
        current = next;
    }
    return current;
}
void seq_engine_adjust_pitch(int track, int change) {
    if(track < 0 || track >= SEQ_NUM_TRACKS || !sestate.pitch_mode || !change) return;
    seq_engine_pitch_reference();
    int current = seq_engine_pitch_value(sestate.scene_current, track);
    int next = seq_engine_pitch_choice(current, sestate.pitch_reference[track], sestate.pitch_mode, change);
    if(midi_clock_get_running()) {
        int base = song_get_transpose(sestate.scene_current, track);
        sestate.pitch_pending[track] = next == base ? 0 : next - SEQ_TRANSPOSE_MIN + 1;
    } else song_set_transpose(sestate.scene_current, track, next);
}
static void seq_engine_apply_pitch(uint32_t tick) {
    if(!sestate.pitch_mode || tick % (MIDI_CLOCK_PPQ * 4)) return;
    for(int track=0;track<SEQ_NUM_TRACKS;track++) {
        if(!sestate.pitch_pending[track]) continue;
        int value = sestate.pitch_pending[track] + SEQ_TRANSPOSE_MIN - 1;
        sestate.pitch_pending[track] = 0;
        song_set_transpose(sestate.scene_current, track, value);
    }
}

int seq_engine_snapshot_status(void) {
    return song_snapshot_available() ? (snapshot_queued ? 2 : 1) : 0;
}
void seq_engine_snapshot_cancel(void) { snapshot_queued = 0; }
int seq_engine_snapshot_capture(void) {
    if(seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_IDLE || song_snapshot_capture() < 0) return -1;
    snapshot_queued = 0;
    seq_engine_checkpoint_capture(&musical_snapshot);
    return 0;
}
static void seq_engine_checkpoint_capture(struct musical_checkpoint *saved) {
    saved->scene = sestate.scene_current;
    saved->kbtrans = sestate.kbtrans;
    saved->live_mode = seq_ctrl_get_live_mode();
    saved->songmode = sestate.sngmode;
    saved->harmony_active = sestate.harmony_active;
    saved->harmony_root = sestate.harmony_root;
    memcpy(saved->internal_cc, sestate.internal_cc, sizeof(sestate.internal_cc));
    memcpy(saved->bias, sestate.bias_track_output, sizeof(sestate.bias_track_output));
    memcpy(saved->glide_duration, sestate.glide_duration, sizeof(sestate.glide_duration));
    memcpy(saved->glide_curve, sestate.glide_curve, sizeof(sestate.glide_curve));
    memcpy(saved->inversion, sestate.inversion, sizeof(sestate.inversion));
    memcpy(saved->compact, sestate.compact, sizeof(sestate.compact));
    memcpy(saved->harmony_scale, sestate.harmony_scale, sizeof(sestate.harmony_scale));
}
int seq_engine_undo_status(void) { return song_undo_available() ? (undo_queued ? 2 : 1) : 0; }
void seq_engine_undo_cancel(void) { undo_queued = 0; }
int seq_engine_undo_capture(void) {
    if(seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_IDLE || song_undo_capture() < 0) return -1;
    undo_queued = 0;
    seq_engine_checkpoint_capture(&musical_undo);
    return 0;
}
static int seq_engine_record_undo(void) {
    if(record_undo_captured) return 0;
    if(song_undo_capture() < 0) return -1;
    undo_queued = snapshot_queued = 0;
    seq_engine_checkpoint_capture(&musical_undo);
    record_undo_captured = 1;
    return 0;
}
int seq_engine_undo_recall(void) {
    if(!song_undo_available() || !song_snapshot_idle() ||
            seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_IDLE) return -1;
    snapshot_queued = 0;
    if(midi_clock_get_running()) { undo_queued = !undo_queued; return 0; }
    return seq_engine_checkpoint_apply(1);
}
int seq_engine_snapshot_recall(void) {
    if(!song_snapshot_available() || !song_snapshot_idle() ||
            seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_IDLE) return -1;
    undo_queued = 0;
    if(midi_clock_get_running()) {snapshot_queued = 1; return 0;}
    return seq_engine_checkpoint_apply(0);
}
static int seq_engine_checkpoint_apply(int undo) {
    const struct musical_checkpoint *saved = undo ? &musical_undo : &musical_snapshot;
    snapshot_queued = undo_queued = 0;
    if(!(undo ? song_undo_available() : song_snapshot_available()) || !song_snapshot_idle() ||
            seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_IDLE) return -1;
    int resume_step_edit = undo ? step_edit_suspend_for_undo() : 0;
    // Release via the OLD routing before copying the saved song.
    for(int track=0;track<SEQ_NUM_TRACKS;track++) {
        seq_engine_track_stop_all_notes(track);
        arp_stop_all_notes(track);
        seq_engine_live_stop_all_notes(track);
        outproc_stop_all_notes(track);
    }
    if((undo ? song_undo_restore() : song_snapshot_restore()) < 0) {
        if(resume_step_edit) step_edit_resume_after_undo();
        return -1;
    }
    seq_engine_clear_internal_cc(); // also cancels pending performance edits
    sestate.scene_current = sestate.scene_next = saved->scene;
    sestate.pitch_reference_valid = 0;
    // Restore controller-facing modes before restoring transient controls.
    seq_ctrl_restore_snapshot_modes(saved->live_mode, saved->songmode.enable);
    sestate.sngmode = saved->songmode;
    sestate.sngmode.beat_count = 0;
    sestate.beat_cross = 0;
    sestate.kbtrans = saved->kbtrans;
    sestate.harmony_active = saved->harmony_active;
    sestate.harmony_root = saved->harmony_root;
    memcpy(sestate.internal_cc, saved->internal_cc, sizeof(sestate.internal_cc));
    memcpy(sestate.bias_track_output, saved->bias, sizeof(sestate.bias_track_output));
    memcpy(sestate.glide_duration, saved->glide_duration, sizeof(sestate.glide_duration));
    memcpy(sestate.glide_curve, saved->glide_curve, sizeof(sestate.glide_curve));
    memcpy(sestate.inversion, saved->inversion, sizeof(sestate.inversion));
    memcpy(sestate.compact, saved->compact, sizeof(sestate.compact));
    memcpy(sestate.harmony_scale, saved->harmony_scale, sizeof(sestate.harmony_scale));
    sestate.autolive = song_get_midi_autolive();
    seq_ctrl_refresh_snapshot_modules();
    seq_engine_recalc_params();
    seq_engine_reset_all_tracks_pos();
    for(int track=0;track<SEQ_NUM_TRACKS;track++) {
        conditional_reset(&sestate.conditions[track], track); // PRNG retained
        outproc_pitch_changed(sestate.scene_current, track);
        arp_set_arp_enable(track, sestate.arp_enable[track]);
        arp_set_type(track, seq_engine_get_internal_cc(track, MIDI_CTRL_CC_ARP_TYPE, song_get_arp_type(sestate.scene_current,track)));
        arp_set_speed(track, seq_engine_get_internal_cc(track, MIDI_CTRL_CC_ARP_SPEED, song_get_arp_speed(sestate.scene_current,track)));
        arp_set_gate_time(track, seq_engine_get_internal_cc(track, MIDI_CTRL_CC_ARP_GATE_TIME, song_get_arp_gate_time(sestate.scene_current,track)));
        arp_align_rate(track);
        arp_reset_rhythm(track);
    }
    state_change_fire1(SCE_ENG_CURRENT_SCENE, sestate.scene_current);
    state_change_fire1(SCE_ENG_KBTRANS, sestate.kbtrans);
    state_change_fire0(undo ? SCE_ENG_UNDO_RECALLED : SCE_ENG_SNAPSHOT_RECALLED);
    // Resume after scene/UI notifications, which normally re-enter the editor
    // and capture a fresh undo point. Preserve the current step/slot instead.
    if(resume_step_edit) step_edit_resume_after_undo();
    return 0;
}

int seq_engine_straight_enabled(void) { return sestate.straight; }
void seq_engine_set_straight(int enabled) {
    sestate.straight = !!enabled;
    if(!enabled) memset(sestate.timing_pending, 0, sizeof(sestate.timing_pending));
}

int seq_engine_straight_choice(int current, int change) {
    static const int choices[] = {1,4,7,10,13,16};
    int direction = change > 0 ? 1 : -1;
    int moves = seq_utils_clamp(change, -128, 128);
    if(moves < 0) moves = -moves;
    while(moves--) {
        int next = direction > 0 ? 16 : 1;
        int ticks = seq_utils_step_len_to_ticks(current);
        if(direction > 0) {
            for(int i=0;i<6;i++) if(seq_utils_step_len_to_ticks(choices[i])>ticks) {next=choices[i];break;}
        } else {
            for(int i=5;i>=0;i--) if(seq_utils_step_len_to_ticks(choices[i])<ticks) {next=choices[i];break;}
        }
        current = next;
    }
    return current;
}

int seq_engine_timing_pending(int track, int kind) {
    return track >= 0 && track < SEQ_NUM_TRACKS && kind >= 0 && kind < 2 &&
        sestate.timing_scene == sestate.scene_current && sestate.timing_pending[track][kind];
}
int seq_engine_timing_value(int scene, int track, int kind) {
    if(track < 0 || track >= SEQ_NUM_TRACKS || kind < 0 || kind > 1) return 0;
    if(scene == sestate.scene_current && seq_engine_timing_pending(track, kind))
        return sestate.timing_pending[track][kind] - 1;
    return kind ? song_get_arp_speed(scene, track) : song_get_step_length(scene, track);
}
void seq_engine_adjust_timing(int track, int kind, int value) {
    if(track < 0 || track >= SEQ_NUM_TRACKS || kind < 0 || kind > 1) return;
    if(value < 0 || value >= (kind ? SEQ_UTILS_ARP_SPEEDS : SEQ_UTILS_STEP_LENS)) return;
    int scene = sestate.scene_current;
    if(sestate.straight && midi_clock_get_running()) {
        if(sestate.timing_scene != scene) memset(sestate.timing_pending, 0, sizeof(sestate.timing_pending));
        sestate.timing_scene = scene;
        int base = kind ? song_get_arp_speed(scene, track) : song_get_step_length(scene, track);
        sestate.timing_pending[track][kind] = value == base ? 0 : value + 1;
    } else if(kind) song_set_arp_speed(scene, track, value);
    else song_set_step_length(scene, track, value);
}

static void seq_engine_apply_timing(uint32_t tick) {
    if(!sestate.straight || tick % (MIDI_CLOCK_PPQ * 4) || sestate.timing_scene != sestate.scene_current) return;
    for(int track=0;track<SEQ_NUM_TRACKS;track++) {
        int step = sestate.timing_pending[track][0], arp = sestate.timing_pending[track][1];
        if(!step && !arp) continue;
        sestate.timing_pending[track][0] = sestate.timing_pending[track][1] = 0;
        if(step) {
            song_set_step_length(sestate.scene_current, track, step - 1);
            seq_engine_recalc_params();
            // Continue with the next sequence step, without resetting its notes
            // or conditional history. Cancel only unheard delayed attacks.
            if(sestate.internal_cc[track][0] < 0) {
                seq_engine_track_cancel_pending(track);
                sestate.clock_div_count[track] = 0;
                sestate.bar_div_remainder[track] = 0;
            }
        }
        if(arp) {
            song_set_arp_speed(sestate.scene_current, track, arp - 1);
            // Do not override a latched programmed arp speed.
            int effective = seq_engine_get_internal_cc(track, MIDI_CTRL_CC_ARP_SPEED, arp - 1);
            arp_set_speed(track, effective);
            if(sestate.internal_cc[track][MIDI_CTRL_CC_ARP_SPEED - MIDI_CTRL_CC_STEP_LENGTH] < 0)
                arp_align_rate(track);
        }
    }
}

void seq_engine_run(uint32_t tick_count) {
    struct seq_engine_step_visit visits[SEQ_NUM_TRACKS] = {0};
    int track, live_active;

    // position was reset
    if(tick_count == 0) {
        snapshot_queued = undo_queued = 0;
        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            conditional_reset(&sestate.conditions[track], track);
        }
        seq_engine_clear_internal_cc();
        seq_engine_recalc_params();
        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            arp_set_arp_enable(track,
                song_get_arp_enable(sestate.scene_current, track));
            arp_set_type(track, song_get_arp_type(sestate.scene_current, track));
            arp_set_speed(track, song_get_arp_speed(sestate.scene_current, track));
            arp_set_gate_time(track,
                song_get_arp_gate_time(sestate.scene_current, track));
        }
        seq_engine_reset_all_tracks_pos();
        // Reset wins over direction differences introduced by parameter refresh.
        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            conditional_reset(&sestate.conditions[track], track);
        }
    }

    // other engine music tasks
    metronome_run(tick_count);
    step_edit_run(tick_count);

    // only process events if the clock is running
    if(midi_clock_get_running()) {
        if((snapshot_queued || undo_queued) && tick_count % (MIDI_CLOCK_PPQ * 4) == 0)
            seq_engine_checkpoint_apply(undo_queued);
        // if we crossed a beat it might be time to change scenes
        if(sestate.beat_cross) {
            sestate.beat_cross = 0;
            // recording and playback processing of song mode
            if(sestate.sngmode.enable) {
                seq_engine_song_mode_process();
                if(seq_engine_change_scene_synced()) {
                    // scene sync stopped us so we need to get out of here
                    // so we don't run the notes on the current step
                    return;
                }
            }
            // scene sync beat mode
            if(song_get_scene_sync() == SONG_SCENE_SYNC_BEAT) {
                seq_engine_change_scene_synced();
            }
        }
        // scene sync mode loop 1 - not necessarily beat synced
        if(!sestate.sngmode.enable &&
                song_get_scene_sync() == SONG_SCENE_SYNC_TRACK1 &&
                sestate.clock_div_count[0] == 0 &&
                sestate.step_pos[0] == sestate.motion_start[0]) {
            seq_engine_change_scene_synced();
        }

        seq_engine_apply_pitch(tick_count);
        seq_engine_apply_timing(tick_count);
        seq_engine_prepare_visits(visits);

        // process track notes / recording start/stop
        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            // precompute live state on the track
            if(seq_ctrl_get_track_select(track) &&
                    seq_ctrl_get_live_mode() == SEQ_CTRL_LIVE_ON) {
                live_active = 1;
            }
            else {
                live_active = 0;
            }

            // manage notes on this track - check on every tick
            seq_engine_track_manage_notes(track);

            // give a half-step lead-in to start RT recording
            // this is so we can catch notes played a half step early
            // only if we are armed and in the last half of the step time
            // all tracks will be armed together
            if(track == sestate.first_track &&
                    seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_ARM &&
                    seq_engine_is_first_step(track) &&
                    (sestate.clock_div_count[track] >
                    (sestate.step_size[track] >> 1))) {
                // all selected tracks will go into run mode
                seq_ctrl_set_record_mode(SEQ_CTRL_RECORD_RT);
            }

            // run the step
            if(sestate.clock_div_count[track] == 0) {
                // handle starting and stopping recording - start of a loop
                // only work on tracks which are selected for recording
                if(seq_engine_is_first_step(track) &&
                        track == sestate.first_track) {
                    // we are armed for recording - let's start RT recording
                    // this would only be triggered if we start running while
                    // record is already armed
                    if(seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_ARM) {
                        sestate.record_pos = tick_count - (sestate.step_size[track] >> 1);
                        // all selected tracks will go into run mode
                        seq_ctrl_set_record_mode(SEQ_CTRL_RECORD_RT);
                    }
                }

                // play events that are on this step
                if(!sestate.track_mute[track] &&
                        (!live_active ||
                        (live_active && seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_IDLE) ||
                        sestate.track_type[track] == SONG_TRACK_TYPE_DRUM) &&
                        pattern_get_step_enable(sestate.scene_current, track,
                            seq_engine_get_effective_pattern_type(track),
                            sestate.step_pos[track])) {
                    // play the events on this step
                    seq_engine_track_play_step(track, sestate.step_pos[track],
                        &visits[track]);
                }

                // fire event
                state_change_fire2(SCE_ENG_ACTIVE_STEP, track,
                    sestate.step_pos[track]);

                // manage step position
                seq_engine_move_to_next_step(track);
            }

            // give half step lead-out to RT recording
            if(track == sestate.first_track &&
                seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_RT &&
                    seq_engine_is_first_step(track) &&
                    (sestate.clock_div_count[track] ==
                    (sestate.step_size[track] >> 1))) {
                // handle record finalizing if we actually got some notes
                if(sestate.record_event_count > 0) {
                    // write out data
                    seq_engine_record_write_tracks();
                    // call up "as recorded" pattern
                    seq_ctrl_set_pattern_type(track, PATTERN_AS_RECORDED);
                    // cancel live mode so we will hear the track right away
                    seq_ctrl_set_live_mode(SEQ_CTRL_LIVE_OFF);
                }
                // start recording again
                seq_ctrl_set_record_mode(SEQ_CTRL_RECORD_RT_RECYCLE);
            }
            // handle step timing
            sestate.clock_div_count[track] ++;
            if(sestate.clock_div_count[track] >= sestate.step_size[track]) {
                sestate.clock_div_count[track] = 0;
                seq_engine_schedule_bar_div_step(track);
            }
        }
    }

    // run after playback because we might be generating arp input during playback
    arp_run(tick_count);
}

// the sequencer has been started or stopped
void seq_engine_set_run_state(int run) {
    int track, mapnum;
    if(!run) {
        sestate.magic_pending=0;
        snapshot_queued = undo_queued = 0;
        memset(sestate.timing_pending, 0, sizeof(sestate.timing_pending));
        memset(sestate.pitch_pending, 0, sizeof(sestate.pitch_pending));
    }
    // starting
    if(run) {
        seq_engine_recalc_params();  // make sure we have the right stuff
        arp_set_seq_enable(1);
    }
    // stopping
    else {
        // stop all currently playing notes and stop arp
        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            seq_engine_track_stop_all_notes(track);
            // if live is not on then we send all notes off
            if(!(seq_ctrl_get_track_select(track) &&
                    seq_ctrl_get_live_mode() == SEQ_CTRL_LIVE_ON)) {
                seq_engine_send_all_notes_off(track);
            }
        }
        // send program change for all tracks
        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            for(mapnum = 0; mapnum < SEQ_NUM_TRACK_OUTPUTS; mapnum ++) {
// ver. 1.27 - disable to see if this helps some synths
//                seq_engine_send_program(track, mapnum);
            }
        }
        arp_set_seq_enable(0);
        // if we were going to change a scene and it didn't happen, just forget it
        if(sestate.scene_current != sestate.scene_next) {
            seq_engine_cancel_pending_scene_change();
        }
    }
}

// stop notes on a particular track
// this is used when changing MIDI channels or ports
void seq_engine_stop_notes(int track) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("sesn - track invalid: %d", track);
        return;
    }
    seq_engine_track_stop_all_notes(track);
    seq_engine_live_stop_all_notes(track);
    if(track == METRONOME_MIDI_TRACK) {
        metronome_stop_sound();  // causes note to stop
    }
}

// stop live notes
// this is used when adjusting the key split, etc.
void seq_engine_stop_live_notes(void) {
    int track;
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        seq_engine_live_stop_all_notes(track);
    }
}

// reset an individual track
void seq_engine_reset_track(int track) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("sert - track invalid: %d", track);
        return;
    }
    seq_engine_cancel_pending_scene_change();
    seq_engine_track_cancel_pending(track);
    conditional_reset(&sestate.conditions[track], track);
    sestate.clock_div_count[track] = 0;
    sestate.bar_div_remainder[track] = 0;
    seq_engine_schedule_bar_div_step(track);
    sestate.step_pos[track] = sestate.motion_start[track];
    // fire event
    state_change_fire2(SCE_ENG_ACTIVE_STEP, track, sestate.step_pos[track]);
}

// get the current scene
int seq_engine_get_current_scene(void) {
    return sestate.scene_current;
}

// get a transient override, falling back to the stored song value
int seq_engine_get_internal_cc(int track, int controller, int fallback) {
    if(controller == MIDI_CTRL_CC_GLIDE_CURVE && track >= 0 && track < SEQ_NUM_TRACKS)
        return sestate.glide_curve[track];
    if(controller == MIDI_CTRL_CC_GLIDE && track >= 0 && track < SEQ_NUM_TRACKS)
        return sestate.glide_duration[track];
    int index = controller - MIDI_CTRL_CC_STEP_LENGTH;
    if(track < 0 || track >= SEQ_NUM_TRACKS || index < 0 || index >= 14) {
        return fallback;
    }
    if(index == MIDI_CTRL_CC_TRACK_TRANSPOSE - MIDI_CTRL_CC_STEP_LENGTH
            ? sestate.internal_cc[track][index] != -32768
            : sestate.internal_cc[track][index] >= 0) {
        return sestate.internal_cc[track][index];
    }
    return fallback;
}

int seq_engine_step_elapsed(int track) {
    int count = sestate.clock_div_count[track];
    return count ? count - 1 : (sestate.step_size[track] > 0 ? sestate.step_size[track] - 1 : 0);
}

int seq_engine_get_effective_motion_start(int track) {
    return seq_engine_get_internal_cc(track, MIDI_CTRL_CC_MOTION_START,
        song_get_motion_start(sestate.scene_current, track));
}

int seq_engine_get_effective_motion_length(int track) {
    return seq_engine_get_internal_cc(track, MIDI_CTRL_CC_MOTION_LENGTH,
        song_get_motion_length(sestate.scene_current, track));
}

int seq_engine_get_effective_pattern_type(int track) {
    return seq_engine_get_internal_cc(track, MIDI_CTRL_CC_PATTERN_TYPE,
        song_get_pattern_type(sestate.scene_current, track));
}

int seq_engine_get_effective_euclidean_density(int track) {
    return seq_engine_get_internal_cc(track, MIDI_CTRL_CC_EUCLIDEAN_DENSITY,
        song_get_euclidean_density(sestate.scene_current, track));
}

int seq_engine_get_effective_euclidean_rotation(int track) {
    return seq_engine_get_internal_cc(track, MIDI_CTRL_CC_EUCLIDEAN_ROTATION,
        song_get_euclidean_rotation(sestate.scene_current, track));
}

static void seq_engine_init_harmony_override(void) {
    int track;
    if(sestate.harmony_active) return;
    for(track = 0; track < SEQ_NUM_TRACKS; track++) sestate.harmony_scale[track] = -1;
    sestate.harmony_root = SONG_ROOT_INHERIT;
    sestate.harmony_active = 1;
}

void seq_engine_remote_harmony_scale(int track, int value) {
    int target, changed = 0;
    if(value <= SONG_HARMONY_SCALE_KEEP || value > SONG_HARMONY_SCALE_MAX ||
            (track != SEQ_CTRL_TRACK_OMNI && (track < 0 || track >= SEQ_NUM_TRACKS))) return;
    for(target = 0; target < SEQ_NUM_TRACKS; target++) {
        if(track == SEQ_CTRL_TRACK_OMNI ? !seq_ctrl_get_track_select(target) : target != track) continue;
        seq_engine_init_harmony_override();
        if(sestate.harmony_scale[target] != value - 1) {
            sestate.harmony_scale[target] = value - 1;
            changed = 1;
        }
    }
    if(changed) state_change_fire0(SCE_ENG_HARMONY);
}

void seq_engine_remote_inversion(int track, int rotations) {
    int target;
    if(rotations < 0 || rotations > SONG_INVERSION_MAX) return;
    for(target = 0; target < SEQ_NUM_TRACKS; target++)
        if(track == SEQ_CTRL_TRACK_OMNI ? seq_ctrl_get_track_select(target) : target == track)
            sestate.inversion[target] = rotations;
}
void seq_engine_remote_compact(int track, int compact) {
    int target;
    if(compact < 0 || compact > 1) return;
    for(target = 0; target < SEQ_NUM_TRACKS; target++)
        if(track == SEQ_CTRL_TRACK_OMNI ? seq_ctrl_get_track_select(target) : target == track)
            sestate.compact[target] = compact;
}

void seq_engine_remote_harmony_root(int value) {
    if(value <= SONG_HARMONY_ROOT_KEEP || value > SONG_HARMONY_ROOT_MAX) return;
    seq_engine_init_harmony_override();
    if(sestate.harmony_root == value - SONG_HARMONY_ROOT_C) return;
    sestate.harmony_root = value - SONG_HARMONY_ROOT_C;
    state_change_fire0(SCE_ENG_HARMONY);
}

int seq_engine_get_effective_root(int scene) {
    if(scene == sestate.scene_current && sestate.harmony_active &&
            sestate.harmony_root != SONG_ROOT_INHERIT) return sestate.harmony_root;
    return song_get_effective_root(scene);
}
int seq_engine_get_effective_tonality(int scene, int track) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) return SCALE_CHROMATIC;
    if(scene == sestate.scene_current && sestate.harmony_active &&
            sestate.harmony_scale[track] >= 0) return sestate.harmony_scale[track];
    return song_get_tonality(scene, track);
}

// change the scene
void seq_engine_change_scene(int scene) {
    if(scene < 0 || scene >= SEQ_NUM_SCENES) {
        log_error("secs: scene invalid: %d", scene);
        return;
    }
    sestate.scene_next = scene;
    // if we're stopped we need to change right away
    if(!midi_clock_get_running()) {
        seq_engine_change_scene_synced();
    }
}

// handle state change
void seq_engine_handle_state_change(int event_type, int *data, int data_len) {
    if(event_type == SCE_SONG_TRANSPOSE && data_len >= 2 &&
            data[0] == sestate.scene_current && data[1] >= 0 && data[1] < SEQ_NUM_TRACKS)
        sestate.pitch_pending[data[1]] = 0;
    // A later direct edit (e.g. MIDI Remote) supersedes a queued panel edit.
    if((event_type == SCE_SONG_STEP_LEN || event_type == SCE_SONG_ARP_SPEED) &&
            data_len >= 2 && data[0] == sestate.scene_current && data[1] >= 0 && data[1] < SEQ_NUM_TRACKS)
        sestate.timing_pending[data[1]][event_type == SCE_SONG_ARP_SPEED] = 0;
    switch(event_type) {
        case SCE_SONG_CLEARED:
            memset(sestate.humanize, 0, sizeof(sestate.humanize));
            break;
        case SCE_SONG_LOADED:
            seq_engine_song_loaded(data[0]);
            break;
        case SCE_SONG_ROOT:
            outproc_root_changed();
            break;
        case SCE_SONG_TONALITY:
            outproc_tonality_changed(data[0], data[1]);
            break;
        case SCE_SONG_TRANSPOSE:
            outproc_transpose_changed(data[0], data[1]);
            break;
        case SCE_SONG_MIDI_PORT_MAP:
        case SCE_SONG_MIDI_CHANNEL_MAP:
            arp_reset_distribution(data[0]);
            outproc_check_cv_routes();
            break;
        case SCE_SONG_CV_DISTRIBUTION:
            arp_reset_distribution(data[0]);
            break;
        case SCE_SONG_TRACK_TYPE:
            arp_reset_distribution(data[0]);
            // DRUM ignores stored transpose/scale; VOICE restores them.
            outproc_pitch_changed(sestate.scene_current, data[0]);
            break;
        case SCE_SONG_MUTE:
            seq_engine_mute_select_changed(data[0], data[1], data[2]);
            break;
        case SCE_CTRL_TRACK_SELECT:
            seq_engine_track_select_changed(data[0], data[1]);
            break;
        case SCE_CTRL_LIVE_MODE:
            seq_engine_live_mode_changed(data[0]);
            break;
        case SCE_CTRL_SONG_MODE:
            seq_engine_song_mode_enable_changed(data[0]);
            break;
        case SCE_CTRL_CLOCK_BEAT:
            sestate.beat_cross = 1;
            metronome_beat_cross();
            break;
        case SCE_SONG_METRONOME_MODE:
            metronome_mode_changed(data[0]);
            break;
        case SCE_SONG_METRONOME_SOUND_LEN:
            metronome_sound_len_changed(data[0]);
            break;
        case SCE_SONG_KEY_SPLIT:
            seq_engine_key_split_changed(data[0], data[1]);
            break;
        case SCE_SONG_ARP_TYPE:
            seq_engine_arp_type_changed(data[0], data[1], data[2]);
            break;
        case SCE_SONG_ARP_SPEED:
            seq_engine_arp_speed_changed(data[0], data[1], data[2]);
            break;
        case SCE_SONG_ARP_GATE_TIME:
            seq_engine_arp_gate_time_changed(data[0], data[1], data[2]);
            break;
        case SCE_SONG_ARP_ENABLE:
            seq_engine_arp_enable_changed(data[0], data[1], data[2]);
            break;
        case SCE_SONG_MIDI_PROGRAM:
            seq_engine_send_program(data[0], data[1]);
            break;
        case SCE_SONG_MIDI_AUTOLIVE:
            seq_engine_autolive_mode_changed(data[0]);
            break;
        default:
            break;
    }
}

// the step record position was manually changed
void seq_engine_step_rec_pos_changed(int change) {
    // see if we need to start recording mode
    // this might be the first event that enables recording
    if(seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_ARM) {
        // no clock - time for step mode
        if(!midi_clock_get_running()) {
            seq_ctrl_set_record_mode(SEQ_CTRL_RECORD_STEP);
        }
    }
    seq_engine_step_sequence_shuttle(change);
}

// recording was started or stopped by the user
void seq_engine_record_mode_changed(int oldval, int newval) {
    undo_queued = 0;
    if(oldval == SEQ_CTRL_RECORD_IDLE && newval != SEQ_CTRL_RECORD_IDLE) record_undo_captured = 0;
    switch(newval) {
        case SEQ_CTRL_RECORD_IDLE:
            if(oldval == SEQ_CTRL_RECORD_RT) {
                seq_engine_record_write_tracks();  // try writing data if we canceled mid-way
            }
            record_undo_captured = 0;
            seq_engine_live_stop_all_notes(sestate.first_track);
            gui_grid_set_overlay_enable(0);
            break;
        case SEQ_CTRL_RECORD_ARM:
            break;
        case SEQ_CTRL_RECORD_STEP:
            sestate.record_pos = sestate.motion_start[sestate.first_track];
            gui_grid_clear_overlay();
            gui_grid_set_overlay_enable(1);
            sestate.record_event_count = 0;  // reset note count
            seq_engine_highlight_step_record_pos();
            break;
        case SEQ_CTRL_RECORD_RT:
            sestate.record_pos = midi_clock_get_tick_pos();
            sestate.record_event_count = 0;  // reset note count
            break;
        default:
            break;
    }
}

// get the song mode state (for display)
struct song_mode_state *seq_engine_get_song_mode_state(void) {
    return &sestate.sngmode;
}

int seq_engine_song_list_empty(void) {
    return seq_engine_song_mode_find_next_scene(-1) == -1;
}

// reset the song mode to the beginning
void seq_engine_song_mode_reset(void) {
    int entry = seq_engine_song_mode_find_next_scene(-1);
    // no entry found - just turn off song mode
    if(entry == -1) {
        seq_ctrl_set_song_mode(0);
        return;
    }
    // load the entry and reset stuff
    seq_engine_song_mode_load_entry(entry);
    // fire event
    state_change_fire0(SCE_ENG_SONG_MODE_STATUS);
}

//
// keyboard transpose
//
// set the KB transpose
void seq_engine_set_kbtrans(int kbtrans) {
    int val = kbtrans;
    // shift up by octave into valid range
    while(val < SEQ_ENGINE_KEY_TRANSPOSE_MIN) {
        val += 12;
    }
    // shift down by octave into valid range
    while(val > SEQ_ENGINE_KEY_TRANSPOSE_MAX) {
        val -= 12;
    }
    sestate.kbtrans = val;
    // fire event
    state_change_fire1(SCE_ENG_KBTRANS, sestate.kbtrans);
}

//
// arp note control - for output from arp
//
// start an arp note on a track
void seq_engine_arp_start_note(int track, struct midi_msg *msg, int rotate) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) return;
    // Arp attacks use current persistent Bias controls, not local Gli slots
    // from the chord input. Releases and arp gate timing remain unchanged.
    outproc_deliver_arp(sestate.scene_current, track, msg,
        sestate.glide_duration[track], sestate.glide_curve[track], rotate);
}

// stop an arp note on a track
void seq_engine_arp_stop_note(int track, struct midi_msg *msg) {
    outproc_deliver_msg(sestate.scene_current, track,
        msg, OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);  // send note
}

//
// local functions
//
//
// MIDI input
//
// handle MIDI from keyboards and MIDI input ports
void seq_engine_handle_midi_msg(struct midi_msg *msg) {
    struct midi_msg send_msg;
    int track, live_mode, record_mode, run_state, step_edit_enable;

    // handle system command and realtime
    if((msg->status & 0xf0) == 0xf0) {
        switch(msg->status) {
            //
            // clock messages
            //
            case MIDI_TIMING_TICK:
                // only deliver clock msg if port is enabled for clock in
                if(sestate.midi_clock_source == msg->port - MIDI_PORT_IN_OFFSET) {
                    midi_clock_midi_rx_tick();
                }
                break;
            case MIDI_CLOCK_START:
                // only deliver clock msg if port is enabled for clock in
                if(sestate.midi_clock_source == msg->port - MIDI_PORT_IN_OFFSET) {
                    midi_clock_midi_rx_start();
                }
                break;
            case MIDI_CLOCK_CONTINUE:
                // only deliver clock msg if port is enabled for clock in
                if(sestate.midi_clock_source == msg->port - MIDI_PORT_IN_OFFSET) {
                    midi_clock_midi_rx_continue();
                }
                break;
            case MIDI_CLOCK_STOP:
                // only deliver clock msg if port is enabled for clock in
                if(sestate.midi_clock_source == msg->port - MIDI_PORT_IN_OFFSET) {
                    midi_clock_midi_rx_stop();
                }
                break;
        }
    }
    // handle channel messages
    else {
        midi_utils_copy_msg(&send_msg, msg);  // copy so we can modify contents
        switch(send_msg.status & 0xf0) {
            case MIDI_NOTE_ON:
                // do keyboard velocity scaling
                send_msg.data1 = seq_utils_clamp(send_msg.data1 +
                    sestate.key_velocity_scale, 1, 0x7f);
                break;
            case MIDI_CONTROL_CHANGE:
                // ignore CC >= 120
                if(send_msg.data0 >= MIDI_CONTROLLER_ALL_SOUNDS_OFF) {
                    return;
                }
                break;
        }

        // check each track
        live_mode = seq_ctrl_get_live_mode();
        record_mode = seq_ctrl_get_record_mode();
        run_state = seq_ctrl_get_run_state();
        step_edit_enable = step_edit_get_enable();

        for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
            // is the track unselected?
            if(seq_ctrl_get_track_select(track) == 0) {
                continue;
            }
            // handle live mode and recording (handles note list)
            // this will send even if we are muted since recording
            // can happen if a track is muted
            if(seq_ctrl_get_track_select(track) &&
                    (live_mode == SEQ_CTRL_LIVE_ON ||
                    (sestate.autolive && live_mode != SEQ_CTRL_LIVE_KBTRANS) ||
                    record_mode != SEQ_CTRL_RECORD_IDLE ||
                    (step_edit_enable && !run_state))) {
                seq_engine_live_send_msg(track, &send_msg);
            }
            // handle pass-through messages all the time
            seq_engine_live_passthrough(track, &send_msg);
        }
        // handle recording - must be after live send so we can use note list
        seq_engine_record_event(&send_msg);
        // handle transposing voice tracks
        // we can't be recording or in live mode, or editing
        if(seq_ctrl_get_live_mode() == SEQ_CTRL_LIVE_KBTRANS &&
                seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_IDLE &&
                !step_edit_get_enable() &&
                !sestate.sngmode.enable) {
            if((send_msg.status & 0xf0) == MIDI_NOTE_ON) {
                seq_engine_set_kbtrans(send_msg.data0 - SEQ_TRANSPOSE_CENTRE);
            }
        }
        // step edit wants all MIDI input on the keyboard control channel
        step_edit_handle_input(&send_msg);
    }
    // MIDI control wants all MIDI input on every channel
    midi_ctrl_handle_midi_msg(msg);  // send the raw data to preserve channel
}

//
// song mode
//
// process song mode stuff at a beat time
// called at the start of each beat before any notes are emitted
void seq_engine_song_mode_process(void) {
    int entry;
    // check that we are running
    if(sestate.sngmode.enable == 0) {
        return;
    }

    // see if it's time to change scenes
    if(sestate.sngmode.beat_count >= sestate.sngmode.total_beats) {
        entry = seq_engine_song_mode_find_next_scene(sestate.sngmode.current_entry);
        // no entry found - just turn off song mode
        if(entry == -1) {
            seq_ctrl_set_song_mode(0);  // stop song mode
            sestate.scene_next = -1;
        }
        // load the entry and reset stuff
        if(seq_engine_song_mode_load_entry(entry) == -1) {
            sestate.scene_next = -1;
        }
        else {
            sestate.scene_next = sestate.sngmode.current_scene;
        }
        sestate.sngmode.beat_count ++;
        // fire event
        state_change_fire0(SCE_ENG_SONG_MODE_STATUS);
    }
    // otherwise let's just increment the beat count
    else {
        sestate.sngmode.beat_count ++;
        // fire event
        state_change_fire0(SCE_ENG_SONG_MODE_STATUS);
    }
}

// song mode enable changed
void seq_engine_song_mode_enable_changed(int enable) {
    int entry;
    // we just turned off - just stop stuff and go away
    if(enable == 0) {
        sestate.sngmode.enable = 0;
        seq_engine_set_kbtrans(0);  // reset transpose
        state_change_fire0(SCE_ENG_SONG_MODE_STATUS);
        return;
    }
    entry = sestate.sngmode.current_entry;
    // don't change the current entry except if it has become null
    if(entry == -1 ||
            song_get_song_list_scene(sestate.sngmode.current_entry) ==
            SONG_LIST_SCENE_NULL) {
        entry = seq_engine_song_mode_find_next_scene(entry);
    }
    // if the entry is null we probably ran off the end - try searching again
    if(entry == -1) {
        entry = seq_engine_song_mode_find_next_scene(-1);
    }
    // no entry found - just turn off song mode
    if(entry == -1) {
        seq_ctrl_set_song_mode(0);  // this will cause us to get called again
        return;
    }
    // load the entry and reset stuff
    if(seq_engine_song_mode_load_entry(entry) == -1) {
        // entry couldn't be loaded
        return;
    }
    sestate.sngmode.enable = 1;
    // issue a reset to the playback
    seq_ctrl_reset_pos();
    // fire event
    state_change_fire0(SCE_ENG_SONG_MODE_STATUS);
}

// find the next song mode scene entry
// returns the entry or -1 if none is found
int seq_engine_song_mode_find_next_scene(int current_entry) {
    int i;
    for(i = (current_entry + 1); i < SEQ_SONG_LIST_ENTRIES; i ++) {
        if(song_get_song_list_scene(i) != SONG_LIST_SCENE_NULL) {
            return i;
        }
    }
    return -1;
}

// load a song mode entry and notify listeners
// returns -1 we couldn't load the entry or we hit a STOP event
int seq_engine_song_mode_load_entry(int entry) {
    int new_scene;
    // invalid entry
    if(entry < 0 || entry >= SEQ_SONG_LIST_ENTRIES) {
        // invalid entry - just turn off song mode
        seq_ctrl_set_song_mode(0);
        return -1;
    }
    new_scene = song_get_song_list_scene(entry);
    switch(new_scene) {
        case SONG_LIST_SCENE_NULL:
            return -1;
        case SONG_LIST_SCENE_RESET:  // restart from the first entry
            entry = seq_engine_song_mode_find_next_scene(-1);
            // no entry found - just turn off song mode
            if(entry == SONG_LIST_SCENE_NULL) {
                return -1;
            }
            break;
        case SONG_LIST_SCENE_REPEAT:  // repeat the current scene
            seq_ctrl_set_song_mode(0);
            return 0;
    }
    // set state
    sestate.sngmode.current_entry = entry;
    sestate.sngmode.current_scene =
        song_get_song_list_scene(sestate.sngmode.current_entry);
    sestate.sngmode.beat_count = 0;  // reset the current scene playback
    sestate.sngmode.total_beats =
        song_get_song_list_length(sestate.sngmode.current_entry);
    seq_engine_set_kbtrans(song_get_song_list_kbtrans(sestate.sngmode.current_entry));
    // change scenes
    seq_engine_change_scene(sestate.sngmode.current_scene);
    return 0;
}

//
// track event handling
//
// Resolve newly eligible tracks to a bounded fixed point before playback.
static void seq_engine_prepare_visits(struct seq_engine_step_visit *visits) {
    int track;
    // Resolve each eligible visit once. CCi can make an earlier track
    // newly due or unmask it; bounded rescans handle those targets before
    // audible playback. Prepared tracks never evaluate twice on this tick.
    {
        int pass, prepared;
        for(pass = 0; pass < SEQ_NUM_TRACKS; pass ++) {
            prepared = 0;
            for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
                if(!visits[track].prepared &&
                        sestate.clock_div_count[track] == 0 &&
                        pattern_get_step_enable(sestate.scene_current, track,
                            seq_engine_get_effective_pattern_type(track),
                            sestate.step_pos[track])) {
                    seq_engine_prepare_step(track, &visits[track]);
                    prepared = 1;
                }
            }
            if(!prepared) break;
        }
    }
    seq_engine_resolve_harmony(visits);

}

// Ordered gates and control resolution share one event snapshot with playback.
static void seq_engine_prepare_step(int track, struct seq_engine_step_visit *visit) {
    struct conditional_visit gates = {.scene = sestate.scene_current};
    struct track_event *event;
    int i, bias_note_found = 0;
    visit->prepared = 1;
    for(i = 0; i < SEQ_TRACK_POLY; i ++) {
        event = &visit->events[i];
        if(song_get_step_event(sestate.scene_current, track,
                sestate.step_pos[track], i, event) == -1) continue;
        if(!conditional_slot(&sestate.conditions[track], &gates, event)) continue;
        visit->slots |= 1u << i;
        if(event->type == SONG_EVENT_NOTE && !bias_note_found) {
            seq_engine_track_set_bias_output(track, event->data0);
            bias_note_found = 1;
        }
        else if(event->type == SONG_EVENT_INTERNAL_CC) {
            seq_engine_apply_internal_cc(track, event->data0, event->data1);
        }
    }
    conditional_commit(&sestate.conditions[track], &gates);
}

// Resolve only frozen eligible slots, after all CCi eligibility rescans.
// Root priority is independent of preparation order. Scales are applied in
// ascending source/slot order; the last eligible assignment to a target wins.
static void seq_engine_resolve_harmony(const struct seq_engine_step_visit *visits) {
    int source, slot, target, changed = 0, root_source = -1, root = SONG_ROOT_INHERIT;
    for(source = 0; source < SEQ_NUM_TRACKS; source++) {
        for(slot = 0; slot < SEQ_TRACK_POLY; slot++) {
            const struct track_event *event = &visits[source].events[slot];
            if((visits[source].slots & (1u << slot)) && event->type == SONG_EVENT_INVERSION &&
                    event->data0 <= SONG_INVERSION_MAX && event->data1 <= 1) {
                for(target = 0; target < SEQ_NUM_TRACKS; target++)
                    if(target != source && sestate.bias_track_map[target] == source) {
                        sestate.inversion[target] = event->data0;
                        sestate.compact[target] = event->data1;
                    }
            }
            if(!(visits[source].slots & (1u << slot)) ||
                    event->type != SONG_EVENT_HARMONY ||
                    event->data0 > SONG_HARMONY_SCALE_MAX ||
                    event->data1 > SONG_HARMONY_ROOT_MAX) continue;
            seq_engine_init_harmony_override();
            for(target = 0; target < SEQ_NUM_TRACKS; target++) {
                int scale = (int)event->data0 - 1;
                if(event->data0 != SONG_HARMONY_SCALE_KEEP &&
                        (target == source || sestate.bias_track_map[target] == source) &&
                        sestate.harmony_scale[target] != scale) {
                    sestate.harmony_scale[target] = scale;
                    changed = 1;
                }
            }
            if(event->data1 != SONG_HARMONY_ROOT_KEEP &&
                    (root_source < 0 || root_source == source)) {
                root_source = source;
                root = (int)event->data1 - SONG_HARMONY_ROOT_C;
            }
        }
    }
    if(root_source >= 0 && sestate.harmony_root != root) {
        sestate.harmony_root = root;
        changed = 1;
    }
    if(changed) state_change_fire0(SCE_ENG_HARMONY);
}

// Shared pre-output pitch stage: preview and playback cannot drift apart.
static int seq_engine_step_pitch_input(int track, int pitch) {
    int source = sestate.bias_track_map[track];
    int bias = source >= 0 && source < SEQ_NUM_TRACKS && source != track
        ? sestate.bias_track_output[source] : 0;
    int base = song_get_transpose(sestate.scene_current, track);
    int delta = seq_engine_get_internal_cc(track, MIDI_CTRL_CC_TRACK_TRANSPOSE, base) - base;
    // DRUM: Bias and CCi transpose are inactive; pitch selects the drum.
    if(sestate.track_type[track] == SONG_TRACK_TYPE_DRUM)
        return seq_utils_clamp(pitch, 0, 127);
    pitch += sestate.kbtrans + bias;
    if(seq_engine_get_effective_root(sestate.scene_current) < 0) {
        pitch += delta;
        if(!seq_utils_check_note_range(pitch)) return -32768;
    }
    return pitch;
}

void seq_engine_preview_step(int track, int step, struct seq_step_preview *preview) {
    int pitches[SEQ_TRACK_POLY], delays[SEQ_TRACK_POLY], count = 0;
    struct track_event event;
    memset(preview, 0, sizeof(*preview));
    if(track < 0 || track >= SEQ_NUM_TRACKS || step < 0 || step >= SEQ_NUM_STEPS ||
            sestate.arp_enable[track]) return;
    int interval = sestate.step_size[track];
    if(interval < 1) interval = 1;
    for(int slot = 0; slot < SEQ_TRACK_POLY; slot++) {
        if(song_get_step_event(sestate.scene_current, track, step, slot, &event) == -1 ||
                event.type != SONG_EVENT_NOTE || !event.data1) continue;
        pitches[count] = event.data0;
        int ticks = seq_utils_delay_ticks(event.delay == SEQ_START_DELAY_INHERIT
            ? song_get_start_delay(sestate.scene_current, track, step) : event.delay, interval);
        delays[count++] = seq_utils_clamp((ticks * 255 + interval / 2) / interval, 0, 255);
    }
    // Potential notes only: never evaluate gates or execute stored controls.
    if(sestate.track_type[track] != SONG_TRACK_TYPE_DRUM)
        voicing_transform(pitches, count, sestate.inversion[track], sestate.compact[track]);
    for(int i = 0; i < count; i++) {
        int pitch = seq_engine_step_pitch_input(track, pitches[i]);
        if(pitch == -32768) continue;
        pitch = outproc_preview_pitch(track, pitch);
        if(!seq_utils_check_note_range(pitch)) continue;
        int n = preview->count++;
        preview->pitch[n] = pitch; preview->delay[n] = delays[i];
    }
}

int seq_engine_humanize_arp_delay(int track) {
    return humanize_timing(&sestate.humanize[track], &sestate.humanize_random[track]);
}
int seq_engine_humanize_arp_velocity(int track, int velocity) {
    return humanize_velocity(&sestate.humanize[track], &sestate.humanize_random[track], velocity);
}

int seq_engine_humanize_get(int track, int param) {
    if(track < 0 || track >= SEQ_NUM_TRACKS || param < 0 || param >= HUMANIZE_PARAMS) return 0;
    return sestate.humanize[track].value[param];
}
void seq_engine_humanize_set(int track, int param, int value) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) return;
    humanize_set(&sestate.humanize[track], param, value);
}

void seq_engine_track_play_step(int track, int step,
        const struct seq_engine_step_visit *visit) {
    int i, temp, count = 0;
    int pitches[SEQ_TRACK_POLY], slots[SEQ_TRACK_POLY], voiced[SEQ_TRACK_POLY];
    int chord = sestate.arp_enable[track] && arp_chord_enabled(track);
    int chord_input[SEQ_TRACK_POLY], chord_count=0, chord_velocity=0;
    struct track_event event;
    struct midi_msg msg;

    for(i = 0; i < SEQ_TRACK_POLY; i++) {
        voiced[i] = visit->events[i].data0;
        if((visit->slots & (1u << i)) && visit->events[i].type == SONG_EVENT_NOTE &&
                visit->events[i].data1 > 0) {
            slots[count] = i; pitches[count++] = visit->events[i].data0;
        }
    }
    if(sestate.track_type[track] != SONG_TRACK_TYPE_DRUM && !sestate.arp_enable[track]) {
        voicing_transform(pitches, count, sestate.inversion[track], sestate.compact[track]);
        for(i = 0; i < count; i++) voiced[slots[i]] = pitches[i];
    }
    // Draw once per eligible ordinary group, never in control preparation/preview.
    int human_delay = 0;
    if(count && !sestate.arp_enable[track] &&
            song_get_ratchet_mode(sestate.scene_current, track, step) <= 1)
        human_delay = humanize_timing(&sestate.humanize[track], &sestate.humanize_random[track]);
    sestate.scheduling_glide[track] = sestate.glide_duration[track];
    sestate.scheduling_curve[track] = sestate.glide_curve[track];
    // play each event on the step
    for(i = 0; i < SEQ_TRACK_POLY; i ++) {
        // get the event and make sure it's valid
        if(visit->slots & (1u << i)) {
            event = visit->events[i];
            // handle event types
            switch(event.type) {
                case SONG_EVENT_GLIDE:
                    if(event.data0 <= 8 && event.data1 <= 127) {
                        sestate.scheduling_glide[track] = event.data0;
                        sestate.scheduling_curve[track] = event.data1;
                    }
                    break;
                case SONG_EVENT_NOTE:
                    temp = seq_engine_step_pitch_input(track, voiced[i]);
                    if(temp == -32768) continue;
                    if(chord) {
                        if(event.data1 && chord_count<SEQ_TRACK_POLY) {
                            if(!chord_count) chord_velocity=event.data1;
                            chord_input[chord_count++]=temp;
                        }
                        break;
                    }
                    midi_utils_enc_note_on(&msg, 0, 0, temp, event.data1);
                    seq_engine_track_start_note(track, step, event.length,
                        seq_utils_delay_ticks(event.delay == SEQ_START_DELAY_INHERIT
                            ? song_get_start_delay(sestate.scene_current, track, step)
                            : event.delay, sestate.step_size[track]) + (event.data1 ? human_delay : 0), &msg);
                    break;
                case SONG_EVENT_CC:
                    // send event directly
                    midi_utils_enc_control_change(&msg, 0, 0, event.data0, event.data1);
                    outproc_deliver_msg(sestate.scene_current, track, &msg,
                        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
                    break;
                case SONG_EVENT_PROGCHG:
                    // send event directly without note output processing
                    midi_utils_enc_program_change(&msg, 0, 0, event.data0);
                    outproc_deliver_msg(sestate.scene_current, track, &msg,
                        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_RAW);
                    break;
                case SONG_EVENT_INVERSION:
                case SONG_EVENT_HARMONY:
                    // Resolved atomically across all visits before any attacks.
                    break;
                case SONG_EVENT_INTERNAL_CC:
                    // Applied in the bias-resolution pass before track playback.
                    break;
                case SONG_EVENT_NULL:
                default:
                    log_warn("sese - unknown event type: %d", event.type);
                    return;
            }
        }
    }
    if(chord_count) arp_play_chord(track,chord_input,chord_count,chord_velocity,
        (sestate.step_size[track] * sestate.gate_time[track]) >> 7);
}

// start a note on a track playback - also figures out ratcheting and start delay
void seq_engine_track_start_note(int track, int step, int length, int delay, struct midi_msg *on_msg) {
    int i, free_slot = -1, total_len;
    struct midi_msg stolen;
    uint32_t min_time_remain = UINT32_MAX;
    int min_time_remain_slot = -1;
    // search for a free slot to put this event
    for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
        // slot is free
        if(sestate.track_active_notes[track][i].note.msg.status == 0) {
            free_slot = i;
        }
        // slot is in use
        else if(sestate.track_active_notes[track][i].note.tick_len < min_time_remain) {
            min_time_remain = sestate.track_active_notes[track][i].note.tick_len;
            min_time_remain_slot = i;
        }
    }
    // if there are no free slots, kill the shortest note and free the slot
    if(free_slot == -1) {
        // Release the stolen voice, never resend its note-on.
        stolen = sestate.track_active_notes[track][min_time_remain_slot].note.msg;
        midi_utils_note_on_to_off(&stolen);
        // A pending attack has no corresponding output voice to release.
        if(sestate.track_active_notes[track][min_time_remain_slot].start_delay_countdown == 0 &&
                !(sestate.track_active_notes[track][min_time_remain_slot].ratchet_note_count > 1 &&
                  sestate.track_active_notes[track][min_time_remain_slot].ratchet_gate_length_countdown < 0)) {
            // arp input
            if(sestate.arp_enable[track]) {
                arp_handle_input(track, &stolen);
            }
            // normal playback
            else {
                outproc_deliver_msg(sestate.scene_current, track,
                    &stolen,
                    OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
            }
        }
        free_slot = min_time_remain_slot;
    }
    // Keep simultaneous unisons distinct even when their releases are out of
    // order. The internal port tag never reaches wire routing or arp input.
    struct midi_msg scheduled;
    int human = !sestate.arp_enable[track] && on_msg->data1 > 0 &&
        song_get_ratchet_mode(sestate.scene_current, track, step) <= 1 &&
        sestate.humanize[track].value[HUMANIZE_ENABLE];
    if(!sestate.arp_enable[track]) {
        scheduled = *on_msg;
        scheduled.port = -2 - free_slot;
        if(human) scheduled.data1 = humanize_velocity(&sestate.humanize[track],
            &sestate.humanize_random[track], on_msg->data1);
        on_msg = &scheduled;
    }
    // now we have a slot we can use for this new note
    // put the note data into the slot and ensure it has a valid length
    midi_utils_copy_msg(&sestate.track_active_notes[track][free_slot].note.msg, on_msg);
    sestate.track_active_notes[track][free_slot].glide_duration = sestate.scheduling_glide[track];
    sestate.track_active_notes[track][free_slot].glide_curve = sestate.scheduling_curve[track];
    // figure out the total length scaled by gate override (for non-ratchet mode)
    // gate time of 0x80 is 100%
    total_len = (length * sestate.gate_time[track]) >> 7;
    if(total_len < 1) {
        sestate.track_active_notes[track][free_slot].note.tick_len = 1;
    }
    else {
        sestate.track_active_notes[track][free_slot].note.tick_len = total_len;
    }
    if(human) sestate.track_active_notes[track][free_slot].note.tick_len =
        humanize_gate(&sestate.humanize[track], &sestate.humanize_random[track],
            sestate.track_active_notes[track][free_slot].note.tick_len);
    // get the track params for the step
    sestate.track_active_notes[track][free_slot].start_delay_countdown =
        delay;
    sestate.track_active_notes[track][free_slot].ratchet_note_count =
        song_get_ratchet_mode(sestate.scene_current, track, step);

    // calculate ratchet stuff if we are making more than 1 note
    if(sestate.track_active_notes[track][free_slot].ratchet_note_count > 1) {
        // ratchet countdown
        sestate.track_active_notes[track][free_slot].ratchet_note_countdown =
            sestate.track_active_notes[track][free_slot].ratchet_note_count;
        // note length - based on step len not including gate time override
        sestate.track_active_notes[track][free_slot].ratchet_note_length =
            length / sestate.track_active_notes[track][free_slot].ratchet_note_count;
        if(sestate.track_active_notes[track][free_slot].ratchet_note_length < 1)
            sestate.track_active_notes[track][free_slot].ratchet_note_length = 1;
        sestate.track_active_notes[track][free_slot].ratchet_note_length_countdown =
            sestate.track_active_notes[track][free_slot].ratchet_note_length;
        // gate length - based on the note length scaled by the gate time
        // made to be 50% duty cycle by default (at 100% gate length override)
        sestate.track_active_notes[track][free_slot].ratchet_gate_length =
            (sestate.track_active_notes[track][free_slot].ratchet_note_length *
            sestate.gate_time[track]) >> 8;
        if(sestate.track_active_notes[track][free_slot].ratchet_gate_length < 1)
            sestate.track_active_notes[track][free_slot].ratchet_gate_length = 1;
        // make sure gate length is not longer than note length
        if(sestate.track_active_notes[track][free_slot].ratchet_gate_length >
                sestate.track_active_notes[track][free_slot].ratchet_note_length) {
            sestate.track_active_notes[track][free_slot].ratchet_gate_length =
                sestate.track_active_notes[track][free_slot].ratchet_note_length;
        }
        sestate.track_active_notes[track][free_slot].ratchet_gate_length_countdown =
            sestate.track_active_notes[track][free_slot].ratchet_gate_length;
    }

    // arp tracks always play immediately regardless of start delay
    if(sestate.arp_enable[track]) {
        arp_handle_input(track, on_msg);
        // reset delay countdown so we don't start the note again in the manager
        sestate.track_active_notes[track][free_slot].start_delay_countdown = 0;
        // we can't use ratcheting for arp tracks so let's just reset it so we don't use it
        sestate.track_active_notes[track][free_slot].ratchet_note_count = 1;
    }
    // normal notes play now if the start delay is zero
    else if(sestate.track_active_notes[track][free_slot].start_delay_countdown == 0) {
        outproc_deliver_glide(sestate.scene_current, track, on_msg,
            sestate.track_active_notes[track][free_slot].glide_duration,
            sestate.track_active_notes[track][free_slot].glide_curve);
    }
}

// manage notes - do ratcheting, delayed start and timeout
void seq_engine_track_manage_notes(int track) {
    struct midi_msg msg;
    int note;
    // find notes that are in use
    for(note = 0; note < SEQ_ENGINE_MAX_NOTES; note ++) {
        // check if the slot is in use
        if(sestate.track_active_notes[track][note].note.msg.status != 0) {
            // see if we are still waiting to start the note
            if(sestate.track_active_notes[track][note].start_delay_countdown) {
                sestate.track_active_notes[track][note].start_delay_countdown --;
                // time to start the note for reals - everything else is set up
                if(sestate.track_active_notes[track][note].start_delay_countdown == 0) {
                    outproc_deliver_glide(sestate.scene_current, track,
                        &sestate.track_active_notes[track][note].note.msg,
                        sestate.track_active_notes[track][note].glide_duration,
                        sestate.track_active_notes[track][note].glide_curve);
                }
            }
            // ratcheting is enabled so let's deal with that
            else if(sestate.track_active_notes[track][note].ratchet_note_count > 1) {
                if(sestate.track_active_notes[track][note].ratchet_gate_length_countdown > 0)
                    sestate.track_active_notes[track][note].ratchet_gate_length_countdown --;
                // gate timed out
                if(sestate.track_active_notes[track][note].ratchet_gate_length_countdown == 0) {
                    // Send exactly one release per attack, including repeated pitches.
                    sestate.track_active_notes[track][note].ratchet_gate_length_countdown = -1;
                    // make a copy and convert to note off
                    midi_utils_copy_msg(&msg, &sestate.track_active_notes[track][note].note.msg);
                    midi_utils_note_on_to_off(&msg);
                    outproc_deliver_msg(sestate.scene_current, track, &msg,
                        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
                }
                sestate.track_active_notes[track][note].ratchet_note_length_countdown --;
                // note timed out
                if(sestate.track_active_notes[track][note].ratchet_note_length_countdown <= 0) {
                    // see if we should start the note again
                    sestate.track_active_notes[track][note].ratchet_note_countdown --;
                    if(sestate.track_active_notes[track][note].ratchet_note_countdown > 0) {
                        outproc_deliver_glide(sestate.scene_current, track,
                            &sestate.track_active_notes[track][note].note.msg,
                            sestate.track_active_notes[track][note].glide_duration,
                            sestate.track_active_notes[track][note].glide_curve);
                        // reset stuff for the next note
                        sestate.track_active_notes[track][note].ratchet_note_length_countdown =
                            sestate.track_active_notes[track][note].ratchet_note_length;
                        sestate.track_active_notes[track][note].ratchet_gate_length_countdown =
                            sestate.track_active_notes[track][note].ratchet_gate_length;
                    }
                    // no more ratchet notes to play - just free the slot
                    else {
                        sestate.track_active_notes[track][note].note.msg.status = 0;  // free slot
                    }
                }
            }
            // the note is playing without ratcheting so let's just time it out
            else {
                sestate.track_active_notes[track][note].note.tick_len --;
                // time to kill the note and free the slot
                if(sestate.track_active_notes[track][note].note.tick_len == 0) {
                    // make a copy and convert to note off
                    midi_utils_copy_msg(&msg, &sestate.track_active_notes[track][note].note.msg);
                    midi_utils_note_on_to_off(&msg);
                    // arp input
                    if(sestate.arp_enable[track]) {
                        arp_handle_input(track, &msg);
                    }
                    // normal playback
                    else {
                        outproc_deliver_msg(sestate.scene_current, track, &msg,
                            OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
                    }
                    sestate.track_active_notes[track][note].note.msg.status = 0;  // free slot
                }
            }
        }
    }
}

// stop all playing notes
// Pending attacks have no output voice; cancellation must not send note-off.
static void seq_engine_track_cancel_pending(int track) {
    arp_cancel_pending(track);
    for(int note = 0; note < SEQ_ENGINE_MAX_NOTES; note++) {
        if(sestate.track_active_notes[track][note].start_delay_countdown > 0)
            sestate.track_active_notes[track][note].note.msg.status = 0;
    }
}

void seq_engine_track_stop_all_notes(int track) {
    arp_cancel_pending(track);
    if(arp_chord_enabled(track)) arp_stop_all_notes(track);
    struct midi_msg msg;
    int note;
    for(note = 0; note < SEQ_ENGINE_MAX_NOTES; note ++) {
        // note is active
        if(sestate.track_active_notes[track][note].note.msg.status != 0) {
            if(sestate.track_active_notes[track][note].start_delay_countdown > 0 ||
                    (sestate.track_active_notes[track][note].ratchet_note_count > 1 &&
                     sestate.track_active_notes[track][note].ratchet_gate_length_countdown < 0)) {
                sestate.track_active_notes[track][note].note.msg.status = 0;
                continue;
            }
            // make a copy and convert to note off
            midi_utils_copy_msg(&msg,
                &sestate.track_active_notes[track][note].note.msg);
            midi_utils_note_on_to_off(&msg);
            // arp input
            if(sestate.arp_enable[track]) {
                arp_handle_input(track, &msg);
            }
            // normal playback
            else {
                outproc_deliver_msg(sestate.scene_current, track, &msg,
                    OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
            }
            sestate.track_active_notes[track][note].note.msg.status = 0;  // free note
        }
    }
}

// set the track bias output
void seq_engine_track_set_bias_output(int track, int bias_note) {
    int val = bias_note;
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("setsbo - track invalid: %d", track);
        return;
    }
    // shift up by octave into valid range
    while(val < SEQ_ENGINE_KEY_TRANSPOSE_MIN) {
        val += 12;
    }
    // shift down by octave into valid range
    while(val > SEQ_ENGINE_KEY_TRANSPOSE_MAX) {
        val -= 12;
    }
    sestate.bias_track_output[track] = (bias_note - SEQ_TRANSPOSE_CENTRE);
}

// apply a transient internal CC to every track which names source_track as Bias Track
void seq_engine_apply_internal_cc(int source_track, int controller, int value) {
    int target, motion_length, scaled;
    if(!midi_ctrl_internal_cc_supported(controller)) {
        return;
    }
    for(target = 0; target < SEQ_NUM_TRACKS; target ++) {
        if(target == source_track || sestate.bias_track_map[target] != source_track) {
            continue;
        }
        if(controller == MIDI_CTRL_CC_MAGIC) {
            if(value>0 && value<=127 && !(sestate.magic_pending & (1u<<target)) &&
                    seq_ctrl_get_record_mode()==SEQ_CTRL_RECORD_IDLE && song_snapshot_idle()) {
                sestate.magic[target].source=source_track;
                int start=seq_engine_get_effective_motion_start(target);
                int length=seq_engine_get_effective_motion_length(target);
                if(length<1 || length>SEQ_NUM_STEPS) continue;
                sestate.magic[target].next=start;
                sestate.magic[target].remaining=length;
                sestate.magic_pending |= 1u<<target;
            }
            continue;
        }
        if(controller == MIDI_CTRL_CC_GLIDE_CURVE) {
            if(value >= 0 && value <= 127) sestate.glide_curve[target] = value;
            continue;
        }
        if(controller == MIDI_CTRL_CC_GLIDE) {
            if(value >= 0 && value <= 8) sestate.glide_duration[target] = value;
            continue;
        }
        motion_length = seq_engine_get_effective_motion_length(target);
        scaled = midi_ctrl_internal_cc_to_value(controller, value, motion_length);
        if((scaled < 0 && controller != MIDI_CTRL_CC_TRACK_TRANSPOSE) || sestate.internal_cc[target]
                [controller - MIDI_CTRL_CC_STEP_LENGTH] == scaled) {
            continue;
        }
        sestate.internal_cc[target]
            [controller - MIDI_CTRL_CC_STEP_LENGTH] = scaled;
        seq_engine_refresh_internal_cc_target(target, controller);
    }
}

// update cached/runtime modules after a transient override changes
void seq_engine_refresh_internal_cc_target(int track, int controller) {
    int divisions;
    int value = sestate.internal_cc[track]
        [controller - MIDI_CTRL_CC_STEP_LENGTH];
    switch(controller) {
        case MIDI_CTRL_CC_STEP_LENGTH:
            divisions = seq_utils_step_len_to_bar_divisions(value);
            sestate.bar_divisions[track] = divisions;
            sestate.clock_div_count[track] = 0;
            sestate.bar_div_remainder[track] = 0;
            if(divisions) {
                seq_engine_schedule_bar_div_step(track);
            }
            else {
                sestate.step_size[track] = seq_utils_step_len_to_ticks(value);
            }
            break;
        case MIDI_CTRL_CC_TRACK_MUTE:
            sestate.track_mute[track] = value;
            if(sestate.track_mute[track]) {
                arp_reset_distribution(track);
                seq_engine_track_stop_all_notes(track);
            }
            break;
        case MIDI_CTRL_CC_MOTION_START:
            sestate.motion_start[track] = value;
            break;
        case MIDI_CTRL_CC_MOTION_LENGTH:
            sestate.motion_len[track] = value;
            break;
        case MIDI_CTRL_CC_MOTION_DIR:
            seq_engine_set_direction(track, value);
            break;
        case MIDI_CTRL_CC_GATE_TIME:
            sestate.gate_time[track] = value;
            break;
        case MIDI_CTRL_CC_ARP_ENABLE:
            sestate.arp_enable[track] = value;
            arp_set_arp_enable(track, sestate.arp_enable[track]);
            if(!sestate.arp_enable[track]) {
                arp_clear_input(track);
                seq_engine_track_stop_all_notes(track);
            }
            outproc_stop_all_notes(track);
            break;
        case MIDI_CTRL_CC_ARP_TYPE:
            arp_set_type(track, value);
            break;
        case MIDI_CTRL_CC_ARP_SPEED:
            arp_set_speed(track, value);
            break;
        case MIDI_CTRL_CC_ARP_GATE_TIME:
            arp_set_gate_time(track, value);
            break;
        default:
            // Transpose, pattern and Euclidean values are read dynamically.
            break;
    }
}

// discard all transient automation; stored song values remain untouched
void seq_engine_clear_internal_cc(void) {
    sestate.magic_pending=0;
    memset(sestate.pitch_pending, 0, sizeof(sestate.pitch_pending));
    memset(sestate.timing_pending, 0, sizeof(sestate.timing_pending));
    outproc_reset_glide_owners();
    int track, index;
    int had_harmony = sestate.harmony_active;
    sestate.harmony_active = 0;
    sestate.harmony_root = SONG_ROOT_INHERIT;
    if(had_harmony) state_change_fire0(SCE_ENG_HARMONY);
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        sestate.glide_duration[track] = 0;
        sestate.glide_curve[track] = 64;
        sestate.scheduling_glide[track] = 0;
        sestate.scheduling_curve[track] = 64;
        sestate.inversion[track] = 0;
        sestate.compact[track] = 0;
        for(index = 0; index < 14; index ++) {
            sestate.internal_cc[track][index] =
                index == MIDI_CTRL_CC_TRACK_TRANSPOSE - MIDI_CTRL_CC_STEP_LENGTH ? -32768 : -1;
        }
    }
}

//
// live event handling
//
// send messages from the live input
// events get filtered for arp and key split here
// by the time we get here we know that live mode is on or we're not recording
void seq_engine_live_send_msg(int track, struct midi_msg *msg) {
    struct midi_msg release;
    if((msg->status & 0xf0) == MIDI_NOTE_ON && msg->data1 == 0) {
        release = *msg;
        midi_utils_rewrite_note_off(&release);
        seq_engine_live_send_msg(track, &release);
        return;
    }
    // handle event types
    switch(msg->status & 0xf0) {
        case MIDI_NOTE_OFF:
            // figure out key split mode - we care about this note if:
            //  - there is only one track selected
            //  - if there are multiple tracks selected and:
            //    - note matches the key split range of this track
            if(seq_ctrl_get_num_tracks_selected() < 2 ||
                    seq_engine_check_key_split_range(sestate.key_split[track],
                    msg->data0)) {
                // if arp is enabled on this track then send the messagfe there
                if(sestate.arp_enable[track]) {
                    arp_handle_input(track, msg);
                }
                // otherwise play it live
                else {
                    seq_engine_live_dequeue_note(track, msg);  // remove unprocessed pitch
                    outproc_deliver_msg(sestate.scene_current, track, msg,
                        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);  // send note
                }
            }
            break;
        case MIDI_NOTE_ON:
            // figure out key split mode - we care about this note if:
            //  - there is only one track selected
            //  - if there are multiple tracks selected and:
            //    - note matches the key split range of this track
            if(seq_ctrl_get_num_tracks_selected() < 2 ||
                    seq_engine_check_key_split_range(sestate.key_split[track],
                    msg->data0)) {
                // if arp is enabled on this track then send the message there
                if(sestate.arp_enable[track]) {
                    arp_handle_input(track, msg);
                }
                // otherwise play it live
                else {
                    // store unprocessed pitch
                    if(seq_engine_live_enqueue_note(track, msg) == -1) {
                        return;
                    }
                    outproc_deliver_msg(sestate.scene_current, track, msg,
                        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);  // send note
                }
            }
            break;
        case MIDI_POLY_KEY_PRESSURE:
            // figure out key split mode - we care about this note if:
            //  - there is only one track selected
            //  - if there are multiple tracks selected and:
            //    - note matches the key split range of this track
            if(seq_ctrl_get_num_tracks_selected() < 2 ||
                    seq_engine_check_key_split_range(sestate.key_split[track],
                    msg->data0)) {
                outproc_deliver_msg(sestate.scene_current, track, msg,
                    OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
            }
            break;
        case MIDI_CONTROL_CHANGE:
            // keep track of damper pedal
            if(msg->data0 == MIDI_CONTROLLER_DAMPER) {
                if(msg->data1 >= 64) {
                    sestate.live_damper_pedal[track] = 1;
                }
                else {
                    sestate.live_damper_pedal[track] = 0;
                }
            }
            outproc_deliver_msg(sestate.scene_current, track, msg,
                OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
            break;
        case MIDI_CHANNEL_PRESSURE:
            outproc_deliver_msg(sestate.scene_current, track, msg,
                OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
            break;
        default:
            break;
    }
}

// queue note that is currently pressed down so we can stop it later
// returns -1 if there are no more slots to queue the note
int seq_engine_live_enqueue_note(int track, struct midi_msg *on_msg) {
    int i, free_slot = -1;
    // search for a free slot to put the note
    for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
        if(sestate.live_active_notes[track][i].status == 0) {
            free_slot = i;
            break;
        }
    }
    // no free slots - return error
    if(free_slot == -1) {
        return -1;
    }
    midi_utils_copy_msg(&sestate.live_active_notes[track][free_slot], on_msg);
    return 0;
}

// dequeue note that is currently pressed down so we can stop it later
void seq_engine_live_dequeue_note(int track, struct midi_msg *off_msg) {
    int i;
    // search for the note on that corresponds to our note off
    for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
        // check if the note on in the queue corresponds to our note off
        if(sestate.live_active_notes[track][i].status != 0 &&
                midi_utils_compare_note_msg(&sestate.live_active_notes[track][i], off_msg)) {
            sestate.live_active_notes[track][i].status = 0;  // free the slot
            break;
        }
    }
}

// get the number of currently held live notes on a track
int seq_engine_live_get_num_notes(int track) {
    int i, count = 0;
    // search for live notes
    for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
        if(sestate.live_active_notes[track][i].status != 0) {
            count ++;
        }
    }
    return count;
}

// stop all live notes on a track - used if we disable live mode or switch tracks
void seq_engine_live_stop_all_notes(int track) {
    arp_cancel_pending(track);
    struct midi_msg msg;
    int i;
    // search for the notes that we need to turn off
    for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
        if(sestate.live_active_notes[track][i].status != 0) {
            midi_utils_note_on_to_off(&sestate.live_active_notes[track][i]);
            outproc_deliver_msg(sestate.scene_current, track,
                &sestate.live_active_notes[track][i],
                OUTPROC_DELIVER_BOTH,
                OUTPROC_OUTPUT_PROCESSED);
            sestate.live_active_notes[track][i].status = 0;  // free the slot
        }
    }
    // turn off the damper pedal if we had it down
    if(sestate.live_damper_pedal[track]) {
        midi_utils_enc_control_change(&msg, 0, 0, MIDI_CONTROLLER_DAMPER, 0);
        outproc_deliver_msg(sestate.scene_current, track, &msg,
            OUTPROC_DELIVER_BOTH,
            OUTPROC_OUTPUT_PROCESSED);
    }
    sestate.live_damper_pedal[track] = 0;
    // reset pitch bend if we used it
    if(sestate.live_active_bend[track]) {
        midi_utils_enc_pitch_bend(&msg, 0, 0, 0);
        outproc_deliver_msg(sestate.scene_current, track, &msg,
            OUTPROC_DELIVER_BOTH,
            OUTPROC_OUTPUT_PROCESSED);
        sestate.live_active_bend[track] = 0;
    }
}

// handle some keyboard messages always
void seq_engine_live_passthrough(int track, struct midi_msg *msg) {
    switch(msg->status & 0xf0) {
        case MIDI_CONTROL_CHANGE:
            switch(msg->data0) {
                case MIDI_CONTROLLER_ALL_SOUNDS_OFF:
                    outproc_deliver_msg(sestate.scene_current, track, msg,
                        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
                    break;
            }
            break;
        case MIDI_PROGRAM_CHANGE:
            // set the program on the A output only
            seq_ctrl_set_midi_program(track, 0, msg->data0);
            break;
        case MIDI_PITCH_BEND:
            // echo to the track
            outproc_deliver_msg(sestate.scene_current, track, msg,
                OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_PROCESSED);
            sestate.live_active_bend[track] = 1;  // mark that we bent
            break;
        default:
            break;
    }
}

//
// recording
//
// record the event
void seq_engine_record_event(struct midi_msg *msg) {
    int i;
    struct track_event trkevent = {.delay = SEQ_START_DELAY_INHERIT};

    // see if we need to start recording mode
    // this might be the first event that enables recording
    if(seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_ARM) {
        // no clock - time for step mode
        if(!midi_clock_get_running()) {
            seq_ctrl_set_record_mode(SEQ_CTRL_RECORD_STEP);
        }
    }

    // handle step record mode
    // make sure we're still recording on this track
    if(seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_STEP) {
        // handle held note list
        switch(msg->status & 0xf0) {
            case MIDI_NOTE_OFF:
                // remove note
                for(i = 0; i < SEQ_TRACK_POLY; i ++) {
                    if(sestate.record_events[i].msg.status == MIDI_NOTE_ON &&
                            sestate.record_events[i].msg.data0 == msg->data0) {
                        sestate.record_events[i].msg.status = 0;
                        sestate.record_event_count --;
                    }
                }
                break;
            case MIDI_NOTE_ON:
                // keep track of note for advancing
                for(i = 0; i < SEQ_TRACK_POLY; i ++) {
                    if(sestate.record_events[i].msg.status == 0) {
                        sestate.record_events[i].msg.status = MIDI_NOTE_ON;
                        sestate.record_events[i].msg.data0 = msg->data0;
                        sestate.record_event_count ++;
                        break;
                    }
                }
                break;
        }

        // handle different message types
        switch(msg->status & 0xf0) {
            case MIDI_NOTE_OFF:
                // time to advance
                if(sestate.record_event_count <= 0) {
                    seq_engine_step_sequence_advance();
                    sestate.record_event_count = 0;
                }
                break;
            case MIDI_NOTE_ON:
                // make sure we have enough space to record
                if(sestate.record_event_count < SEQ_TRACK_POLY) {
                    // record the note
                    trkevent.type = SONG_EVENT_NOTE;
                    trkevent.data0 = msg->data0;
                    trkevent.data1 = msg->data1;
                    // scale step length by the gate time
                    trkevent.length = (sestate.step_size[sestate.first_track] *
                        sestate.gate_time[sestate.first_track]) >> 7;
                    if(trkevent.length < 1) {
                        trkevent.length = 1;
                    }
                    if(seq_engine_record_undo() < 0) return;
                    song_add_step_event(sestate.scene_current,
                        sestate.first_track, sestate.record_pos, &trkevent);
                }
                break;
            case MIDI_CONTROL_CHANGE:
                // handle damper pedal for inserting rests - all notes must be released
                if(msg->data0 == MIDI_CONTROLLER_DAMPER && msg->data1 == 127 &&
                        sestate.record_event_count == 0) {
                    if(seq_engine_record_undo() < 0) return;
                    song_clear_step(sestate.scene_current,
                        sestate.first_track, sestate.record_pos);
                    // move ahead to skip step
                    seq_engine_step_sequence_advance();
                }
                // other kinds of CC
                else if(msg->data0 < MIDI_CONTROLLER_ALL_SOUNDS_OFF) {
                    // add / edit the CC
                    trkevent.type = SONG_EVENT_CC;
                    trkevent.data0 = msg->data0;
                    trkevent.data1 = msg->data1;
                    if(seq_engine_record_undo() < 0) return;
                    song_add_step_event(sestate.scene_current,
                        sestate.first_track, sestate.record_pos, &trkevent);
                }
                break;
            default:
                // only NOTE events can be recorded in step sequencer mode
                break;
        }
    }
    // handle realtime record
    else if(seq_ctrl_get_record_mode() == SEQ_CTRL_RECORD_RT) {
        // make sure there is enough space in the list
        if(sestate.record_event_count == SEQ_ENGINE_RECORD_EVENTS_MAX) {
            return;
        }
        // handle different message types
        switch(msg->status & 0xf0) {
            case MIDI_NOTE_OFF:
                // search for note on already in recording list
                for(i = 0; i < sestate.record_event_count; i ++) {
                    // make sure this is the note we want
                    if(sestate.record_events[i].tick_len == 0 &&
                            sestate.record_events[i].msg.status == MIDI_NOTE_ON &&
                            sestate.record_events[i].msg.data0 == msg->data0) {
                        // record the note length to the existing data
                        sestate.record_events[i].tick_len = midi_clock_get_tick_pos() -
                            sestate.record_events[i].tick_pos;
                        break;
                    }
                }
                break;
            case MIDI_NOTE_ON:
                // add note to recording list
                sestate.record_events[sestate.record_event_count].tick_pos = midi_clock_get_tick_pos();
                sestate.record_events[sestate.record_event_count].tick_len = 0;
                sestate.record_events[sestate.record_event_count].msg.port = 0;
                sestate.record_events[sestate.record_event_count].msg.len = 3;
                sestate.record_events[sestate.record_event_count].msg.status = MIDI_NOTE_ON;
                sestate.record_events[sestate.record_event_count].msg.data0 = msg->data0;
                sestate.record_events[sestate.record_event_count].msg.data1 = msg->data1;
                sestate.record_event_count ++;
                break;
            case MIDI_CONTROL_CHANGE:
                // add CC to recording list
                sestate.record_events[sestate.record_event_count].tick_pos = midi_clock_get_tick_pos();
                sestate.record_events[sestate.record_event_count].tick_len = 0;  // unused
                sestate.record_events[sestate.record_event_count].msg.port = 0;
                sestate.record_events[sestate.record_event_count].msg.len = 3;
                sestate.record_events[sestate.record_event_count].msg.status = MIDI_CONTROL_CHANGE;
                sestate.record_events[sestate.record_event_count].msg.data0 = msg->data0;
                sestate.record_events[sestate.record_event_count].msg.data1 = msg->data1;
                sestate.record_event_count ++;
                break;
            default:
                break;
        }
    }
}

// advance the step sequencer position and possibly end recording
void seq_engine_step_sequence_advance(void) {
    sestate.record_pos = (sestate.record_pos + 1) & (SEQ_NUM_STEPS - 1);
    // end the sequence
    if(sestate.record_pos == ((sestate.motion_start[sestate.first_track] +
            sestate.motion_len[sestate.first_track]) & (SEQ_NUM_STEPS - 1))) {
        seq_ctrl_set_record_mode(SEQ_CTRL_RECORD_IDLE);  // end recording mode
        seq_ctrl_set_live_mode(SEQ_CTRL_LIVE_OFF);  // turn off live mode
        return;
    }
    seq_engine_highlight_step_record_pos();
}

// move the step sequence position manually
void seq_engine_step_sequence_shuttle(int change) {
    // compute new position and wrap around
    seq_engine_compute_next_pos(sestate.first_track,
        &sestate.record_pos, change);
    seq_engine_highlight_step_record_pos();
}

// ---- live recording timing ----
static int rec_timing = SEQ_REC_TIMING_STEP;
void seq_engine_set_rec_timing(int mode) {
    rec_timing = mode >= 0 && mode <= SEQ_REC_TIMING_MAX ? mode : SEQ_REC_TIMING_STEP;
}
int seq_engine_get_rec_timing(void) { return rec_timing; }

int seq_engine_record_place(int mode, int rel, int size, int len, int *delay) {
    // step fractions in the order of the relative delay codes (1/8..7/8),
    // as 24ths of a step (24 = lcm of 8, 4, 3, 2)
    static const int frac24[7] = {3, 6, 8, 12, 16, 18, 21};
    int idx, offset;
    *delay = SEQ_START_DELAY_INHERIT;
    if(size < 1 || len < 1) return 0;
    if(rel < -size) rel = -size;
    if(mode == SEQ_REC_TIMING_STEP) {
        // nearest step (classic): the half-step lead-in keeps this >= 0
        idx = (rel + size + (size >> 1)) / size - 1;
        return ((idx % len) + len) % len;
    }
    // step the attack was played in, and its offset within that step
    idx = (rel + size) / size - 1;
    offset = rel - idx * size;
    // loose playing: within 1/16 of a step snaps onto the step
    if(offset * 16 < size) offset = 0;
    else if((size - offset) * 16 <= size) {idx++; offset = 0;}
    if(offset) {
        // nearest fraction, or the next step if that is nearer (24ths of ticks)
        int best = -1, err = (size - offset) * 24;
        for(int i = 0; i < 7; i++) {
            int e = offset * 24 - size * frac24[i];
            if(e < 0) e = -e;
            if(e < err) {err = e; best = i;}
        }
        if(best < 0) idx++;
        else *delay = SEQ_START_DELAY_REL_FIRST + best;
    }
    return ((idx % len) + len) % len;
}

// Display-only view of the pending take. Runs in the GUI loop while the 1 ms
// timer appends: a hit is complete before the count is raised, so reading up
// to a snapshot of the count is safe; a write/reset mid-read only shows one
// stale frame, which the next refresh corrects.
int seq_engine_record_preview(int track, uint8_t *pitch, uint8_t *step,
        uint8_t *velocity, int max) {
    int count, found = 0;
    if(seq_ctrl_get_record_mode() != SEQ_CTRL_RECORD_RT ||
            track != sestate.first_track ||
            sestate.track_type[track] != SONG_TRACK_TYPE_DRUM) return 0;
    count = *(volatile int *)&sestate.record_event_count;
    __asm__ volatile("" ::: "memory");
    uint32_t pos = sestate.record_pos;
    int size = sestate.step_size[track], len = sestate.motion_len[track];
    int start = sestate.motion_start[track];
    if(size < 1 || len < 1) return 0;
    for(int i = 0; i < count && i < SEQ_ENGINE_RECORD_EVENTS_MAX && found < max; i++) {
        struct midi_event *e = &sestate.record_events[i];
        if(e->msg.status != MIDI_NOTE_ON || e->tick_pos < pos ||
                e->tick_pos >= pos + (uint32_t)(len * size)) continue;
        // same placement as seq_engine_record_write_tracks
        int delay;
        step[found] = (seq_engine_record_place(rec_timing,
            (int)(e->tick_pos - pos) - (size >> 1), size, len, &delay) + start) & (SEQ_NUM_STEPS - 1);
        pitch[found] = e->msg.data0 & 0x7f;
        velocity[found] = e->msg.data1 & 0x7f;
        found++;
    }
    return found;
}

// write the recorded tracks to the song
// if there is no data then the song is not overwritten
void seq_engine_record_write_tracks(void) {
    int i, j, rn, step, temp;
    int damper_held;
    int used_notes[128];  // note numbers
    struct track_event trkevent = {.delay = SEQ_START_DELAY_INHERIT};

    // ignore blank recording
    if(sestate.record_event_count == 0) {
        return;
    }

    if(seq_engine_record_undo() < 0) return;

    // keep track of damper state
    damper_held = 0;

    // event times are offset by approx. 1/2 step time
    // for drum track mode we need to figure out which notes are in our
    // recording and then clear them from the existing recording (selective
    // overdub) mode
    if(sestate.track_type[sestate.first_track] == SONG_TRACK_TYPE_DRUM) {
        // clear the used notes list
        for(i = 0; i < 128; i ++) {
            used_notes[i] = 0;
        }
        // scan the note list and figure out which pitches are in use
        for(rn = 0; rn < sestate.record_event_count; rn ++) {
            // make sure this event fits within our desired step range
            if(sestate.record_events[rn].tick_pos < sestate.record_pos ||
                    sestate.record_events[rn].tick_pos >=
                    (sestate.record_pos + (sestate.motion_len[sestate.first_track] *
                    sestate.step_size[sestate.first_track]))) {
                continue;
            }
            // flag the note
            if(sestate.record_events[rn].msg.status == MIDI_NOTE_ON) {
                used_notes[sestate.record_events[rn].msg.data0 & 0x7f] = 1;
            }
        }
        // scan the existing track and remove notes as necessary
        for(i = 0; i < sestate.motion_len[sestate.first_track]; i ++) {
            step = (sestate.motion_start[sestate.first_track] + i) &
                (SEQ_NUM_STEPS - 1);
            // check events on step that match a note that exists in our recording
            for(j = 0; j < SEQ_TRACK_POLY; j ++) {
                if(song_get_step_event(sestate.scene_current,
                        sestate.first_track, step, j, &trkevent) == -1) {
                    continue;
                }
                if(trkevent.type == SONG_EVENT_NOTE && used_notes[trkevent.data0 & 0x7f] == 1) {
                    song_clear_step_event(sestate.scene_current,
                        sestate.first_track, step, j);
                }
            }
        }
    }

    // attempt to insert recorded events into track
    for(rn = 0; rn < sestate.record_event_count; rn ++) {
        // make sure this event fits within our desired step range
        if(sestate.record_events[rn].tick_pos < sestate.record_pos ||
                sestate.record_events[rn].tick_pos >=
                (sestate.record_pos + (sestate.motion_len[sestate.first_track] *
                sestate.step_size[sestate.first_track]))) {
            continue;
        }
        // calculate actual step on track (and, off the grid, the note delay);
        // record_pos is half a step before the region start
        int rec_delay;
        step = (seq_engine_record_place(rec_timing,
            (int)(sestate.record_events[rn].tick_pos - sestate.record_pos) -
            (sestate.step_size[sestate.first_track] >> 1),
            sestate.step_size[sestate.first_track], sestate.motion_len[sestate.first_track],
            &rec_delay) + sestate.motion_start[sestate.first_track]) & (SEQ_NUM_STEPS - 1);
        // insert event
        switch(sestate.record_events[rn].msg.status) {
            case MIDI_NOTE_ON:
                // key split excludes this note on this track
                if(seq_ctrl_get_num_tracks_selected() > 1 &&
                        seq_engine_check_key_split_range(sestate.key_split[sestate.first_track],
                        trkevent.data0) == 0) {
                    break;
                }
                trkevent.type = SONG_EVENT_NOTE;
                trkevent.delay = rec_delay;
                trkevent.data0 = sestate.record_events[rn].msg.data0;
                trkevent.data1 = sestate.record_events[rn].msg.data1;
                // note was held down past loop end (tick_len is 0)
                if(sestate.record_events[rn].tick_len == 0) {
                    trkevent.length = (((sestate.motion_start[sestate.first_track] +
                        sestate.motion_len[sestate.first_track]) - step) &
                        (SEQ_NUM_STEPS - 1)) * sestate.step_size[sestate.first_track];
                }
                // proper note length
                else {
                    trkevent.length = sestate.record_events[rn].tick_len;
                }
                song_add_step_event(sestate.scene_current,
                    sestate.first_track, step, &trkevent);
                break;
            case MIDI_CONTROL_CHANGE:
                temp = 0;  // update flag
                // check to see if we already have this CC on this step
                for(i = 0; i < SEQ_TRACK_POLY; i ++) {
                    // no event in slot
                    if(song_get_step_event(sestate.scene_current,
                            sestate.first_track, step, i, &trkevent) == -1) {
                        continue;
                    }
                    // CC matches - update value
                    if(trkevent.type == SONG_EVENT_CC &&
                            trkevent.data0 == sestate.record_events[rn].msg.data0) {
                        trkevent.data1 = sestate.record_events[rn].msg.data1;  // update value
                        song_set_step_event(sestate.scene_current,
                            sestate.first_track, step, i, &trkevent);
                        temp = 1;  // update flag
                        // check to see if we got the damper
                        if(sestate.record_events[rn].msg.data0 == MIDI_CONTROLLER_DAMPER) {
                            if(sestate.record_events[rn].msg.data1 > 0) {
                                damper_held = 1;
                            }
                            else {
                                damper_held = 0;
                            }
                        }
                        break;
                    }
                }
                // CC is not already on step - add it
                if(temp == 0) {
                    trkevent.type = SONG_EVENT_CC;
                    trkevent.data0 = sestate.record_events[rn].msg.data0;
                    trkevent.data1 = sestate.record_events[rn].msg.data1;
                    song_add_step_event(sestate.scene_current,
                        sestate.first_track, step, &trkevent);
                    // check to see if we got the damper
                    if(sestate.record_events[rn].msg.data0 == MIDI_CONTROLLER_DAMPER) {
                        if(sestate.record_events[rn].msg.data1 > 0) {
                            damper_held = 1;
                        }
                        else {
                            damper_held = 0;
                        }
                    }
                }
                break;
            default:
                break;
        }
    }
    // if the damper is still down at the end of the track
    // turn it off on the last step
    if(damper_held) {
        trkevent.type = SONG_EVENT_CC;
        trkevent.data0 = MIDI_CONTROLLER_DAMPER;
        trkevent.data1 = 0;
        step = (sestate.motion_start[sestate.first_track] +
            sestate.motion_len[sestate.first_track] - 1) & (SEQ_NUM_STEPS - 1);
        song_add_step_event(sestate.scene_current,
            sestate.first_track, step, &trkevent);
    }
}

//
// change event handlers
//
// the live mode changed
void seq_engine_live_mode_changed(int newval) {
    int track;
    switch(newval) {
        case SEQ_CTRL_LIVE_ON:
            // kill playback notes if live is turned on
            for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
                // if the track is selected and not muted
                if(seq_ctrl_get_track_select(track) && !sestate.track_mute[track]) {
                    // if arp enabled make sure we clear its input
                    if(sestate.arp_enable[track]) {
                        arp_clear_input(track);
                    }
                    seq_engine_track_stop_all_notes(track);
                }
            }
            break;
        case SEQ_CTRL_LIVE_OFF:
            // kill live notes if live is turned off
            for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
                // if the track is selected and not muted
                if(seq_ctrl_get_track_select(track) && !sestate.track_mute[track]) {
                    // if arp enabled make sure we clear its input
                    if(sestate.arp_enable[track]) {
                        arp_clear_input(track);
                    }
                    seq_engine_live_stop_all_notes(track);
                }
            }
            break;
        default:
            break;
    }
}

// the autolive mode changed
void seq_engine_autolive_mode_changed(int newval) {
    // disabling
    if(!newval) {
        // if we are not also in LIVE mode we should force notes to stop
        if(seq_ctrl_get_live_mode() == SEQ_CTRL_LIVE_OFF) {
            seq_engine_live_mode_changed(SEQ_CTRL_LIVE_OFF);
        }
    }
    sestate.autolive = newval;
}

// track select changed on a track
void seq_engine_track_select_changed(int track, int newval) {
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("setsc - track invalid: %d", track);
        return;
    }
    if(!newval) {
        // if live mode is active get rid of all live notes
        if(sestate.autolive || seq_ctrl_get_live_mode() == SEQ_CTRL_LIVE_ON) {
            // if arp enabled make sure we clear its input
            if(sestate.arp_enable[track]) {
                arp_clear_input(track);
            }
            seq_engine_live_stop_all_notes(track);
        }
    }
}

// mute select changed on a track
void seq_engine_mute_select_changed(int scene, int track, int newval) {
    // ignore scenes we are not handling now
    if(scene != sestate.scene_current) {
        return;
    }
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("semsc - track invalid: %d", track);
        return;
    }
    if(newval) {
        sestate.track_mute[track] = 1;
        arp_reset_distribution(track);
        seq_engine_track_cancel_pending(track);
        // stop notes on track that is now muted
        seq_engine_live_stop_all_notes(track);
    }
    else {
        sestate.track_mute[track] = 0;
    }
}

// the key split setting changed
void seq_engine_key_split_changed(int track, int mode) {
    int i;
    // stop all notes because we might not be able to turn them off now
    for(i = 0; i < SEQ_NUM_TRACKS; i ++) {
        seq_engine_live_stop_all_notes(i);
    }
}

// the arp type changed on a track
void seq_engine_arp_type_changed(int scene, int track, int type) {
    // ignore scenes we are not handling now
    if(scene != sestate.scene_current) {
        return;
    }
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("seatc - track invalid: %d", track);
        return;
    }
    arp_set_type(track, type);
}

// the arp speed changed on a track
void seq_engine_arp_speed_changed(int scene, int track, int speed) {
    // ignore scenes we are not handling now
    if(scene != sestate.scene_current) {
        return;
    }
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("seasc - track invalid: %d", track);
        return;
    }
    arp_set_speed(track, speed);
}

// the arp gate time changed on a track
void seq_engine_arp_gate_time_changed(int scene, int track, int time) {
    // ignore scenes we are not handling now
    if(scene != sestate.scene_current) {
        return;
    }
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("seagtc - track invalid: %d", track);
        return;
    }
    arp_set_gate_time(track, time);
}

// the arp enable changed on a track
void seq_engine_arp_enable_changed(int scene, int track, int enable) {
    int i;
    // ignore scenes we are not handling now
    if(scene != sestate.scene_current) {
        return;
    }
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        log_error("seaec - track invalid: %d", track);
        return;
    }

    // arp is enabled
    if(enable) {
        arp_set_arp_enable(track, 1);  // enable arp
        // if live is enabled on the track
        if(seq_ctrl_get_track_select(track) &&
               seq_ctrl_get_live_mode() == SEQ_CTRL_LIVE_ON) {
            // let's transfer notes to the arp
            for(i = 0; i < SEQ_ENGINE_MAX_NOTES; i ++) {
                // note is active
                if(sestate.live_active_notes[track][i].status != 0) {
                    arp_handle_input(track, &sestate.live_active_notes[track][i]);
                }
            }
            // turn off live notes
            seq_engine_live_stop_all_notes(track);
        }
        // if we're doing playback then stop all the playback notes on the track
        else {
            seq_engine_track_stop_all_notes(track);
        }
    }
    // arp is disabled
    else {
        arp_set_arp_enable(track, 0);  // disable arp
    }
    outproc_stop_all_notes(track);  // make sure notes are off
}

//
// misc
//
// a song was loaded - time to reset stuff
void seq_engine_song_loaded(int song) {
    snapshot_queued = undo_queued = 0;
    song_snapshot_clear();
    sestate.pitch_reference_valid = 0;
    int track, mapnum;
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        seq_engine_track_stop_all_notes(track);
        memset(&sestate.humanize[track], 0, sizeof(sestate.humanize[track]));
        conditional_reset(&sestate.conditions[track], track);
    }
    seq_engine_clear_internal_cc();
    sestate.scene_current = (SEQ_NUM_SCENES - 1);
    sestate.scene_next = 0;
    seq_engine_set_kbtrans(0);  // reset kbtrans
    // load stuff from song
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        for(mapnum = 0; mapnum < SEQ_NUM_TRACK_OUTPUTS; mapnum ++) {
            seq_engine_send_program(track, mapnum);
        }
    }
    sestate.autolive = song_get_midi_autolive();
    seq_engine_recalc_params();
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        conditional_reset(&sestate.conditions[track], track);
    }
}

// recalculate the running parameters from the song
void seq_engine_recalc_params(void) {
    int track, dist_start, dist_end;
    sestate.midi_clock_source = song_get_midi_clock_source();
    sestate.first_track = seq_ctrl_get_first_track();
    sestate.key_velocity_scale = song_get_key_velocity_scale();
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        sestate.key_split[track] =
            song_get_key_split(track);
        sestate.bias_track_map[track] =
            song_get_bias_track(sestate.scene_current, track);
        sestate.arp_enable[track] = seq_engine_get_internal_cc(track,
            MIDI_CTRL_CC_ARP_ENABLE,
            song_get_arp_enable(sestate.scene_current, track));
        {
            int step_length = seq_engine_get_internal_cc(track,
                MIDI_CTRL_CC_STEP_LENGTH,
                song_get_step_length(sestate.scene_current, track));
            int divisions = seq_utils_step_len_to_bar_divisions(step_length);
            if(divisions == 0) {
                sestate.bar_divisions[track] = 0;
                sestate.bar_div_remainder[track] = 0;
                sestate.step_size[track] = seq_utils_step_len_to_ticks(step_length);
            }
            else if(divisions != sestate.bar_divisions[track]) {
                // Start a newly selected bar division from a deterministic phase.
                sestate.bar_divisions[track] = divisions;
                sestate.clock_div_count[track] = 0;
                sestate.bar_div_remainder[track] = 0;
                seq_engine_schedule_bar_div_step(track);
            }
        }
        sestate.motion_start[track] = seq_engine_get_effective_motion_start(track);
        sestate.motion_len[track] = seq_engine_get_effective_motion_length(track);
        seq_engine_set_direction(track, seq_engine_get_internal_cc(track,
            MIDI_CTRL_CC_MOTION_DIR,
            song_get_motion_dir(sestate.scene_current, track)));
        sestate.gate_time[track] = seq_engine_get_internal_cc(track,
            MIDI_CTRL_CC_GATE_TIME,
            song_get_gate_time(sestate.scene_current, track));
        sestate.track_type[track] =
            song_get_track_type(track);
        sestate.track_mute[track] = seq_engine_get_internal_cc(track,
            MIDI_CTRL_CC_TRACK_MUTE,
            song_get_mute(sestate.scene_current, track));
        // if we're stopped we need to check if the playback position is
        // outside of the new motion range and correct it if so
        if(!seq_ctrl_get_run_state()) {
            // check the range
            if(!seq_utils_get_wrapped_range(sestate.step_pos[track],
                    sestate.motion_start[track], sestate.motion_len[track],
                    SEQ_NUM_STEPS)) {
                dist_start = (sestate.motion_start[track] - sestate.step_pos[track]) &
                    (SEQ_NUM_STEPS - 1);
                dist_end = (sestate.step_pos[track] - sestate.motion_start[track] +
                    sestate.motion_len[track] + 1) & (SEQ_NUM_STEPS - 1);
                // we moved to before
                if(dist_end > dist_start) {
                    sestate.step_pos[track] = sestate.motion_start[track];
                }
                // we moved to after
                else {
                    sestate.step_pos[track] = (sestate.motion_start[track] +
                        sestate.motion_len[track] - 1) & (SEQ_NUM_STEPS - 1);
                }
                // fire event
                state_change_fire2(SCE_ENG_ACTIVE_STEP, track,
                    sestate.step_pos[track]);
            }
        }
    }
}

// check if the current step pos of a track is the first step
// this handles direction of playback
int seq_engine_is_first_step(int track) {
    // backwards
    if(sestate.dir_reverse[track] &&
            sestate.step_pos[track] == ((sestate.motion_start[track] +
            sestate.motion_len[track] - 1) & (SEQ_NUM_STEPS - 1))) {
        return 1;
    }
    // forwards
    if(!sestate.dir_reverse[track] &&
            sestate.step_pos[track] == sestate.motion_start[track]) {
        return 1;
    }
    return 0;
}

// move to the next step on a track - this handles direction of playback
// returns 1 if the position wrapped around to the start/end
static void seq_engine_set_direction(int track, int reverse) {
    reverse = !!reverse;
    if(sestate.dir_reverse[track] != reverse) {
        sestate.dir_reverse[track] = reverse;
        conditional_advance(&sestate.conditions[track]);
    }
}

int seq_engine_move_to_next_step(int track) {
    int oldpos = sestate.step_pos[track];
    int start = sestate.motion_start[track];
    int length = sestate.motion_len[track];
    int reverse = sestate.dir_reverse[track];
    int in_window = ((oldpos - start) & (SEQ_NUM_STEPS - 1)) < length;
    int boundary = reverse ? oldpos == start :
        oldpos == ((start + length - 1) & (SEQ_NUM_STEPS - 1));
    int wrapped = seq_engine_compute_next_pos(track,
        &sestate.step_pos[track], reverse ? -1 : 1);
    // A full 64-step window wraps naturally in the position bitmask, so
    // compute_next_pos alone cannot detect its completed loops.
    if(in_window && boundary) conditional_advance(&sestate.conditions[track]);
    return wrapped;
}

// compute the position of the next step and return it - handling wrapping
// returns 1 if the position wrapped around to the start/end
int seq_engine_compute_next_pos(int track, int *pos, int change) {
    int newpos;
    if(change == 0) {
        return 0;  // didn't wrap
    }
    // get new pos
    newpos = (*pos + change) & (SEQ_NUM_STEPS - 1);
    // check if we wrapped forward
    if(change > 0 && ((newpos - sestate.motion_start[track]) & (SEQ_NUM_STEPS - 1)) >=
            sestate.motion_len[track]) {
        *pos = sestate.motion_start[track];
        return 1;
    }
    // check if we wrapped backward
    if(change < 0 && ((newpos - sestate.motion_start[track]) & (SEQ_NUM_STEPS - 1)) >=
            sestate.motion_len[track]) {
        *pos = (sestate.motion_start[track] +
            sestate.motion_len[track] - 1) & (SEQ_NUM_STEPS - 1);
        return 1;
    }
    *pos = newpos;
    return 0;  // didn't wrap
}

// chance scenes since we are now synchronized
// returns 1 if the song was stopped by this function
int seq_engine_change_scene_synced(void) {
    int track, mapnum, prog;
    struct midi_msg send_msg;
    // no change
    if(sestate.scene_current == sestate.scene_next) {
        return 0;
    }
    if(sestate.scene_next == -1) {
        sestate.scene_next = sestate.scene_current;
        seq_ctrl_set_run_state(0);  // stop sequencer
        seq_ctrl_reset_pos();
        return 1;  // notify caller that we actually just stopped
    }

    sestate.pitch_reference_valid = 0;
    sestate.scene_current = sestate.scene_next;
    seq_engine_clear_internal_cc();

    // Send scene-specific programs before any notes for the new scene.
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        for(mapnum = 0; mapnum < SEQ_NUM_TRACK_OUTPUTS; mapnum ++) {
            prog = song_get_scene_midi_program(sestate.scene_current,
                track, mapnum);
            if(prog != SONG_MIDI_PROG_NULL &&
                    song_get_midi_port_map(track, mapnum) != SONG_PORT_DISABLE &&
                    song_get_midi_port_map(track, mapnum) != MIDI_PORT_CV_OUT) {
                midi_utils_enc_program_change(&send_msg, 0, 0, prog);
                outproc_deliver_msg(sestate.scene_current, track, &send_msg,
                    mapnum, OUTPROC_OUTPUT_RAW);
            }
        }
    }

    seq_engine_recalc_params();
    seq_engine_reset_all_tracks_pos();

    // fire event
    state_change_fire1(SCE_ENG_CURRENT_SCENE, sestate.scene_current);

    // update engine with new transpose info
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        // update outproc for tonality and transpose
        outproc_pitch_changed(sestate.scene_current, track);
        // update arp settings for new scene
        arp_reset_rhythm(track);
        arp_set_arp_enable(track,
            song_get_arp_enable(sestate.scene_current, track));
        arp_set_type(track,
            song_get_arp_type(sestate.scene_current, track));
        arp_set_speed(track,
            song_get_arp_speed(sestate.scene_current, track));
        arp_set_gate_time(track,
            song_get_arp_gate_time(sestate.scene_current, track));
    }
    return 0;
}

// cancel a pending scene change
void seq_engine_cancel_pending_scene_change(void) {
    sestate.scene_next = sestate.scene_current;
}

// reset the position of all tracks to the scene defaults
void seq_engine_reset_all_tracks_pos(void) {
    int track;
    for(track = 0; track < SEQ_NUM_TRACKS; track ++) {
        seq_engine_track_cancel_pending(track);
        sestate.clock_div_count[track] = 0;
        sestate.bar_div_remainder[track] = 0;
        seq_engine_schedule_bar_div_step(track);
        if(sestate.dir_reverse[track]) {
            sestate.step_pos[track] = (sestate.motion_start[track] +
                sestate.motion_len[track] - 1) & (SEQ_NUM_STEPS - 1);
        }
        else {
            sestate.step_pos[track] = sestate.motion_start[track];
        }
        // fire event
        state_change_fire2(SCE_ENG_ACTIVE_STEP, track, sestate.step_pos[track]);
    }
}

// schedule the next interval for a bar-relative step length
void seq_engine_schedule_bar_div_step(int track) {
    int divisions, remainder;
    if(track < 0 || track >= SEQ_NUM_TRACKS) {
        return;
    }
    divisions = sestate.bar_divisions[track];
    if(divisions == 0) {
        return;
    }
    sestate.step_size[track] = SEQ_ENGINE_BAR_TICKS / divisions;
    remainder = SEQ_ENGINE_BAR_TICKS % divisions;
    sestate.bar_div_remainder[track] += remainder;
    if(sestate.bar_div_remainder[track] >= divisions) {
        sestate.bar_div_remainder[track] -= divisions;
        sestate.step_size[track] ++;
    }
}

// send the current MIDI program on a track
void seq_engine_send_program(int track, int mapnum) {
    int prog;
    struct midi_msg send_msg;
    prog = song_get_midi_program(track, mapnum);
    if(prog != SONG_MIDI_PROG_NULL) {
        midi_utils_enc_program_change(&send_msg, 0, 0, prog);
        outproc_deliver_msg(sestate.scene_current, track, &send_msg,
            mapnum, OUTPROC_OUTPUT_PROCESSED);
    }
}

// send all notes off on a track
void seq_engine_send_all_notes_off(int track) {
    struct midi_msg send_msg;
    midi_utils_enc_control_change(&send_msg, 0, 0,
        MIDI_CONTROLLER_ALL_NOTES_OFF, 0);
    outproc_deliver_msg(sestate.scene_current, track, &send_msg,
        OUTPROC_DELIVER_BOTH, OUTPROC_OUTPUT_RAW);
}

// highlight the step position on the first selected track
void seq_engine_highlight_step_record_pos() {
    gui_grid_clear_overlay();
    gui_grid_set_overlay_color(sestate.record_pos, GUI_OVERLAY_HIGH);
}

// checks if a note is within the supplied key split range
// returns 1 if the note is in range, 0 otherwise
int seq_engine_check_key_split_range(int mode, int note) {
    switch(mode) {
        case SONG_KEY_SPLIT_LEFT:  // left hand
            if(note < SEQ_KEY_SPLIT_NOTE) {
                return 1;
            }
            return 0;
        case SONG_KEY_SPLIT_RIGHT:  // right hand
            if(note >= SEQ_KEY_SPLIT_NOTE) {
                return 1;
            }
            return 0;
        case SONG_KEY_SPLIT_OFF:  // no key split
        default:
            return 1;
    }
}
