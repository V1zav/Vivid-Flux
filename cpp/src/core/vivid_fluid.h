#ifndef VIVID_FLUID_H
#define VIVID_FLUID_H

// Bodies in water: Archimedes and quadratic drag, for everyone who gets wet (player, beasts, pieces
// of ground). Pure functions, densities relative to water. Answers known beforehand are in the tests
// (water.float*): a body floats with its density's share under water, and falls no faster than
// sqrt(g * (density - 1) / (density * k)).

#include <algorithm>
#include <cmath>

namespace vivid_fluid {

// Share of an upright body `p_tall` metres high that is under the surface.
inline float sunk(float p_level, float p_sole, float p_tall) {
    return std::min(1.0f, std::max(0.0f, (p_level - p_sole) / p_tall));
}

// Acceleration against the pull `p_g` that the displaced water gives.
inline float lift(float p_g, float p_sunk, float p_density) { return p_g * p_sunk / p_density; }

// dv/dt = -k v |v| over a step, solved exactly: any k and any step stay stable.
inline float drag(float p_v, float p_k, float p_dt) { return p_v / (1.0f + p_k * std::fabs(p_v) * p_dt); }

// k of a ball of radius r: (1/2 rho_w Cd pi r^2) / (4/3 pi r^3 rho), Cd ~ 1 for a rough lump.
inline float ball_drag(float p_radius, float p_density) { return 0.375f / (std::max(0.05f, p_radius) * p_density); }

constexpr float BODY = 0.82f;      // a living body: the head stays over the water
constexpr float BODY_DRAG = 0.75f; // 1/m along its height: 1/2 * 1000 * 1 * 0.12 m2 / 80 kg
constexpr float SWIMS_FROM = 0.62f; // sunk deeper than this it swims instead of walking
constexpr float SWIM_SPEED = 0.42f; // of the speed on land; own choice, a real 1.5 m/s would be a stop here

// How firmly the current carries it: feet on the bottom hold up to the knees.
inline float carried(float p_sunk) {
    const float t = std::min(1.0f, std::max(0.0f, (p_sunk - 0.2f) / 0.4f));
    return t * t * (3.0f - 2.0f * t);
}
// The speed left to one who wades or swims.
inline float slowed(float p_sunk) { return 1.0f - (1.0f - SWIM_SPEED) * std::min(1.0f, p_sunk / SWIMS_FROM); }

} // namespace vivid_fluid

#endif // VIVID_FLUID_H
