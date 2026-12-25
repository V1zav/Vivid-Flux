#ifndef VIVID_HYDROLOGY_INNER_H
#define VIVID_HYDROLOGY_INNER_H

// Shared by vivid_hydrology.cpp (the net) and vivid_hydrology_settle.cpp (the net over changed land).

#include "vivid_hydrology.h"

namespace vivid_hydrology {

inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float smooth(float t) { t = clamp01(t); return t * t * (3.0f - 2.0f * t); }

// A closed lake is as large as evaporation can drink: area = inflow * (rain / evaporation).
constexpr float EVAPORATION = 0.045f;

// Lake near a point: its index (or -1) and the metres to the shore.
int lake_at(const Domain &d, float x, float z, float &r_shore);

// The running segment in whose channel a point lies (-1: none) and where on it.
int river_at(const Domain &d, float x, float z, float &r_t);
float level_on(const Domain &d, int p_segment, float t); // of the water there

} // namespace vivid_hydrology

#endif // VIVID_HYDROLOGY_INNER_H
