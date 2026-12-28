/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef VIRTUAL_CV_H
#define VIRTUAL_CV_H
#include <stdint.h>
#include "config.h"
#include "seq/sysex.h"

// A complete 21-byte SysEx occupies seven USB-MIDI events. The timer is
// the only producer. Publish the ring index once, after the entire frame.
struct virtual_cv_state {
    uint16_t ms;
    uint8_t sequence, gates, active, retry;
};
static inline void virtual_cv_tick(struct virtual_cv_state *s, int enabled,
        unsigned gates, const int cv[4], uint8_t q[][4], volatile uint32_t *write,
        uint32_t read, unsigned mask) {
    if(!enabled) { s->active=0; return; }
    if(!s->active) {
        s->active=1; s->ms=0; s->retry=0;
    }
    uint16_t ms=s->ms++;
    if((ms&3) && gates==s->gates && !s->retry) return;
    s->gates=gates;
    unsigned seq=s->sequence++ & 127;
    unsigned pos=*write;
    // At most one 64-byte packet already waiting; leave ample room for MIDI.
    if(((pos-read)&mask)>16) { s->retry=1; return; }
    s->retry=0;
    uint8_t frame[21]={0xf0,SYSEX_MMA_ID0,SYSEX_MMA_ID1,SYSEX_MMA_ID2,MIDI_DEV_TYPE,
        0x63,1,seq,ms>>14 & 3,(ms>>7)&127,ms&127,gates&15};
    for(int j=0;j<4;j++) {
        frame[12+2*j]=(cv[j]>>7)&31;
        frame[13+2*j]=cv[j]&127;
    }
    frame[20]=0xf7;
    for(int i=0;i<7;i++) {
        uint8_t *p=q[(pos+i)&mask];
        p[0]=i==6 ? 0x27 : 0x24; // cable 2, SysEx end-3 or start/continue
        p[1]=frame[i*3]; p[2]=frame[i*3+1]; p[3]=frame[i*3+2];
    }
    __asm__ volatile ("" ::: "memory");
    *write=(pos+7)&mask;
}
#endif
