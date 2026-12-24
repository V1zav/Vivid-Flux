#include "vivid_water_sound.h"

#include <algorithm>

namespace vivid_water_sound {

std::vector<int16_t> bake(float p_seconds, float p_fall) {
    const int n = (int)(p_seconds * RATE);
    std::vector<float> wave((size_t)n, 0.0f);
    uint32_t dice = 2166136261u + (uint32_t)(p_fall * 1000.0f);
    auto unit = [&] {
        dice = dice * 1664525u + 1013904223u;
        return (float)(dice >> 8) / 16777216.0f;
    };

    const int bubbles = (int)(p_seconds * (260.0f + 900.0f * p_fall));
    const float least = 0.0009f, most = 0.0045f + 0.0105f * p_fall; // metres
    for (int b = 0; b < bubbles; b++) {
        // Small ones are many: evenly spread over the logarithm of the radius.
        const float r = least * std::pow(most / least, unit());
        const float turn = 6.2831853f * minnaert(r) / RATE, fade = std::exp(-damping(r) / RATE);
        const float rise = (0.02f + 0.1f * unit()) * damping(r) / RATE; // the pitch climbs as it nears the surface
        float loud = std::pow(unit(), 3.0f) * std::pow(r / most, 0.8f), phase = 0.0f, pitch = 1.0f;
        for (int i = (int)(unit() * (float)n); loud > 1e-4f; i = i + 1 < n ? i + 1 : 0) { // round the end: no seam
            wave[(size_t)i] += loud * std::sin(phase);
            phase += turn * pitch;
            pitch += rise;
            loud *= fade;
        }
    }

    // The hiss: noise through a low-pass, run twice so that the loop starts from its own end.
    std::vector<float> noise((size_t)n);
    for (float &v : noise) v = unit() * 2.0f - 1.0f;
    float low = 0.0f, deep = 0.0f;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            low += (noise[(size_t)i] - low) * 0.30f;
            deep += (low - deep) * 0.06f;
            if (pass == 1) wave[(size_t)i] += (0.10f + 0.5f * p_fall) * (low - deep) + 1.6f * p_fall * deep;
        }

    float sum = 0.0f;
    for (const float v : wave) sum += v * v;
    const float gain = 0.16f / std::max(1e-6f, std::sqrt(sum / (float)n)); // the same loudness for each, room for the peaks
    std::vector<int16_t> out((size_t)n);
    for (int i = 0; i < n; i++) out[(size_t)i] = (int16_t)(std::tanh(wave[(size_t)i] * gain) * 32000.0f);
    return out;
}

} // namespace vivid_water_sound
