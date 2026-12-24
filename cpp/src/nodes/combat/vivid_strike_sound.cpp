#include "vivid_strike_sound.h"

#include <algorithm>
#include <cmath>

namespace vivid_strike_sound {

namespace {
constexpr float TAU = 6.2831853f;
float follow(float p_pitch) { return 1.0f - std::exp(-TAU * p_pitch / RATE); } // of a one-pole low pass
} // namespace

std::vector<int16_t> bake(const Kind &p_kind, uint32_t p_seed) {
    const int n = (int)(p_kind.seconds * RATE);
    std::vector<float> wave((size_t)n, 0.0f);
    uint32_t dice = 2166136261u ^ (p_seed * 0x9E3779B1u);
    float smooth1 = 0.0f, smooth2 = 0.0f, floor1 = 0.0f, noise_peak = 1e-6f;
    const float high = follow(p_kind.noise_high), low = follow(p_kind.noise_low);
    std::vector<float> noise((size_t)n);
    for (int i = 0; i < n; i++) {
        dice = dice * 1664525u + 1013904223u;
        const float white = (float)(dice >> 8) / 8388608.0f - 1.0f;
        smooth1 += (white - smooth1) * high;
        smooth2 += (smooth1 - smooth2) * high;
        floor1 += (smooth2 - floor1) * low;
        const float t = (float)i / RATE, past = t - p_kind.noise_from;
        const float swell = past < 0.0f ? std::sin(0.25f * TAU * t / p_kind.noise_from) : 1.0f;
        noise[(size_t)i] = (smooth2 - floor1) * swell * swell * (past > 0.0f ? std::exp(-past / p_kind.noise_dies) : 1.0f);
        noise_peak = std::max(noise_peak, std::fabs(noise[(size_t)i]));
    }
    const float body = p_kind.contact > 0.0f ? 1.0f - p_kind.noise : 0.0f;
    float peak = 1e-6f;
    for (int i = 0; i < n; i++) {
        const float t = (float)i / RATE;
        float v = noise[(size_t)i] / noise_peak * p_kind.noise;
        if (body > 0.0f) {
            if (t < p_kind.contact) v += body * std::sin(0.5f * TAU * t / p_kind.contact);
            // The answer sags in pitch as the flesh comes to rest.
            v -= body * std::sin(TAU * p_kind.ring * (t - 0.25f * t * t / p_kind.seconds)) * std::exp(-t / p_kind.ring_dies) * std::min(1.0f, t / p_kind.contact);
        }
        v *= std::min(1.0f, (float)(n - i) / (0.02f * RATE)); // no click at the end
        wave[(size_t)i] = v;
        peak = std::max(peak, std::fabs(v));
    }
    std::vector<int16_t> out((size_t)n);
    for (int i = 0; i < n; i++) out[(size_t)i] = (int16_t)(wave[(size_t)i] / peak * PEAK * 32767.0f);
    return out;
}

float share_below(const std::vector<int16_t> &p_wave, float p_pitch) {
    const float k = follow(p_pitch);
    double a = 0.0, b = 0.0, under = 0.0, all = 0.0;
    for (const int16_t v : p_wave) {
        a += (v - a) * k;
        b += (a - b) * k;
        under += b * b;
        all += (double)v * v;
    }
    return all > 0.0 ? (float)(under / all) : 0.0f;
}

} // namespace vivid_strike_sound
