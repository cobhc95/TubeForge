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
    static constexpr int kEq32Bands = 32;
    // 32 perceptual guitar bands: 1/3-octave from 40 Hz..2.5 kHz + extra-fine 1/6-octave precision from 2.5..10 kHz
    static constexpr double kEq32Hz[kEq32Bands] = {
        40, 50, 63, 80, 100, 125, 160, 200,
        250, 315, 400, 500, 630, 800, 1000, 1250,
        1600, 2000, 2500, 3000, 3500, 4000, 4500, 5000,
        5600, 6300, 7100, 8000, 9000, 10000, 12500, 16000
    };
    static constexpr double kEq32Q[kEq32Bands] = {
        3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2,
        3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2,
        3.2, 3.2, 4.5, 4.8, 4.8, 4.8, 4.8, 4.8,
        4.8, 4.8, 4.8, 4.8, 4.8, 4.5, 3.4, 3.0
    };
    static constexpr const char* kEq32Labels[kEq32Bands] = {
        "40", "50", "63", "80", "100", "125", "160", "200",
        "250", "315", "400", "500", "630", "800", "1k", "1.25k",
        "1.6k", "2k", "2.5k", "3k", "3.5k", "4k", "4.5k", "5k",
        "5.6k", "6.3k", "7.1k", "8k", "9k", "10k", "12.5k", "16k"
    };
    static constexpr const char* eq32Ids[kEq32Bands] = {
        "eqb00","eqb01","eqb02","eqb03","eqb04","eqb05","eqb06","eqb07",
        "eqb08","eqb09","eqb10","eqb11","eqb12","eqb13","eqb14","eqb15",
        "eqb16","eqb17","eqb18","eqb19","eqb20","eqb21","eqb22","eqb23",
        "eqb24","eqb25","eqb26","eqb27","eqb28","eqb29","eqb30","eqb31"
    };
    static constexpr const char* eq32IdsR[kEq32Bands] = {
        "r_eqb00","r_eqb01","r_eqb02","r_eqb03","r_eqb04","r_eqb05","r_eqb06","r_eqb07",
        "r_eqb08","r_eqb09","r_eqb10","r_eqb11","r_eqb12","r_eqb13","r_eqb14","r_eqb15",
        "r_eqb16","r_eqb17","r_eqb18","r_eqb19","r_eqb20","r_eqb21","r_eqb22","r_eqb23",
        "r_eqb24","r_eqb25","r_eqb26","r_eqb27","r_eqb28","r_eqb29","r_eqb30","r_eqb31"
    };

    DriveStage pedal;
    Biquad lo, hi;
    std::array<Biquad,6> filters;
    std::array<Biquad,kEq32Bands> eq32Filters;
    std::array<int,6> legacyActive {};
    int legacyActiveCount = 0;
    std::array<int,kEq32Bands> eq32Active {};
    int eq32ActiveCount = 0;
    float gain = 1, envelope = 1, ceiling = 1, release = 0, makeup = 1;
    bool lowCut = false, highCut = false, eq = false, limiting = false, before = false;
    std::array<std::atomic<float>*,18> refs {};
    std::array<std::atomic<float>*,kEq32Bands> eq32Refs {};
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
        legacyActiveCount = 0;
        eq32ActiveCount = 0;
        if (eq)
        {
            for (size_t i=0;i<filters.size();++i)
            {
                const float g = v(8+int(i));
                if (std::abs(g) >= 0.02f)
                {
                    filters[i].setPeaking(sr,std::min(.46*sr,double(hz[i])),1.1,g);
                    legacyActive[size_t(legacyActiveCount++)] = int(i);
                }
            }
            for (int i=0;i<kEq32Bands;++i)
            {
                const float g = eq32Refs[size_t(i)] ? eq32Refs[size_t(i)]->load() : 0.f;
                if (std::abs(g) >= 0.02f)
                {
                    eq32Filters[size_t(i)].setPeaking(sr,std::min(.46*sr,kEq32Hz[i]),kEq32Q[i],g);
                    eq32Active[size_t(eq32ActiveCount++)] = i;
                }
            }
        }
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
        if (eq)
        {
            for (int k=0;k<legacyActiveCount;++k) x=filters[size_t(legacyActive[size_t(k)])].process(x);
            for (int k=0;k<eq32ActiveCount;++k)   x=eq32Filters[size_t(eq32Active[size_t(k)])].process(x);
        }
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
