#pragma once
#include "TubeAmpEngine.h"

namespace tubforge
{
// Matches Tools/rig_bank.py. Frequency coefficients are updated once per block.
struct DriveStage
{
    int type = 0;
    float hp = 0, lp = 0, bass = 0, high = 0, gain = 1, trim = 1;
    void set(double sr, int model, float drive, float tone, float level)
    {
        if (model != type) bass = high = 0;
        type = std::clamp(model, 0, 4);
        constexpr float cut[] { 0, 65, 480, 160, 80 };
        hp = float(std::exp(-2*kPi*cut[type]/sr));
        lp = float(std::exp(-2*kPi*(1600+tone*9000)/sr));
        gain = (2+16*drive)*(type == 3 ? 2 : 1);
        trim = std::pow(10.f, (level-.5f)*1.8f + (type==1 ? drive : 0.f));
    }
    float process(float x) noexcept
    {
        if (!type) return x;
        bass = hp*bass + (1-hp)*x;
        x -= bass;
        if (type != 1) x = .18f*std::tanh(x*gain/.18f);
        high = lp*high + (1-lp)*x;
        return trim*high;
    }
};

struct RigEffects
{
    DriveStage pedal;
    Biquad lo, hi;
    std::array<Biquad,6> filters;
    float gain = 1, envelope = 1, ceiling = 1, release = 0, makeup = 1;
    bool lowCut = false, highCut = false, eq = false, limiting = false, before = false;
    std::array<std::atomic<float>*,18> refs {};
    static constexpr const char* ids[] = { "rigDrive", "pedalGain", "pedalTone", "pedalLevel",
        "cabLow", "cabHigh", "cabLevel", "eqOn", "eq100", "eq250", "eq800", "eq2k", "eq5k", "eq8k",
        "limInput", "limCeiling", "limRelease", "limBefore" };
    static constexpr const char* idsR[] = { "r_rigDrive", "r_pedalGain", "r_pedalTone", "r_pedalLevel",
        "r_cabLow", "r_cabHigh", "r_cabLevel", "r_eqOn", "r_eq100", "r_eq250", "r_eq800", "r_eq2k", "r_eq5k", "r_eq8k",
        "limInput", "limCeiling", "limRelease", "limBefore" };
    void update(double sr, bool enabled)
    {
        auto v = [this](int i){ return refs[size_t(i)]->load(); };
        pedal.set(sr, int(v(0)), v(1), v(2), v(3));
        lowCut = v(4)>20;
        highCut = v(5)<20000;
        if (lowCut) lo.setHighPass(sr,v(4));
        if (highCut) hi.setLowPass(sr,std::min(.46*sr,double(v(5))));
        gain = std::pow(10.f,v(6)*.05f);
        eq = v(7)>.5f;
        constexpr int hz[] {100,250,800,2000,5000,8000};
        if (eq)
            for (size_t i=0;i<filters.size();++i)
                filters[i].setPeaking(sr,std::min(.46*sr,double(hz[i])),1.1,v(8+int(i)));
        limiting = enabled;
        if (!enabled) envelope = 1;
        before = v(17)>.5f;
        makeup = std::pow(10.f,v(14)*.05f);
        ceiling = std::pow(10.f,v(15)*.05f);
        release = float(1-std::exp(-1000.0/(sr*v(16))));
    }
    float post(float x, bool cab) noexcept
    {
        if (cab)
        {
            if (lowCut) x=lo.process(x);
            if (highCut) x=hi.process(x);
            x*=gain;
        }
        if (eq) for (auto& f:filters) x=f.process(x);
        return x;
    }
    // Linked sample peak, instantaneous attack. A pre-reverb ceiling limits only the send.
    void limit(float* l, float* r, int count) noexcept
    {
        if (!limiting || !l) return;
        for (int i=0;i<count;++i)
        {
            const float pk=makeup*std::max(std::abs(l[i]),r?std::abs(r[i]):0.f);
            envelope+=(1-envelope)*release;
            if (pk*envelope>ceiling) envelope=ceiling/pk;
            l[i]*=makeup*envelope;
            if (r) r[i]*=makeup*envelope;
        }
    }
};
}
