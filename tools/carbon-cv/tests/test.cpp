// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/receiver.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
using namespace carbon;

Frame frame(unsigned t,unsigned s,unsigned g=0,unsigned a=100) {
    return {s&127,t&65535,g,{a,2500,4095-a,0}};
}
void protocol() {
    uint8_t p[]={240,0,1,114,73,99,1,127,3,127,127,15,31,127,0,0,16,0,0,1,247};
    Frame f;
    assert(decode(p,21,f) && f.seq==127 && f.ms==65535 && f.gates==15);
    assert(f.cv[0]==4095 && !f.cv[1] && f.cv[2]==2048 && f.cv[3]==1);
    assert(!decode(p,20,f) && !decode(p,22,f));
    for(auto& b:p) { b^=128; assert(!decode(p,21,f)); b^=128; }
    for(int i:{8,11,12,14,16,18}) {
        auto b=p[i]; p[i]=i==8?4:i==11?16:32; assert(!decode(p,21,f)); p[i]=b;
    }
    Mapping m;
    assert(m.volts(2048)==0 && m.volts(2479.25f)==1);
    m.mode=Mapping::Pitch120; m.offset=-20; m.calibration=10;
    assert(m.volts(2028)==0 && m.volts(2553)==1);
    m.mode=Mapping::Raw; assert(m.volts(1616.75f)==-1);
    Inbox q; Receiver r;
    q.receive(p,20); assert(q.invalid==1);
    for(int i=0;i<65;++i) q.receive(p,21);
    q.drain(r); assert(q.dropped==1 && !r.stats.received);
    q.receive(p,21); q.drain(r); assert(r.stats.received==1);
    q.receive(p,21); q.invalidate(); q.drain(r); assert(r.stats.received==1);
}
void recovery() {
    Receiver r;
    r.push(frame(65532,127)); r.push(frame(0,0)); r.push(frame(0,0)); r.push(frame(8,2,15));
    assert(r.stats.duplicates==1 && r.stats.missing==1 && r.stats.gaps==1 && !r.stats.restarts);
    for(int i=0;i<1200;++i) r.tick(48000);
    assert(r.tick(48000).gates==15 && r.stats.underruns==1);
    r.push(frame(0,3,0,800)); assert(!r.tick(48000).gates && r.stats.restarts==1);
    r.push(frame(4,4,5,800));
    for(int i=0;i<800;++i) r.tick(48000);
    assert(r.tick(48000).gates==5);
    for(int i=0;i<2500;++i) r.tick(48000);
    auto v=r.tick(48000); assert(!v.gates && !v.playing && v.code[0]==800 && r.stats.timeouts==1);
    r.push(frame(0,0,15)); r.disconnect(); assert(!r.tick(48000).gates);
    r.setLatency(32);
    for(int i=0;i<65;++i) r.push(frame(i,i));
    assert(r.stats.overruns==1);
}
void audio(int rate,bool hold) {
    Receiver r; r.hold=hold;
    unsigned s=125;
    for(int i=0;i<rate/25;++i) {
        double t=i*1000./rate;
        auto ramp=[](double x){ return x<=12 ? 100+100*x : 1300-25*(x-12); };
        // Initial batch, late packet, simultaneous one-ms pulse and reversal.
        for(int x:{0,4,8,9,12,16,20,24,28,32,36}) {
            int arrival=x==4?0:x==8?9:x==12?15:x;
            if(i==(arrival*rate+999)/1000) r.push(frame(65528+x,s++,x==8?15:0,unsigned(ramp(x))));
        }
        auto v=r.tick(rate);
        if(t<10) { assert(!v.gates && !v.playing); continue; }
        double x=t-10;
        assert(v.playing && v.gates==(x>=8 && x<9 ? 15u:0u));
        if(hold) x=x>=9 && x<12?9:4*std::floor(x/4);
        assert(std::abs(v.code[0]-ramp(x))<.001 && v.code[1]==2500);
        assert(std::abs(v.code[2]+v.code[0]-4095)<.001 && v.code[3]==0);
    }
    assert(!r.stats.gaps && !r.stats.underruns && !r.stats.restarts);
}
void drift(double ratio) {
    Receiver r; unsigned n=0;
    for(int i=0;i<48000*20;++i) {
        if(i*ratio>=192*n) { r.push(frame(n*4,n)); ++n; }
        r.tick(48000);
    }
    assert(!r.stats.underruns && !r.stats.overruns && r.stats.connections==1);
}
int main(int argc,char**) {
    if(argc>1) {
        uint8_t p[21]; Frame f;
        while(std::cin.read(reinterpret_cast<char*>(p),21)) {
            if(!decode(p,21,f)) { std::cout<<"-\n"; continue; }
            std::cout<<f.seq<<' '<<f.ms<<' '<<f.gates;
            for(auto v:f.cv) std::cout<<' '<<v;
            std::cout<<'\n';
        }
        return 0;
    }
    protocol(); recovery(); drift(.999); drift(1.001);
    for(int rate:{44100,48000,96000}) { audio(rate,true); audio(rate,false); }
    std::cout<<"Receiver OK\n";
}
