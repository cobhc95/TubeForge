#pragma once
// TubeForge reverb: the impulse response of a room, computed from a model of it (no recorded samples).
//
//   early reflections  image sources of a box-shaped room up to a type-dependent order, each one heard through two
//                      angled cardioid microphones (a stereo pair), coloured by the walls it bounced off (absorption
//                      per octave) and by the air on its way, with a little scattering on the higher orders.  The
//                      colouring is done with minimum-phase filters, so no reflection rings before it arrives.
//   late reverberation noise synthesized frame by frame with a decay time for every frequency: the room's own decay
//                      (Sabine, with air absorption) scaled to the Decay setting, shaped by Damping and Bass decay.
//                      Its level against the early reflections follows the room's acoustics (diffuse-field energy),
//                      and the two channels are coherent at low frequencies and decorrelated higher up, as in a room.
//
// The result is a stereo IR (mono in, stereo out) played by a convolution engine.  Computing one takes a fraction of
// a second, on a background thread.
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <functional>
#include <vector>

namespace tubforge::reverb
{
enum RoomType { kRoom = 0, kStudio, kHall, kStadium, kNumTypes };

inline juce::StringArray typeNames() { return { "Room", "Studio", "Hall", "Stadium" }; }

struct Settings
{
    int type = kHall;
    float decayS = 1.8f;        // decay time (RT60) at 1 kHz, seconds
    float size = 0.5f;          // 0..1: the room from 0.55x to 1.45x its usual size
    float preDelayMs = 12.0f;   // before the first reflection
    float damping = 0.4f;       // 0..1: how much faster the highs die away
    float bassDecay = 1.0f;     // 0.5..2: low end decay against the mids
    float lowCutHz = 90.0f;     // on the reverb only
    float highCutHz = 9000.0f;  // on the reverb only
    float width = 1.0f;         // 0 = mono .. 1 = the full stereo pair
    float earlyDb = 0.0f;       // level of the early reflections

    bool operator==(const Settings& o) const
    {
        return type == o.type && decayS == o.decayS && size == o.size && preDelayMs == o.preDelayMs && damping == o.damping
            && bassDecay == o.bassDecay && lowCutHz == o.lowCutHz && highCutHz == o.highCutHz && width == o.width
            && earlyDb == o.earlyDb;
    }
    bool operator!=(const Settings& o) const { return !(*this == o); }
};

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
