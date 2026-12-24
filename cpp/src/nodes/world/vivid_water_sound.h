#ifndef VIVID_WATER_SOUND_H
#define VIVID_WATER_SOUND_H

#include <cmath>
#include <cstdint>
#include <vector>

// The voice of water, made of bubbles. A bubble closed off under the surface rings like a bell at
// Minnaert's pitch f = 3 / r (r in metres, f in Hz) and dies away by d = 0.13 / r + 0.0072 r^-1.5
// (van den Doel 2005, from memory); a stream is thousands of them at random, a fall adds larger ones
// and the hiss of drops. Pure C++, baked once into loops without a seam.
namespace vivid_water_sound {

constexpr int RATE = 22050;

inline float minnaert(float p_radius) { return 3.0f / p_radius; }
inline float damping(float p_radius) { return 0.13f / p_radius + 0.0072f / (p_radius * std::sqrt(p_radius)); }

// 16 bit mono, a loop of `p_seconds`. p_fall: 0 a stream .. 1 a waterfall.
std::vector<int16_t> bake(float p_seconds, float p_fall);

} // namespace vivid_water_sound

#endif // VIVID_WATER_SOUND_H
