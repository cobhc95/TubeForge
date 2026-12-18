#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

namespace tubforge {
// A single deliberate measurement, never an envelope follower. Only the
// audio thread touches the detector and gain ramp. The editor accepts a
// completed measurement only if the same calibration is still requested.
struct InputMatch {
    std::atomic<float> reference{-12}, measured{0}, trim{0};
    std::atomic<bool> enabled{false};
    std::atomic<int> request{0}, ready{0}, progress{0};
    std::atomic<float> reading{0};
    int generation=0; // editor only
    int running=0, samples=0, windows=0, length=12000;
    float peak=0, first=0, second=0, current=1, goal=1, delta=0;
    int left=0, ramp=960;

    void cancel() { request.store(0); }
    void edited() { cancel(); enabled.store(false); } // retain fixed gain while tweaking
    void reset() { edited(); trim.store(0); }
    void apply() {
        const auto db=measured.load();
        trim.store(db < 0 ? std::clamp(.5f*(reference.load()-db),-6.f,0.f) : 0.f);
        enabled.store(true);
    }
    void select(float db, bool stock, float fixed=0) {
        reset();
        reference.store(std::clamp(db,-18.f,-3.f));
        if(stock) apply(); else trim.store(std::clamp(fixed,-18.f,0.f));
    }
    void start() {
        progress.store(0);
        request.store(++generation);
    }
    int finish() {
        auto id=request.load();
        if(!id || ready.load()!=id) return 0;
        const float db=reading.load();
        if(!request.compare_exchange_strong(id,0)) return 0;
        if(db<=-40) return -1;
        if(db>=-.1f) return -2;
        measured.store(db);
        apply();
        return 1;
    }
    void prepare(double rate) {
        length=std::max(1,int(rate/4));
        ramp=std::max(1,int(rate*.025));
        current=goal=std::pow(10.f,trim.load()/20.f);
        left=running=0;
    }
    void block() {
        const auto id=request.load();
        if(id!=running) {
            running=id;
            windows=samples=0;
            peak=first=second=0;
        }
        const float next=std::pow(10.f,trim.load()/20.f);
        if(next!=goal) { goal=next; left=ramp; delta=(goal-current)/ramp; }
    }
    float process(float raw) {
        if(running && windows<20) {
            peak=std::max(peak,std::abs(raw));
            if(++samples==length) {
                second=std::max(second,std::min(first,peak));
                first=std::max(first,peak);
                samples=0; peak=0;
                progress.store(++windows);
                if(windows==20) {
                    // Reject clipping, otherwise ignore a single anomalous hit.
                    reading.store(20.f*std::log10(std::max(1.e-6f,first>=.989f?first:second)));
                    ready.store(running);
                }
            }
        }
        if(left>0) { current+=delta; if(--left==0) current=goal; }
        return raw*current;
    }
};
}
