/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Root out: send the effective key root (scene/song root, Hrm root events
 * included) as a held MIDI note and/or as CV + gate on one CV pair.
 * Device setting; does not change the song format.
 *
 * MIDI: note = octave base + pitch class (base 60 = CARBON's C4 by default),
 *       held until the root changes; new note-on before old note-off.
 *       Root Off or stopped: note off.
 * CV:   "nearest" 1V/oct offset around C: F#..F = -6..+5 semitones, so a
 *       precision adder shifts a C-based quantiser to the nearest key.
 *       Gate high while running with a root; optional 5 ms low retrigger
 *       on each change. Root Off or stopped: gate low (CV stays).
 */
#ifndef ROOT_OUT_H
#define ROOT_OUT_H

#define ROOT_OUT_MODE_OFF 0
#define ROOT_OUT_MODE_MIDI 1
#define ROOT_OUT_MODE_CV 2
#define ROOT_OUT_MODE_BOTH 3
#define ROOT_OUT_MODE_MAX 3
#define ROOT_OUT_RETRIG_MS 5
#define ROOT_OUT_CV_CENTRE 60  // C of the CV scale = 0 V offset

// CV offset in semitones for root 0..11 ("nearest": -6..+5)
static inline int root_out_cv_semis(int root) {
    root = ((root % 12) + 12) % 12;
    return root >= 6 ? root - 12 : root;
}
// MIDI note for root 0..11 in the octave starting at base (clamped 0..127)
static inline int root_out_midi_note(int base, int root) {
    int note = base - (((base % 12) + 12) % 12) + (((root % 12) + 12) % 12);
    return note < 0 ? 0 : note > 127 ? 127 : note;
}

// Pure state machine. Call root_out_update() every millisecond with the
// current active root (-1 = none: stopped, Off or root out disabled).
struct root_out {
    int root;        // last sent root, -1 none
    int retrig;      // ms of retrigger low remaining
};
// Result of one update: what the caller must emit this tick.
struct root_out_action {
    int midi_on, midi_off;  // note to start / stop, -1 none
    int cv_set;             // 1: set CV to cv_semis
    int cv_semis;
    int gate;               // desired gate 0/1
};
static inline struct root_out_action root_out_update(struct root_out *s,
        int root, int base, int retrig_enable) {
    struct root_out_action a = {-1, -1, 0, 0, 0};
    if(root != s->root) {
        if(root >= 0) {
            a.midi_on = root_out_midi_note(base, root);
            a.cv_set = 1; a.cv_semis = root_out_cv_semis(root);
            if(s->root >= 0 && retrig_enable) s->retrig = ROOT_OUT_RETRIG_MS;
        }
        if(s->root >= 0) {
            int old = root_out_midi_note(base, s->root);
            if(old != a.midi_on) a.midi_off = old;
        }
        s->root = root;
    }
    if(s->retrig > 0) s->retrig--;
    a.gate = s->root >= 0 && !s->retrig;
    return a;
}

// ---- firmware side (root_out.c) ----
// Settings (device, config store). port: SONG_PORT_DISABLE or a MIDI track
// output port; channel 0-15; base: octave base note (0,12..120); jack: -1
// off or CV output 0-3 (A-D); retrig 0/1. Invalid values select defaults.
void root_out_set_port(int port);
void root_out_set_channel(int channel);
void root_out_set_base(int base);
void root_out_set_cv_jack(int jack);
void root_out_set_retrig(int retrig);
int root_out_get_port(void);
int root_out_get_channel(void);
int root_out_get_base(void);
int root_out_get_cv_jack(void);
int root_out_get_retrig(void);
// Packed config word (tagged, so unused or erased slots give defaults).
int root_out_pack(void);
void root_out_unpack(int word);
// run every millisecond (RT task)
void root_out_timer_task(void);

#endif
