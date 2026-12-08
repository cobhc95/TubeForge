#pragma once
// TubeForge reverb: the impulse response of a real room, recorded there (Resources/reverb, credits in
// Resources/reverb/CREDITS.md), shaped by the reverb's controls.
//
// The recordings were prepared offline by Tools/prepare_reverb_ir.py: made stereo, resampled to 48 kHz, the direct
// sound taken out (TubeForge plays the dry signal itself), and the tail below the recording's noise floor replaced by
// a continuation of the room's own decay, so every IR fades cleanly to -120 dB.  Each comes with its RT60 per octave.
//
// The controls change the recording rather than replace it:
//   Size        stretches the room in time (0.71x .. 1.41x): reflections further apart, the decay longer, the room's
//               resonances lower, as if it were bigger.  50 % = as recorded.
//   Decay       how long it rings against the recording (25 % .. 200 %); High decay and Bass decay do the same for
//               the highs (above 1 kHz, full effect at 8 kHz) and the lows (below 500 Hz, full effect at 125 Hz).
//               Done per frequency in a short-time spectrum, so the room's own colour and texture stay.
//   Early       the first reflections against the rest; Pre-delay, Low and High cut, Width as usual.
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <functional>
#include <vector>

namespace tubforge::reverb
{
enum RoomType { kRoom = 0, kStudio, kHall, kArena, kNumTypes };

inline juce::StringArray typeNames() { return { "Room", "Studio", "Hall", "Arena" }; }

struct Settings
{
    int type = kHall;
    float decay = 1.0f;         // decay against the recording, 0.25 .. 2
    float size = 0.5f;          // 0..1: the room from 0.71x to 1.41x as recorded (0.5 = as recorded)
    float preDelayMs = 0.0f;    // added before the room's own first reflection
    float highDecay = 1.0f;     // 0.5 .. 1.5: the highs' decay against the mids
    float bassDecay = 1.0f;     // 0.5 .. 2: the lows' decay against the mids
    float lowCutHz = 90.0f;     // on the reverb only
    float highCutHz = 12000.0f; // on the reverb only
    float width = 1.0f;         // 0 = mono .. 1 = as recorded
    float earlyDb = 0.0f;       // level of the early reflections against the recording

    bool operator==(const Settings& o) const
    {
        return type == o.type && decay == o.decay && size == o.size && preDelayMs == o.preDelayMs
            && highDecay == o.highDecay && bassDecay == o.bassDecay && lowCutHz == o.lowCutHz
            && highCutHz == o.highCutHz && width == o.width && earlyDb == o.earlyDb;
    }
    bool operator!=(const Settings& o) const { return !(*this == o); }
};

// a recorded room as it ships
struct Recording
{
    juce::AudioBuffer<float> ir;                  // stereo, 48 kHz, direct sound removed
    double sampleRate = 48000.0;
    std::array<float, 7> rt60 {};                 // 125 Hz .. 8 kHz, seconds
    float earlyMs = 80.0f;                        // where the early reflections end
    juce::String place, credit;                   // for the tab and the credits
};

// the recording of a room type (loaded once, on first use; null if it is missing from the build)
const Recording* recording(int type);

struct ImpulseResponse
{
    juce::AudioBuffer<float> buffer;              // 2 channels at the rate it was made for
    double sampleRate = 0.0;
    std::vector<float> envelopeDb;                // energy every 10 ms, dB under its peak (for the display)
    std::array<float, 7> decayPerBand {};         // RT60 at 125 Hz .. 8 kHz, seconds
    bool valid() const { return buffer.getNumSamples() > 0; }
};

// shouldStop: polled while computing; returning true abandons the IR (a newer setting came in)
ImpulseResponse makeImpulseResponse(const Settings& s, double sampleRate, const std::function<bool()>& shouldStop = {});
} // namespace tubforge::reverb
