/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Root out: effective key root as a held MIDI note and/or CV + gate.
 * See root_out.h. */
#include "root_out.h"
#include "seq_ctrl.h"
#include "seq_engine.h"
#include "song.h"
#include "../config.h"
#include "../cvproc.h"
#include "../midi/midi_stream.h"
#include "../midi/midi_utils.h"
#include <inttypes.h>

#define ROOT_OUT_DEFAULT_CHANNEL 14  // MIDI channel 15
#define ROOT_OUT_DEFAULT_BASE 60     // CARBON's C4
#define ROOT_OUT_VELOCITY 100

static struct root_out ro = {-1, 0};
static int ro_port = SONG_PORT_DISABLE, ro_channel = ROOT_OUT_DEFAULT_CHANNEL;
static int ro_base = ROOT_OUT_DEFAULT_BASE, ro_jack = -1, ro_retrig = 0;

static int root_out_port_valid(int port) {
    return port == MIDI_PORT_DIN1_OUT || port == MIDI_PORT_DIN2_OUT ||
        port == MIDI_PORT_USB_HOST_OUT || port == MIDI_PORT_USB_DEV_OUT1;
}
static void root_out_send(int on, int note) {
    struct midi_msg msg;
    if(on) midi_utils_enc_note_on(&msg, ro_port, ro_channel, note, ROOT_OUT_VELOCITY);
    else midi_utils_enc_note_off(&msg, ro_port, ro_channel, note, 0);
    midi_stream_send_msg(&msg);
}
// End the current output with the OLD settings; the next tick resends.
static void root_out_release(void) {
    if(ro.root >= 0 && root_out_port_valid(ro_port))
        root_out_send(0, root_out_midi_note(ro_base, ro.root));
    if(ro_jack >= 0) cvproc_root_out(ro_jack, 0, 0, 0);
    ro.root = -1; ro.retrig = 0;
}

void root_out_set_port(int port) {
    root_out_release();
    ro_port = root_out_port_valid(port) ? port : SONG_PORT_DISABLE;
}
void root_out_set_channel(int channel) {
    root_out_release();
    ro_channel = channel >= 0 && channel <= 15 ? channel : ROOT_OUT_DEFAULT_CHANNEL;
}
void root_out_set_base(int base) {
    root_out_release();
    ro_base = base >= 0 && base <= 120 && base % 12 == 0 ? base : ROOT_OUT_DEFAULT_BASE;
}
void root_out_set_cv_jack(int jack) {
    root_out_release();
    ro_jack = jack >= 0 && jack < CVPROC_NUM_OUTPUTS ? jack : -1;
    cvproc_set_reserved_out(ro_jack);
}
void root_out_set_retrig(int retrig) { ro_retrig = retrig == 1; }
int root_out_get_port(void) { return ro_port; }
int root_out_get_channel(void) { return ro_channel; }
int root_out_get_base(void) { return ro_base; }
int root_out_get_cv_jack(void) { return ro_jack; }
int root_out_get_retrig(void) { return ro_retrig; }

void root_out_timer_task(void) {
    int root = -1, midi = root_out_port_valid(ro_port);
    if(!midi && ro_jack < 0) return;
    // effective root: scene/song root including Hrm root; only while running
    if(seq_ctrl_get_run_state()) {
        root = seq_engine_get_effective_root(seq_engine_get_current_scene());
        if(root < 0 || root > 11) root = -1;
    }
    struct root_out_action a = root_out_update(&ro, root, ro_base, ro_retrig);
    if(midi) {
        if(a.midi_on >= 0) root_out_send(1, a.midi_on);   // new note first
        if(a.midi_off >= 0) root_out_send(0, a.midi_off);
    }
    // CV every tick: a song load may change the jack's scaling/cal/offset.
    if(ro_jack >= 0) cvproc_root_out(ro_jack, ro.root >= 0,
        ro.root >= 0 ? root_out_cv_semis(ro.root) : 0, a.gate);
}

#define ROOT_OUT_TAG 0x52  // 'R'
int root_out_pack(void) {
    return (ROOT_OUT_TAG << 24) | ((ro_port + 1) << 20) | (ro_channel << 16) |
        (ro_base << 8) | ((ro_jack + 1) << 4) | ro_retrig;
}
void root_out_unpack(int word) {
    uint32_t w = (uint32_t)word;
    if((w >> 24) != ROOT_OUT_TAG) w = 0;  // defaults: everything off
    root_out_set_port(w ? (int)((w >> 20) & 15) - 1 : SONG_PORT_DISABLE);
    root_out_set_channel(w ? (int)((w >> 16) & 15) : -1);
    root_out_set_base(w ? (int)((w >> 8) & 255) : -1);
    root_out_set_cv_jack(w ? (int)((w >> 4) & 15) - 1 : -1);
    root_out_set_retrig(w ? (int)(w & 1) : 0);
}
