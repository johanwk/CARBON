// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace carbon {
struct Frame {
    unsigned seq, ms, gates;
    unsigned cv[4];
};

inline bool decode(const uint8_t* p, size_t n, Frame& out) {
    static const uint8_t header[] = {0xf0,0,1,0x72,0x49,0x63,1};
    if (!p || n != 21 || std::memcmp(p, header, 7) || p[20] != 0xf7 ||
        p[8] > 3 || p[11] > 15) return false;
    for (int i=7; i<20; ++i) if (p[i] > 127) return false;
    Frame f{p[7], unsigned(p[8]*16384 + p[9]*128 + p[10]), p[11], {}};
    for (int i=0; i<4; ++i) {
        if (p[12+2*i] > 31) return false;
        f.cv[i] = p[12+2*i]*128 + p[13+2*i];
    }
    out = f;
    return true;
}

struct Mapping {
    enum Mode { Pitch, Pitch120, Raw } mode = Pitch;
    int calibration = 0, offset = 0;
    float volts(float code) const {
        if (mode == Raw) return (code-2048.f)/431.25f;
        int step = (mode == Pitch120 ? 690 : 575) + std::max(-100, std::min(100, calibration));
        return (code-2048.f-std::max(-450,std::min(450,offset)))*16.f/(12*step);
    }
};

// Single serialized MIDI producer; audio consumer. Stop producer before
// invalidate() on port switch. Never reset shared cursors from the UI.
class Inbox {
    static_assert(ATOMIC_INT_LOCK_FREE == 2, "Requires lock-free unsigned");
    static constexpr unsigned capacity = 64;
    struct Entry { Frame frame; unsigned epoch; } slots[capacity];
    std::atomic<unsigned> head{0}, tail{0}, epoch{0};
    unsigned seen = 0;
public:
    std::atomic<unsigned> invalid{0}, dropped{0};
    void invalidate() { ++epoch; }
    void receive(const uint8_t* bytes, size_t n) {
        Frame f;
        if (!decode(bytes,n,f)) { ++invalid; return; }
        unsigned h = head.load(std::memory_order_relaxed);
        if (h-tail.load(std::memory_order_acquire) >= capacity) {
            ++dropped;
            invalidate();
            return;
        }
        slots[h%capacity] = {f,epoch.load()};
        head.store(h+1,std::memory_order_release);
    }
    template<class Engine> void drain(Engine& engine) {
        unsigned t = tail.load(std::memory_order_relaxed);
        const unsigned end = head.load(std::memory_order_acquire);
        const unsigned generation = epoch.load();
        if (generation != seen) { engine.disconnect(); seen = generation; }
        if (t == end) return;
        while (t != end) {
            const Entry& e = slots[t++%capacity];
            if (e.epoch == seen) engine.push(e.frame);
        }
        tail.store(t,std::memory_order_release);
    }
};

struct Stats {
    uint64_t received=0, duplicates=0, missing=0, gaps=0, restarts=0,
             overruns=0, underruns=0, connections=0, timeouts=0;
};
struct Signal {
    float code[4]{};
    unsigned gates=0;
    bool playing=false;
};

// Audio owner only. Push decoded packets before ticking each sample.
class Receiver {
    static constexpr unsigned capacity = 64;
    struct Point { Frame f; double time; } points[capacity]{};
    unsigned first=0, count=0, latency=10;
    double play=0, silence=0, window=0, peak=0, speed=1;
    bool starved=false;
    Signal signal;
    const Point& at(unsigned i) const { return points[(first+i)%capacity]; }
public:
    Stats stats;
    bool hold=false;
    void disconnect() {
        first=count=0;
        signal.gates=0;
        signal.playing=starved=false;
        silence=window=peak=0;
        speed=1;
    }
    void setLatency(unsigned ms) {
        ms=std::max(4u,std::min(32u,ms));
        if (ms!=latency) { latency=ms; disconnect(); }
    }
    void push(const Frame& f) {
        ++stats.received;
        double time=0;
        if (count) {
            const Point& last=at(count-1);
            unsigned dt=(f.ms-last.f.ms)&65535, ds=(f.seq-last.f.seq)&127;
            if (!dt && !ds) { ++stats.duplicates; return; }
            // One attempt per ms at most. Reject implausible modular wraps.
            if (!dt || dt>50 || !ds || ds>dt || (ds==1 && dt>4)) {
                ++stats.restarts;
                disconnect();
            } else {
                if (ds>1) { ++stats.gaps; stats.missing+=ds-1; }
                time=last.time+dt;
                if (count==capacity || time-play>latency+32) {
                    ++stats.overruns;
                    disconnect();
                } else if (time<=play) {
                    // No useful lookahead after a long stall. Re-prime.
                    ++stats.restarts;
                    disconnect();
                }
            }
        }
        if (!count) {
            ++stats.connections;
            play=-double(latency);
            time=0;
        }
        points[(first+count++)%capacity]={f,time};
        silence=0;
        peak=std::max(peak,time-play);
    }
    const Signal& tick(double sampleRate) {
        if (!count) return signal;
        const double step=1000./sampleRate;
        if (silence>=50) {
            ++stats.timeouts;
            disconnect();
            return signal;
        }
        silence+=step;
        // Peak lookahead samples the least delayed delivery in each window.
        // Bound correction to 0.2%; never move the playhead backwards.
        window+=step;
        if (window>=500) {
            speed=1+std::max(-.002,std::min(.002,(peak-latency)/2000.));
            peak=window=0;
        }
        const double now=play+1e-7;
        play+=step*speed;
        if (now<0) return signal;
        while (count>1 && at(1).time<=now) { first=(first+1)%capacity; --count; }
        const Point& a=at(0);
        signal.playing=true;
        signal.gates=a.f.gates;
        bool empty=count==1 && now-a.time>step;
        if (empty && !starved) ++stats.underruns;
        starved=empty;
        const Point& b=count>1 ? at(1) : a;
        double fraction=hold || count==1 ? 0 : (now-a.time)/(b.time-a.time);
        for (int i=0;i<4;++i)
            signal.code[i]=float(a.f.cv[i]+fraction*(double(b.f.cv[i])-a.f.cv[i]));
        return signal;
    }
};
} // namespace carbon
