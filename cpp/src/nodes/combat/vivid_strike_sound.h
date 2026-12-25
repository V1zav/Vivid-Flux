#ifndef VIVID_STRIKE_SOUND_H
#define VIVID_STRIKE_SOUND_H

#include <cstdint>
#include <vector>

// The sounds of a blow, made and not recorded (STRIKE-SOUND, docs/tech/COMBAT_PLAN.md). A contact that
// lasts T gives almost nothing above 1.5 / T: a fist of 12 ms is a dull knock under 125 Hz. What makes
// one hear skin is the slap on top of it, a few milliseconds of noise. A limb in the air is only noise,
// loudest where it is fastest. Pure C++, baked once.
namespace vivid_strike_sound {

constexpr int RATE = 22050;

struct Kind {
    float seconds;
    float contact;   // s: the push of the body itself, half a wave; 0 = none
    float ring;      // Hz of the body that answers, dying in `ring_dies` s
    float ring_dies;
    float noise;     // share of the noise in the loudest moment
    float noise_low, noise_high; // Hz
    float noise_from, noise_dies; // s: it swells to noise_from, then dies
};
constexpr Kind BLOW = { 0.30f, 0.012f, 92.0f, 0.055f, 0.55f, 500.0f, 3200.0f, 0.001f, 0.014f };
constexpr Kind PUSH = { 0.45f, 0.060f, 58.0f, 0.090f, 0.22f, 200.0f, 1100.0f, 0.020f, 0.070f };  // palms and cloth, no slap
constexpr Kind PARRY = { 0.24f, 0.007f, 170.0f, 0.040f, 0.80f, 900.0f, 5200.0f, 0.001f, 0.020f };  // a slap of the palm, high and short
constexpr Kind SWING = { 0.26f, 0.0f, 0.0f, 0.0f, 1.0f, 350.0f, 1500.0f, 0.095f, 0.045f };

constexpr float PEAK = 0.8f; // of every sound; the mix is made where it is played

std::vector<int16_t> bake(const Kind &p_kind, uint32_t p_seed = 1);

// Share of the energy below `p_pitch`, 0..1.
float share_below(const std::vector<int16_t> &p_wave, float p_pitch);

} // namespace vivid_strike_sound

#endif // VIVID_STRIKE_SOUND_H
