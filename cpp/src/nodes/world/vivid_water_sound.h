#ifndef VIVID_WATER_SOUND_H
#define VIVID_WATER_SOUND_H

#include <cstdint>
#include <vector>

// The voice of running water: a texture, not events. Water sounds alike at every scale, and that is
// what the ear knows it by (Geffen, Gervain, Werker, Magnasco 2011): a crowd of short bursts, evenly
// spread over the logarithm of the pitch, each lasting the same number of its own cycles, so the high
// ones are both shorter and more frequent. Two things must not be there, or one hears drops falling
// into a pool: a burst that rings on (many cycles) and a loud burst alone (a thin crowd).
// Pure C++, baked once into loops without a seam.
namespace vivid_water_sound {

constexpr int RATE = 22050;

struct Voice {
    float low, high;  // Hz
    float crowd;      // bursts sounding at once in every octave: 3 babbles, from 6 on it is a steady rush
    float cycles;     // of decay in one burst
    float dark_from;  // Hz; above it every octave is `dark` dB quieter
    float dark;
    float sway;       // how far the loudness of an octave wanders, dB
};
constexpr Voice BROOK = { 380.0f, 5200.0f, 4.0f, 1.6f, 1300.0f, 4.0f, 2.5f }; // shallow and quick over stones
constexpr Voice RIVER = { 110.0f, 2400.0f, 6.0f, 1.3f, 420.0f, 4.5f, 2.0f };  // a broad stream rushing
constexpr Voice FALL = { 45.0f, 5500.0f, 7.0f, 1.1f, 500.0f, 3.0f, 1.0f };   // the roar

constexpr float LOUDNESS = 0.1f; // rms of every loop, -20 dBFS: the mix is made where it is played

// 16 bit mono, a loop of `p_seconds`. Some 100 ms of work: on a worker.
std::vector<int16_t> bake(float p_seconds, const Voice &p_voice, uint32_t p_seed = 1);

// How spiky a band around `p_pitch` is: 3 for steady noise, tens for single drops in silence.
float spikes(const std::vector<int16_t> &p_wave, float p_pitch);

} // namespace vivid_water_sound

#endif // VIVID_WATER_SOUND_H
