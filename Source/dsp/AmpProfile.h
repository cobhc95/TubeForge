#pragma once

#include "WaveNetEngine.h"
#include "OfficialNamEngine.h"
#include "PerceptualPolishEngine.h"

#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace tubforge
{

constexpr int kCabIrLength = 2048;
constexpr int kSpectrumDisplayBins = 128;

struct AmpParams
{
    float drive = 24.0f;             // Overall preamp gain (1.0 .. 180.0)
    float preHpfHz = 180.0f;         // Pre-gain TS9-style tightness HPF (50 .. 600 Hz)
    float preMidDb = 6.0f;           // Pre-gain mid push (-4 .. +14 dB)
    float preMidHz = 900.0f;         // Pre-gain mid center frequency (550 .. 1600 Hz)
    float interHpfHz = 120.0f;       // Inter-stage bass-tightening HPF (40 .. 320 Hz)
    float asymmetry = 0.22f;         // Cold-clipper / even-harmonic tube bias (0.0 .. 0.65)
    float clipHardness = 1.6f;       // Stage 3 hardness (1.0 = warm tanh .. 3.5 = tight 5150/modern)
    float sag = 0.12f;               // Dynamic poweramp sag / compression (0.0 .. 0.55)
    float interStageLpfHz = 7200.0f; // Inter-stage smoothness LPF (3500 .. 13000 Hz)
    float outputGain = 0.45f;        // Matched output trim
    float matchedOutputGain = 0.0f;  // Stock-matched output gain (0 = use outputGain)
};

struct DiffAmpWeights
{
    bool valid = false;
    float diNormScale = 1.0f;
    std::array<float, 33> preEq {};
    float g1 = 20.0f, g2 = 9.0f, g3 = 5.0f, g4 = 1.8f;
    float bias1 = 0.15f, bias2 = -0.20f, bias3 = 0.35f;
    float hard3 = 2.4f;
    float hpAlpha = 0.96f;
    float lpAlpha = 0.55f;
    float sag = 0.10f;
};

struct AmpCaptureProfile
{
    std::string name = "Default Modern High-Gain";
    std::string cabModelName = "Default Cab";
    bool noiseTrained = false, hasBaseCab = false;
    double cabRate = 0;
    std::array<float, kCabIrLength> baseCab {};
    std::vector<float> baseHost;
    std::string sourceName;
    std::string auditTop3;
    double sampleRate = 44100.0;
    // the cabinet rebuilt for the host's sample rate (see CabRate.h); empty = host runs at sampleRate
    std::vector<float> cabHost;
    double cabHostSr = 0.0;
    bool valid = false;
    bool targetWasFullMix = false;
    float matchScorePercent = 0.0f;
    std::string matchVoices;
    int matchVoice=0, voiceCount=0, matchedNotes=0, matchedSections=0;
    // Smart Gate range chosen by the capture engine for this amp (dB; 0 = the gate's standard 24 dB).  An amp that was
    // taught to stay quiet by itself gets a long range: the gate then leaves dying notes alone.
    float gatePlayRangeDb = 0.0f;
    float targetCrestDb = 7.5f;
    float capturedCrestDb = 7.5f;
    float targetZcrHz = 3000.0f;
    float capturedZcrHz = 3000.0f;
    bool useNeuralWaveNet = false;
    bool useDiffAmp = false;
    bool useOfficialNam = false;
    bool usePerceptualPolish = false;

    AmpParams params;
    WaveNetWeights wavenet;
    DiffAmpWeights diffAmp;
    OfficialNamWeights officialNam;
    PerceptualPolishWeights polishWeights;
    ArticulationParams articulation;      // Unified Step 3: used when usePerceptualPolish is false
    std::array<float, kCabIrLength> cabIr {};

    // For UI spectral visualization (log-spaced 60 Hz .. 10 kHz, in dB)
    std::array<float, kSpectrumDisplayBins> targetSpectrumDb {};
    std::array<float, kSpectrumDisplayBins> matchedSpectrumDb {};
    // 32-band fine Match EQ curve saved with the capture / active voice (dB, 40 Hz .. 16 kHz)
    std::array<float, 32> matchedEq32 {};
    bool hasMatchedEq32 = false;

    AmpCaptureProfile()
    {
        cabIr.fill(0.0f);
        cabIr[0] = 1.0f;
        targetSpectrumDb.fill(-60.0f);
        matchedSpectrumDb.fill(-60.0f);
    }
};

} // namespace tubforge
