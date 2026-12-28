/*
 * CARBON Sequencer CV/Gate Processor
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
#include "cvproc.h"
#include "seq/glide.h"
#include "seq/voice_leading.h"
#include "midi/midi_clock.h"
#include "config.h"
#include "analog_out.h"
#include "midi/midi_protocol.h"
#include "midi/midi_stream.h"
#include "midi/midi_utils.h"
#include "util/log.h"
#include <inttypes.h>

// state defnes
#define CVPROC_GATE_OFF 0
#define CVPROC_GATE_ON 1

// settings
#define CVPROC_POLY_VOICE_COUNT 4  // max number of polyphonic voices (in AAAA mode)
#define CVPROC_MONO_DEPTH 8  // number of notes to store - must be a power of 2
#define CVPROC_MONO_DEPTH_MASK (CVPROC_MONO_DEPTH - 1)
#define CVPROC_NOTE_MIN (CVPROC_BEND_RANGE_MAX)
#define CVPROC_NOTE_MAX (127 - CVPROC_BEND_RANGE_MAX)

// scale lookup
#define CVPROC_SCALE_NUM_NOTES 128

// state
struct cvproc_state {
    // settings
    int pairs;  // the output pairing arrangement 
    int pair_mode[CVPROC_NUM_PAIRS];  // pair mode (NOTE or CC)
    int cvcal[CVPROC_NUM_OUTPUTS];  // calibration (octave span) for output
    int cvoffset[CVPROC_NUM_OUTPUTS];  // offset for output
    int output_scaling[CVPROC_NUM_OUTPUTS];  // output scaling
    int bend_range;  // pitch bend range
    // common state
    uint8_t damper[CVPROC_NUM_OUTPUTS];  // damper state for each pair
    uint8_t out_offset[CVPROC_NUM_PAIRS];  // the start offset mono / poly group
    int8_t drum_note[CVPROC_NUM_PAIRS];  // DRUM hit holding the gate, -1 none
    // mono state
    int8_t mono_voice_prio[CVPROC_NUM_PAIRS][CVPROC_MONO_DEPTH];  // list of notes in order
    uint8_t mono_voice_pos[CVPROC_NUM_PAIRS];  // list position of last added note
    // poly state
    uint8_t poly_num_voices[CVPROC_NUM_PAIRS];  // number of voices in each group
    int8_t poly_voice_alloc[CVPROC_NUM_PAIRS][CVPROC_POLY_VOICE_COUNT];  // voice alloc
    uint8_t voice_id[4], sustained[4];
    uint32_t voice_order[4], next_order;
    // output state
    int8_t out_note[CVPROC_NUM_OUTPUTS];  // the current note at the output
    int16_t out_bend[CVPROC_NUM_OUTPUTS];  // the current bend value (DAC offset)
    struct {
        int32_t current, start, target; // Q16 DAC codes
        uint16_t elapsed, duration;
        uint8_t curve, valid;
    } ramp[CVPROC_NUM_OUTPUTS];
    int attack_ms, attack_curve;
    // output tuning
    uint16_t cvproc_scale[CVPROC_NUM_OUTPUTS][CVPROC_SCALE_NUM_NOTES];
};
struct cvproc_state cvstate;

// MIDI callback function
void cvproc_midi_tx_loopf(struct midi_msg *msg);
// local functions
void cvproc_mono_handler(int pair, struct midi_msg *msg);
void cvproc_poly_handler(int pair, struct midi_msg *msg);
void cvproc_cc_handler(int pair, struct midi_msg *msg);
void cvproc_reset_state(void);
void cvproc_reset_pair(int pair);
void cvproc_set_note(int out, int note, int gate);
void cvproc_set_velo(int out, int velo, int gate);
void cvproc_set_bend(int out, int bend);
void cvproc_build_scale(int out);
// Root out may reserve one output: song routing never writes it.
static int cvproc_reserved = -1;
static void cvproc_cv(int out, int val) { if(out != cvproc_reserved) analog_out_set_cv(out, val); }
static uint8_t cvproc_gate_state[CVPROC_NUM_OUTPUTS];  // display only
static uint8_t cascade_wait, low_observed, low_ready; // physical jack masks
static void cvproc_gate(int out, int gate) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS || out == cvproc_reserved) return;
    cascade_wait &= ~(1u<<out);
    if(gate) {
        low_observed &= ~(1u<<out);
        low_ready &= ~(1u<<out);
    }
    cvproc_gate_state[out] = !!gate;
    analog_out_set_gate(out, gate);
}

// Only A/B can be polyphonic. owner is track+1. An epoch invalidates
// queued attacks across a reset; releases still use the saved CV identity.
static struct {
    uint8_t owner, next, seen, owned, epoch;
    uint8_t history[4], count, group_id, source, phase;
} rotation[2];
static uint32_t lost_off[SEQ_NUM_TRACKS];
_Static_assert(CV_IDS_PER_TRACK == 32, "one pending-release word per track");
int cvproc_rotate_pending(int id) {
    return id>0 && id<=SEQ_NUM_TRACKS*32 && (lost_off[(id-1)/32] & (1u<<((id-1)%32)));
}
void cvproc_rotate_lost_off(int id) {
    if(id>0 && id<=SEQ_NUM_TRACKS*32) lost_off[(id-1)/32] |= 1u<<((id-1)%32);
}
static void rotation_clear(int pair) {
    if((unsigned)pair>=2) return;
    for(int i=0;i<cvstate.poly_num_voices[pair];i++) {
        if(!(rotation[pair].owned & (1u<<i))) continue;
        int out=cvstate.out_offset[pair]+i;
        cvstate.poly_voice_alloc[pair][i]=-1;
        cvstate.sustained[out]=0;
        cvstate.ramp[out].duration=0;
        cvproc_gate(out,CVPROC_GATE_OFF);
    }
    rotation[pair].count=rotation[pair].group_id=rotation[pair].phase=0;
    rotation[pair].owner=rotation[pair].next=0;
    rotation[pair].seen=rotation[pair].owned=0;
    rotation[pair].epoch=(rotation[pair].epoch+1)&7;
}
void cvproc_rotate_reset(int track, int phrase) {
    for(int p=0;p<2;p++) if(rotation[p].owner==track+1) {
        if(phrase && cvstate.damper[p]) continue;
        rotation_clear(p);
    }
}
int cvproc_rotate_tag(int pair, int track) {
    if((unsigned)pair>=2 || cvstate.pair_mode[pair]!=CVPROC_MODE_NOTE) return 0;
    int n=cvstate.poly_num_voices[pair], base=cvstate.out_offset[pair];
    if(n-(cvproc_reserved>=base && cvproc_reserved<base+n)<2) return 0;
    if(rotation[pair].owner && rotation[pair].owner!=track+1) return 0;
    rotation[pair].owner=track+1;
    return CV_ROTATE_FLAG | (rotation[pair].epoch<<12);
}
static void cascade_release(int pair) {
    rotation[pair].group_id=0;
    for(int i=0;i<cvstate.poly_num_voices[pair];i++) {
        if(!(rotation[pair].owned & (1u<<i))) continue;
        int out=cvstate.out_offset[pair]+i;
        cvstate.poly_voice_alloc[pair][i]=-1;
        cvstate.sustained[out]=cvstate.damper[pair] && cvproc_gate_state[out];
        if(!cvstate.sustained[out]) {
            rotation[pair].owned &= ~(1u<<i);
            cvproc_gate(out,CVPROC_GATE_OFF);
        }
    }
}
static void cascade_attack(int pair,int note,int id) {
    int base=cvstate.out_offset[pair], width=0;
    uint8_t slots[4];
    // Never partially shift or steal a sustained/ordinary voice.
    for(int i=0;i<cvstate.poly_num_voices[pair];i++) {
        if(base+i==cvproc_reserved) continue;
        if(cvstate.poly_voice_alloc[pair][i]>=0 || cvstate.sustained[base+i]) return;
        slots[width++]=i;
    }
    if(width<2) return;
    if(rotation[pair].count<width) rotation[pair].count++;
    for(int i=rotation[pair].count-1;i>0;i--)
        rotation[pair].history[i]=rotation[pair].history[i-1];
    rotation[pair].history[0]=note;
    // One-based attacks: lead always, then /2 on 2, /4 on 3, /8 on 5.
    // Index by usable voice, not physical jack. Only accepted shifts count.
    static const uint8_t accents[8]={1,3,5,3,9,3,5,3};
    unsigned articulate=accents[rotation[pair].phase];
    rotation[pair].phase=(rotation[pair].phase+1)&7;
    rotation[pair].source=note;
    rotation[pair].group_id=id;
    for(int i=0;i<rotation[pair].count;i++) {
        int slot=slots[i], out=base+slot, target=rotation[pair].history[i];
        if(!(rotation[pair].seen & (1u<<slot))) cvstate.ramp[out].valid=0;
        cvstate.poly_voice_alloc[pair][slot]=target;
        cvstate.voice_id[out]=id;
        cvstate.voice_order[out]=cvstate.next_order++;
        rotation[pair].owned |= 1u<<slot;
        rotation[pair].seen |= 1u<<slot;
        // Start pitch immediately; raise the gate after processing releases.
        cascade_wait |= 1u<<out;
        cvproc_set_note(out,target,CVPROC_GATE_ON);
        // Unaccented voices still receive the full attack glide. Cancel only
        // their deferred gate; keep allocation until the shared release.
        if(!(articulate & (1u<<i))) cascade_wait &= ~(1u<<out);
    }
}
static void rotate_attack(int pair, int tag, int note, int id, int cascade) {
    if((unsigned)pair>=2 || !id || rotation[pair].owner!=1+(id-1)/CV_IDS_PER_TRACK ||
            rotation[pair].epoch!=(tag>>12)) return;
    if(cascade) {cascade_attack(pair,note,id);return;}
    int n=cvstate.poly_num_voices[pair];
    for(int i=0;i<n;i++) {
        int slot=(rotation[pair].next+i)%n, out=cvstate.out_offset[pair]+slot;
        if(out==cvproc_reserved || cvstate.poly_voice_alloc[pair][slot]>=0 || cvstate.sustained[out]) continue;
        if(!(rotation[pair].seen & (1u<<slot))) cvstate.ramp[out].valid=0;
        cvstate.poly_voice_alloc[pair][slot]=note;
        cvstate.voice_id[out]=id;
        cvstate.voice_order[out]=cvstate.next_order++;
        cvproc_set_note(out,note,CVPROC_GATE_ON);
        rotation[pair].owned |= 1u<<slot;
        rotation[pair].seen |= 1u<<slot;
        rotation[pair].next=(slot+1)%n;
        return;
    }
}
// init the CV/gate processor
void cvproc_init(void) {
    int i;

    // reset stuff
    for(i = 0; i < CVPROC_NUM_PAIRS; i ++) {
        cvstate.out_note[i] = CVPROC_DEFAULT_NOTE;
        cvstate.out_bend[i] = 0;
        cvproc_set_pair_mode(i, CVPROC_MODE_NOTE);
    }

    // make scale lookup table
    for(i = 0; i < CVPROC_NUM_OUTPUTS; i ++) {
        cvstate.cvcal[i] = 0;
        cvstate.cvoffset[i] = 0;
        cvstate.output_scaling[i] = CVPROC_CV_SCALING_1VOCT;
        cvproc_build_scale(i);
    }
    cvproc_set_pairs(CVPROC_PAIRS_ABCD);  // this causes a state reset
    cvproc_set_bend_range(2);  // default
}

struct cv_attack {
    uint16_t ms;
    uint8_t note, curve, id;
};
struct cv_batch {
    struct cv_attack attack[4];
    int count;
};

static int cvproc_semitone_size(int out) {
    return cvstate.cvcal[out] + (cvstate.output_scaling[out] == CVPROC_CV_SCALING_1P2VOCT ?
        CVPROC_CVCAL_SEMI_SIZE_1P2VOCT : CVPROC_CVCAL_SEMI_SIZE_1VOCT);
}

// Convert a Q16 DAC difference to 1/64 semitones using the calibrated Q4 slope.
static int cvproc_distance(int out, int32_t delta) {
    int divisor = 64 * cvproc_semitone_size(out);
    return (delta + (delta < 0 ? -divisor/2 : divisor/2)) / divisor;
}

static int cvproc_target(int out, int note) {
    int value = cvstate.cvproc_scale[out][note] + cvstate.out_bend[out];
    return value < 0 ? 0 : value > 4095 ? 4095 : value;
}

static void cvproc_flush(int pair, struct cv_batch *batch) {
    int base=cvstate.out_offset[pair], free_count=0, glide=0;
    struct voice_costs costs={0};
    uint8_t slots[4];
    for(int slot=0;slot<cvstate.poly_num_voices[pair];slot++) {
        int out=base+slot;
        if(out==cvproc_reserved || cvstate.poly_voice_alloc[pair][slot]>=0 || cvstate.sustained[out]) continue;
        slots[free_count++]=slot;
        costs.available |= 1u<<slot;
    }
    // No stealing. If oversubscribed, admit the earliest attacks as before.
    int count=batch->count < free_count ? batch->count : free_count;
    batch->count=0;
    for(int i=0;i<count;i++) glide |= batch->attack[i].ms;
    if(glide) {
        for(int j=0;j<free_count;j++) {
            int slot=slots[j], out=base+slot;
            if(!cvstate.ramp[out].valid) continue;
            costs.history |= 1u<<slot;
            int32_t current=cvstate.ramp[out].current;
            costs.position[slot]=cvproc_distance(out,current-(2048+cvstate.cvoffset[out])*65536);
            for(int i=0;i<count;i++) {
                costs.pitch[i]=batch->attack[i].note;
                int32_t target=cvproc_target(out,costs.pitch[i])*65536;
                costs.distance[i][slot]=cvproc_distance(out,target-current);
            }
        }
        voice_lead(&costs,count,slots);
    }
    for(int i=0;i<count;i++) {
        struct cv_attack a=batch->attack[i];
        int slot=slots[i], out=base+slot;
        cvstate.poly_voice_alloc[pair][slot]=a.note;
        cvstate.voice_id[out]=a.id;
        cvstate.voice_order[out]=cvstate.next_order++;
        cvstate.attack_ms=a.ms;
        cvstate.attack_curve=a.curve;
        cvproc_set_note(out,a.note,CVPROC_GATE_ON);
    }
    cvstate.attack_ms=0;
}

// run the timer task
void cvproc_timer_task(void) {
    struct midi_msg msg;
    int pair;
    for(int out = 0; out < CVPROC_NUM_OUTPUTS; out++) {
        if(cvstate.ramp[out].duration) {
            uint32_t u;
            if(++cvstate.ramp[out].elapsed >= cvstate.ramp[out].duration) {
                cvstate.ramp[out].current = cvstate.ramp[out].target;
                cvstate.ramp[out].duration = 0;
            } else {
                u = (uint32_t)cvstate.ramp[out].elapsed * 65536 / cvstate.ramp[out].duration;
                u = glide_curve(u, cvstate.ramp[out].curve);
                cvstate.ramp[out].current = cvstate.ramp[out].start +
                    (int64_t)(cvstate.ramp[out].target - cvstate.ramp[out].start) * u / 65536;
            }
            cvproc_cv(out, cvstate.ramp[out].current >> 16);
        }
    }
    // A jack must be latched low at two consecutive 1 ms samples.
    unsigned low=(~analog_out_latched_gates()) & 15u;
    low_ready=low & low_observed;
    low_observed=low;
    for(int out=0;out<4;out++) if(cvproc_gate_state[out]) low_observed &= ~(1u<<out);
    // CV/gate
    if(midi_stream_data_available(MIDI_PORT_CV_OUT)) {
        // Only groups A and B can be polyphonic. Unrelated groups do not
        // split a chord; a release, bend, pedal or stop on this group does.
        struct cv_batch pending[2]={0};
        while(midi_stream_data_available(MIDI_PORT_CV_OUT)) {
            midi_stream_receive_msg(MIDI_PORT_CV_OUT, &msg);
            pair = msg.status & 0x0f;  // channel is which pair to use
            if(pair >= CVPROC_NUM_PAIRS || !cvstate.poly_num_voices[pair]) continue;
            int tag = (msg.status & 0xf0)==MIDI_NOTE_ON && (msg.len & GLIDE_CV_FLAG) &&
                (msg.data0 & CV_ROTATE_FLAG) ? msg.data0 & 0x7800 : 0;
            if(pair<2 && pending[pair].count && (tag || (msg.status & 0xf0)!=MIDI_NOTE_ON))
                cvproc_flush(pair,&pending[pair]);
            if(msg.len == 0 && (msg.status & 0xf0) == 0x60) {
                for(int n = 0; n < cvstate.poly_num_voices[pair]; n++)
                    cvstate.ramp[cvstate.out_offset[pair] + n].duration = 0;
                continue;
            }
            cvstate.attack_ms = 0; cvstate.attack_curve = 64;
            // A private CV attack occupies ONE queue entry: note and settings
            // cannot separate on queue overflow. External MIDI never uses this.
            if((msg.status & 0xf0) == MIDI_NOTE_ON && (msg.len & GLIDE_CV_FLAG)) {
                int duration = ((uint16_t)msg.data0 >> 7) & 15;
                float tempo = midi_clock_get_tempo();
                if(!(tempo >= 30.0f && tempo <= 300.0f)) tempo = 120.0f;
                cvstate.attack_ms = (int)(glide_ticks(duration) * 625.0f / tempo + 0.5f);
                cvstate.attack_curve = msg.len & 127;
                msg.data0 &= 127;
                msg.len = 3;
            }
            if(tag) {
                rotate_attack(pair,tag,msg.data0,msg.cv_id,msg.data1 & CV_CASCADE_FLAG);
                cvstate.attack_ms=0;
                continue;
            }
            // DRUM hit (ABCD only): velocity CV + gate on the mapped pair,
            // whatever its SYS mode. Release: any Note Off on that pair.
            if(cvstate.pairs == CVPROC_PAIRS_ABCD &&
                    (msg.status & 0xf0) == MIDI_NOTE_ON && msg.len == DRUM_CV_LEN) {
                cvstate.drum_note[pair] = msg.data0 & 127;
                cvproc_set_velo(cvstate.out_offset[pair], msg.data1 > 126 ? 126 : msg.data1,
                    CVPROC_GATE_ON);
                continue;
            }
            // Only the matching release ends a drum gate; other Note Offs on
            // the pair (e.g. a VOICE track sharing it) take the normal path.
            if(cvstate.pairs == CVPROC_PAIRS_ABCD && cvstate.drum_note[pair] >= 0 &&
                    (msg.status & 0xf0) == MIDI_NOTE_OFF &&
                    (msg.data0 & 127) == cvstate.drum_note[pair]) {
                cvstate.drum_note[pair] = -1;
                cvproc_gate(cvstate.out_offset[pair], CVPROC_GATE_OFF);
                continue;
            }
            if(cvstate.pair_mode[pair] != CVPROC_MODE_NOTE) cvstate.attack_ms=0;
            if(pair<2 && cvstate.poly_num_voices[pair]>1 && cvstate.pair_mode[pair]==CVPROC_MODE_NOTE &&
                    (msg.status & 0xf0)==MIDI_NOTE_ON) {
                struct cv_batch *batch=&pending[pair];
                if(batch->count<cvstate.poly_num_voices[pair] && msg.data0>=0 && msg.data0<128)
                    batch->attack[batch->count++]=(struct cv_attack){cvstate.attack_ms,
                        msg.data0,cvstate.attack_curve,msg.cv_id};
                continue;
            }
            if(cvstate.pair_mode[pair]>=0) cvproc_cc_handler(pair,&msg);
            else if(cvstate.poly_num_voices[pair]==1) cvproc_mono_handler(pair,&msg);
            else cvproc_poly_handler(pair,&msg);
        }
        for(pair=0;pair<2;pair++) if(pending[pair].count) cvproc_flush(pair,&pending[pair]);
    }
    // An overflowed release follows the drained FIFO. Its id was withheld
    // from reuse, so it cannot close a newer attack of the same pitch.
    for(int t=0;t<SEQ_NUM_TRACKS;t++) if(lost_off[t]) {
        for(pair=0;pair<2;pair++) if(cvproc_rotate_pending(rotation[pair].group_id))
            cascade_release(pair);
        for(pair=0;pair<2;pair++) for(int i=0;i<cvstate.poly_num_voices[pair];i++) {
            int out=cvstate.out_offset[pair]+i, id=cvstate.voice_id[out];
            if(!(rotation[pair].owned & (1u<<i)) || cvstate.poly_voice_alloc[pair][i]<0 ||
                    !cvproc_rotate_pending(id)) continue;
            cvstate.poly_voice_alloc[pair][i]=-1;
            cvstate.sustained[out]=cvstate.damper[pair];
            if(!cvstate.sustained[out]) {
                rotation[pair].owned &= ~(1u<<i);
                cvproc_gate(out,CVPROC_GATE_OFF);
            }
        }
        lost_off[t]=0;
    }
    for(int p=0;p<2;p++) if(rotation[p].group_id) {
        unsigned mask=cascade_wait & (rotation[p].owned<<cvstate.out_offset[p]);
        if(mask && (low_ready & mask)==mask)
            for(int out=0;out<4;out++) if(mask & (1u<<out)) cvproc_gate(out,CVPROC_GATE_ON);
    }
}

// set the CV/gate processor pairing mode
void cvproc_set_pairs(int pairs) {
    if(pairs < 0 || pairs >= CVPROC_NUM_PAIRS) {
        log_error("csp - pairs invalid: %d", pairs);
        return;
    }
    static const uint8_t widths[4][4] = {
        [CVPROC_PAIRS_ABCD]={1,1,1,1}, [CVPROC_PAIRS_AABC]={2,1,1,0},
        [CVPROC_PAIRS_AABB]={2,2,0,0}, [CVPROC_PAIRS_AAAA]={4,0,0,0}
    };
    cvstate.pairs = pairs;
    int base=0;
    for(int i=0;i<CVPROC_NUM_PAIRS;i++) {
        cvstate.poly_num_voices[i]=widths[pairs][i];
        cvstate.out_offset[i]=base;
        base+=widths[pairs][i];
    }
    // turn off all outputs and clear state
    cvproc_reset_state();
}

// set the CV/gate pair mode - pair 0-3 = A-D
void cvproc_set_pair_mode(int pair, int mode) {
    if(pair < 0 || pair >= CVPROC_NUM_PAIRS) {
        log_error("cspm - pair invalid: %d", pair);
        return;
    }
    if(mode < CVPROC_MODE_VELO || mode > CVPROC_MODE_MAX) {
        log_error("cspm - mode invalid: %d", mode);
        return;
    }
    cvstate.pair_mode[pair] = mode;
    cvproc_reset_pair(pair);
}

// set the CV bend range for pitch bend
void cvproc_set_bend_range(int range) {
    if(range < CVPROC_BEND_RANGE_MIN || range > CVPROC_BEND_RANGE_MAX) {
        log_error("csbr - range invalid: %d", range);
        return;
    }
    cvstate.bend_range = range;
}

// set the CV output scaling for an output (0-3 = A-D)
void cvproc_set_output_scaling(int out, int mode) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS) {
        log_error("csos - out invalid: %d", out);
        return;
    }
    if(mode < 0 || mode > CVPROC_CV_SCALING_MAX) {
        log_error("csos - mode invalid: %d", mode);
        return;
    }
    cvstate.output_scaling[out] = mode;
    cvproc_build_scale(out);
}

// set the scale of an output
void cvproc_set_cvcal(int out, int scale) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS) {
        log_error("cscc - out invalid: %d", out);
        return;
    }
    if(scale < CVPROC_CVCAL_MIN || scale > CVPROC_CVCAL_MAX) {
        log_error("cscc - scale invalid: %d", scale);
        return;
    }
    cvstate.cvcal[out] = scale;
    cvproc_build_scale(out);    
}
    
// set the offset for an output
void cvproc_set_cvoffset(int out, int offset) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS) {
        log_error("csco - out invalid: %d", out);
        return;
    }
    if(offset < CVPROC_CVOFFSET_MIN || offset > CVPROC_CVOFFSET_MAX) {
        log_error("csco - offset invalid: %d", offset);
        return;
    }
    cvstate.cvoffset[out] = offset;
    cvproc_build_scale(out);    
}

//
// local functions
//
// handle mono event
void cvproc_mono_handler(int pair, struct midi_msg *msg) {
    int i, held;
    if(pair < 0 || pair >= CVPROC_NUM_PAIRS) {
        log_error("cmh - pair invalid: %d", pair);
        return;
    }    
    switch(msg->status & 0xf0) {
        case MIDI_NOTE_OFF:
            // check note range
            if(msg->data0 < CVPROC_NOTE_MIN || msg->data0 > CVPROC_NOTE_MAX) {
                return;
            }
            // clear the note from the list if it's already there
            for(i = 0; i < CVPROC_MONO_DEPTH; i ++) {
                if(cvstate.mono_voice_prio[pair][i] == msg->data0) {
                    cvstate.mono_voice_prio[pair][i] = -1;
                }
            }
            // our current note is still active
            if(cvstate.mono_voice_prio[pair][cvstate.mono_voice_pos[pair]] != -1) {
                return;
            }
            // find a new note in the history
            i = (cvstate.mono_voice_pos[pair] - 1) & CVPROC_MONO_DEPTH_MASK;
            while(i != cvstate.mono_voice_pos[pair]) {
                // we found another note
                if(cvstate.mono_voice_prio[pair][i] != -1) {
                    // note
                    if(cvstate.pair_mode[pair] == CVPROC_MODE_NOTE) {
                        cvproc_set_note(cvstate.out_offset[pair], 
                            cvstate.mono_voice_prio[pair][i], CVPROC_GATE_ON); 
                    }
                    // do not change velo when releasing held notes
                    cvstate.mono_voice_pos[pair] = i;
                    return;
                }
                i = (i - 1) & CVPROC_MONO_DEPTH_MASK;
            }
            // damper not held - kill notes
            if(cvstate.damper[pair] == 0) {
                // note
                if(cvstate.pair_mode[pair] == CVPROC_MODE_NOTE) {            
                    cvproc_set_note(cvstate.out_offset[pair], 
                        msg->data0, CVPROC_GATE_OFF);
                }
                // velo
                else if(cvstate.pair_mode[pair] == CVPROC_MODE_VELO) {
                    cvproc_set_velo(cvstate.out_offset[pair], msg->data1, 
                        CVPROC_GATE_OFF);
                }
            }
            break;
        case MIDI_NOTE_ON:
            // check note range
            if(msg->data0 < CVPROC_NOTE_MIN || msg->data0 > CVPROC_NOTE_MAX) {
                return;
            }
            // clear the note from the list if it's already there
            held = 0;
            for(i = 0; i < CVPROC_MONO_DEPTH; i ++) {
                // clear existing instance of the same note
                if(cvstate.mono_voice_prio[pair][i] == msg->data0) {
                    cvstate.mono_voice_prio[pair][i] = -1;
                }
                // check if there is a note here
                if(cvstate.mono_voice_prio[pair][i] != -1) {
                    held = 1;
                }
            }
            // XXX handle retrig
            cvstate.mono_voice_pos[pair] = (cvstate.mono_voice_pos[pair] + 1) &
                CVPROC_MONO_DEPTH_MASK;
            cvstate.mono_voice_prio[pair][cvstate.mono_voice_pos[pair]] = msg->data0;
            // note
            if(cvstate.pair_mode[pair] == CVPROC_MODE_NOTE) {        
                cvproc_set_note(cvstate.out_offset[pair], msg->data0, CVPROC_GATE_ON);
            }
            // velo - only update if it's the first note
            else if(cvstate.pair_mode[pair] == CVPROC_MODE_VELO && !held) {
                cvproc_set_velo(cvstate.out_offset[pair], msg->data1, 
                    CVPROC_GATE_ON);            
            }
            break;
        case MIDI_CONTROL_CHANGE:
            // damper pedal
            if(msg->data0 == MIDI_CONTROLLER_DAMPER) {
                // down
                if(msg->data1 == 0x7f) {
                    cvstate.damper[pair] = 1;
                }
                // up
                else if(msg->data1 == 0) {
                    cvstate.damper[pair] = 0;
                    // search for note held down
                    for(i = 0; i < CVPROC_MONO_DEPTH; i ++) {
                        if(cvstate.mono_voice_prio[pair][i] != -1) {
                            return;
                        }
                    }
                    // kill output
                    // note
                    if(cvstate.pair_mode[pair] == CVPROC_MODE_NOTE) {        
                        cvproc_set_note(cvstate.out_offset[pair], 
                            cvstate.out_note[pair], CVPROC_GATE_OFF);
                    }
                    // velo
                    else if(cvstate.pair_mode[pair] == CVPROC_MODE_VELO) {
                        cvproc_set_velo(cvstate.out_offset[pair], msg->data1, 
                            CVPROC_GATE_OFF);
                    }
                }
            }
            break;
        case MIDI_PITCH_BEND:
            cvproc_set_bend(cvstate.out_offset[pair], 
                ((msg->data1 << 7) | msg->data0) - 8192);
            break;
    }
}

// handle poly event
void cvproc_poly_handler(int pair, struct midi_msg *msg) {
    int i, slot, temp;
    if(pair < 0 || pair >= CVPROC_NUM_PAIRS) {
        log_error("cph - pair invalid: %d", pair);
        return;
    }
    if(cvstate.poly_num_voices[pair] == 0) {
        log_warn("cph - 0 voices for chan: %d", pair);
        return;
    }

    switch(msg->status & 0xf0) {
        case MIDI_NOTE_OFF:
            // One source release closes the whole shift, not just its head.
            if(pair<2 && rotation[pair].group_id && rotation[pair].group_id==msg->cv_id &&
                    rotation[pair].source==msg->data0) {
                cascade_release(pair);
                break;
            }
            // Tagged attacks have exact ownership. Untagged MIDI uses FIFO.
            slot=-1;
            for(i=0;i<cvstate.poly_num_voices[pair];i++) {
                int out=cvstate.out_offset[pair]+i;
                if(cvstate.poly_voice_alloc[pair][i]!=msg->data0 || cvstate.voice_id[out]!=msg->cv_id) continue;
                if(slot<0 || (int32_t)(cvstate.voice_order[out]-cvstate.voice_order[cvstate.out_offset[pair]+slot])<0)
                    slot=i;
            }
            if(slot>=0) {
                int out=cvstate.out_offset[pair]+slot;
                cvstate.poly_voice_alloc[pair][slot]=-1;
                cvstate.sustained[out]=cvstate.damper[pair];
                if(!cvstate.sustained[out]) {
                    if(pair<2) rotation[pair].owned &= ~(1u<<slot);
                    cvproc_gate(out,CVPROC_GATE_OFF);
                }
            }
            break;
        case MIDI_NOTE_ON:
            // Pitch attacks were batched in cvproc_timer_task. Velocity is first-free.
            for(i=0;i<cvstate.poly_num_voices[pair];i++) {
                int out=cvstate.out_offset[pair]+i;
                if(cvstate.poly_voice_alloc[pair][i]>=0 || cvstate.sustained[out] || out==cvproc_reserved) continue;
                cvstate.poly_voice_alloc[pair][i]=msg->data0;
                cvstate.voice_id[out]=msg->cv_id;
                cvstate.voice_order[out]=cvstate.next_order++;
                cvproc_set_velo(out,msg->data1,CVPROC_GATE_ON);
                break;
            }
            break;
        case MIDI_CONTROL_CHANGE:
            // damper pedal
            if(msg->data0 == MIDI_CONTROLLER_DAMPER) {
                cvstate.damper[pair]=msg->data1>=64;
                if(!cvstate.damper[pair]) {
                    for(i=0;i<cvstate.poly_num_voices[pair];i++) {
                        int out=cvstate.out_offset[pair]+i;
                        if(!cvstate.sustained[out]) continue;
                        if(pair<2) rotation[pair].owned &= ~(1u<<i);
                        cvstate.sustained[out]=0;
                        cvproc_gate(out,CVPROC_GATE_OFF);
                    }
                }
            }
            break;
        case MIDI_PITCH_BEND:
            temp = ((msg->data1 << 7) | msg->data0) - 8192;
            for(i = 0; i < cvstate.poly_num_voices[pair]; i ++) {
                cvproc_set_bend(cvstate.out_offset[pair] + i, temp);
            }
            break;
    }
}

// handle CC
void cvproc_cc_handler(int pair, struct midi_msg *msg) {
    int cc, out;
    if(pair < 0 || pair >= CVPROC_NUM_PAIRS) {
        log_error("cch - pair invalid: %d", pair);
        return;
    }
    // use poly num voices to figure out how many channels are on this pair
    if(cvstate.poly_num_voices[pair] == 0) {
        log_warn("cch - 0 voices for chan: %d", pair);
        return;
    }
    // ignore all but CC
    if((msg->status & 0xf0) != MIDI_CONTROL_CHANGE) {
        return;
    }
    // get out if the controller is out of range for us
    cc = msg->data0;
    if(cc < cvstate.pair_mode[pair] || cc >= (cvstate.pair_mode[pair] +
            cvstate.poly_num_voices[pair])) {
        return;
    }
    out = (cc - cvstate.pair_mode[pair]) + cvstate.out_offset[pair];
    cvproc_cv(out, (msg->data1 << 5));
    // control gate based on CC level threshold
    if(msg->data1 & 0x40) {
        cvproc_gate(out, 1);
    }
    else {
        cvproc_gate(out, 0);    
    }
}

// turn off all notes and reset state
void cvproc_reset_state(void) {
    int i, j;
    for(i=0;i<2;i++) rotation_clear(i);
    cvstate.attack_ms = 0;
    for(i = 0; i < CVPROC_NUM_PAIRS; i++) cvstate.drum_note[i] = -1;
    for(i = 0; i < CVPROC_NUM_OUTPUTS; i++) {
        cvstate.ramp[i].duration = 0;
        cvstate.ramp[i].valid = 0;
    }
    // turn off / reset outputs
    for(i = 0; i < CVPROC_NUM_OUTPUTS; i ++) {
        cvproc_set_note(i, CVPROC_DEFAULT_NOTE, CVPROC_GATE_OFF);
        cvproc_set_bend(i, 0);
    }
    
    // No previous musical pitch after reset: first attack must snap.
    for(i = 0; i < CVPROC_NUM_OUTPUTS; i++) {
        cvstate.ramp[i].valid = 0;
        cvstate.sustained[i] = 0;
    }
    // clear mono state
    for(i = 0; i < CVPROC_NUM_PAIRS; i ++) {
        for(j = 0; j < CVPROC_MONO_DEPTH; j ++) {
            cvstate.mono_voice_prio[i][j] = -1;
        }
        cvstate.mono_voice_pos[i] = 0;
    }

    // clear poly state
    for(i = 0; i < CVPROC_NUM_PAIRS; i ++) {
        for(j = 0; j < CVPROC_POLY_VOICE_COUNT; j ++) {
            cvstate.poly_voice_alloc[i][j] = -1;
        }
    }
    
    // clear other state
    for(i = 0; i < CVPROC_NUM_PAIRS; i ++) {
        cvstate.damper[i] = 0;
    }    
}

// reset a specific pair
void cvproc_reset_pair(int pair) {
    int i;
    rotation_clear(pair);
    cvstate.attack_ms = 0;
    cvstate.damper[pair]=0;
    cvstate.drum_note[pair]=-1;
    cvstate.mono_voice_pos[pair]=0;
    for(i=0;i<CVPROC_MONO_DEPTH;i++) cvstate.mono_voice_prio[pair][i]=-1;
    for(i=0;i<cvstate.poly_num_voices[pair];i++) {
        int out=cvstate.out_offset[pair]+i;
        cvstate.poly_voice_alloc[pair][i]=-1;
        cvstate.sustained[out]=0;
        cvstate.ramp[out].duration=0;
        cvstate.out_bend[out]=0;
        cvproc_set_note(out,CVPROC_DEFAULT_NOTE,CVPROC_GATE_OFF);
        cvstate.ramp[out].valid=0;
    }
}

// set a note on an output
void cvproc_set_note(int out, int note, int gate) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS) {
        log_error("csn - out invalid: %d", out);
        return;
    }
    if(note < 0 || note >= CVPROC_SCALE_NUM_NOTES) {
        log_error("csn - note invalid: %d", note);
        return;
    }
    // Releases must not snap an unfinished glide back to the note target.
    if(gate == CVPROC_GATE_ON || !cvstate.ramp[out].duration) {
        cvstate.ramp[out].target = cvproc_target(out,note) * 65536;
        cvstate.ramp[out].start = cvstate.ramp[out].current;
        cvstate.ramp[out].elapsed = 0;
        cvstate.ramp[out].curve = cvstate.attack_curve;
        cvstate.ramp[out].duration = cvstate.ramp[out].valid ? cvstate.attack_ms : 0;
        if(!cvstate.ramp[out].duration) cvstate.ramp[out].current = cvstate.ramp[out].target;
        cvstate.ramp[out].valid = 1;
        cvproc_cv(out, cvstate.ramp[out].current >> 16);
    }
    if(!gate || !(cascade_wait & (1u<<out))) cvproc_gate(out, gate);
    cvstate.out_note[out] = note;
}

// set a velo on an output
void cvproc_set_velo(int out, int velo, int gate) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS) {
        log_error("csv - out invalid: %d", out);
        return;
    }
    if(velo < 0 || velo >= 0x7f) {
        log_error("csv - velo invalid: %d", velo);
        return;
    }
    // only update velo for note on
    if(gate == CVPROC_GATE_ON) {
        cvproc_cv(out, velo << 5);  // convert to 12 bit
    }
    cvproc_gate(out, gate);
}

// set a bend on an output
void cvproc_set_bend(int out, int bend) {
    int note;
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS) {
        log_error("csb - chan invalid: %d", out);
        return;
    }
    if(bend < -8192 || bend > 8191) {
        log_error("csb - bend invalid: %d", bend);
        return;
    }
    
    // Bound the lookup even for poly notes near the MIDI endpoints.
    note = cvstate.out_note[out];
    if(note < cvstate.bend_range || note + cvstate.bend_range >= CVPROC_SCALE_NUM_NOTES) return;
    // bend up
    if(bend >= 0) {
        note = cvstate.out_note[out];
        cvstate.out_bend[out] = ((cvstate.cvproc_scale[out][note + cvstate.bend_range] - 
                cvstate.cvproc_scale[out][note]) * bend) >> 13;
    }
    // bend down
    else {
        note = cvstate.out_note[out];
        cvstate.out_bend[out] = ((cvstate.cvproc_scale[out][note] - 
                cvstate.cvproc_scale[out][note - cvstate.bend_range]) * bend) >> 13;    
    }
    {
        int target = cvstate.cvproc_scale[out][note] + cvstate.out_bend[out];
        if(target < 0) target = 0;
        if(target > 4095) target = 4095;
        cvstate.ramp[out].start = cvstate.ramp[out].current;
        cvstate.ramp[out].target = target * 65536;
        if(cvstate.ramp[out].duration) {
            cvstate.ramp[out].duration -= cvstate.ramp[out].elapsed;
            cvstate.ramp[out].elapsed = 0;
        } else cvstate.ramp[out].current = cvstate.ramp[out].target;
        cvproc_cv(out, cvstate.ramp[out].current >> 16);
    }
}

// build the scale for an output based on scaling and cvcal
void cvproc_build_scale(int out) {
    int i, temp;
    int step_size;
    int val;  // temp value (value is 16x greater for better resolution)

    step_size = cvproc_semitone_size(out);
    
    // go from middle C up
    val = 0x800 << 4;
    for(i = 60; i < CVPROC_SCALE_NUM_NOTES; i ++) {
        temp = (val >> 4) + cvstate.cvoffset[out];
        // hit endpoint
        if(temp > 0xfff) {
            cvstate.cvproc_scale[out][i] = 0xfff;  // clamp
        }
        else {
            cvstate.cvproc_scale[out][i] = temp;
        }
        val += step_size;
    }
    
    // go from B below middle C down
    val = 0x800 << 4;
    val -= step_size;
    for(i = 59; i >= 0; i --) {
        temp = (val >> 4) + cvstate.cvoffset[out];
        if(temp < 0) {
            cvstate.cvproc_scale[out][i] = 0;  // clamp
        }
        else {
            cvstate.cvproc_scale[out][i] = temp;
        }
        val -= step_size;
    }
}


static int cvproc_pair_of(int out);
void cvproc_set_reserved_out(int out) {
    int old = cvproc_reserved;
    if(old!=out) {
        if(old>=0) rotation_clear(cvproc_pair_of(old));
        if((unsigned)out<CVPROC_NUM_OUTPUTS) rotation_clear(cvproc_pair_of(out));
    }
    cvproc_reserved = out >= 0 && out < CVPROC_NUM_OUTPUTS ? out : -1;
    if(old >= 0 && old != cvproc_reserved) {
        analog_out_set_gate(old, CVPROC_GATE_OFF);
        cvproc_gate_state[old] = 0;
    }
    if(cvproc_reserved >= 0) {
        int pair=cvproc_pair_of(cvproc_reserved);
        cvstate.poly_voice_alloc[pair][cvproc_reserved-cvstate.out_offset[pair]]=-1;
        cvstate.sustained[cvproc_reserved]=0;
        cvstate.ramp[cvproc_reserved].duration = 0;
        cvstate.ramp[cvproc_reserved].valid = 0;
        analog_out_set_gate(cvproc_reserved, CVPROC_GATE_OFF);
    }
}

void cvproc_root_out(int out, int set, int semis, int gate) {
    if(out < 0 || out != cvproc_reserved) return;
    if(set) {
        int note = CVPROC_DEFAULT_NOTE + semis;
        if(note < 0) note = 0;
        if(note >= CVPROC_SCALE_NUM_NOTES) note = CVPROC_SCALE_NUM_NOTES - 1;
        analog_out_set_cv(out, cvstate.cvproc_scale[out][note]);
    }
    analog_out_set_gate(out, gate ? CVPROC_GATE_ON : CVPROC_GATE_OFF);
}

// The pair (mode setting) that drives an output.
static int cvproc_pair_of(int out) {
    switch(cvstate.pairs) {
        case CVPROC_PAIRS_AABC: return out < 2 ? 0 : out - 1;
        case CVPROC_PAIRS_AABB: return out >> 1;
        case CVPROC_PAIRS_AAAA: return 0;
        default: return out;
    }
}
// Display only (chord dial): pitch and gate of an output. Returns 0 when the
// output carries no pitch (reserved by Root out, CC/velocity mode, DRUM hit).
int cvproc_get_out(int out, int *pair_out, int *note, int *gate) {
    if(out < 0 || out >= CVPROC_NUM_OUTPUTS || out == cvproc_reserved) return 0;
    int pair = cvproc_pair_of(out);
    if(cvstate.pair_mode[pair] != CVPROC_MODE_NOTE || cvstate.drum_note[pair] >= 0) return 0;
    *pair_out = pair;
    *note = cvstate.out_note[out];
    *gate = cvproc_gate_state[out];
    return 1;
}
