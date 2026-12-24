#include "vivid_water_sound.h"

#include <algorithm>
#include <cmath>

namespace vivid_water_sound {

namespace {
constexpr float TAU = 6.2831853f;
constexpr int SWAYS = 7;

struct Dice {
    uint32_t state;
    float unit() {
        state = state * 1664525u + 1013904223u;
        uint32_t h = state;
        h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
        return (float)(h >> 8) / 16777216.0f;
    }
};
} // namespace

std::vector<int16_t> bake(float p_seconds, const Voice &p_voice, uint32_t p_seed) {
    const int n = (int)(p_seconds * RATE);
    std::vector<float> wave((size_t)n, 0.0f);
    Dice dice{ 2166136261u ^ (p_seed * 0x9E3779B1u) };

    // Half an octave at a time: the number of bursts goes with the pitch.
    for (float from = p_voice.low; from < p_voice.high * 0.99f; from *= 1.41421f) {
        const float to = std::min(p_voice.high, from * 1.41421f), octaves = std::log2(to / from), middle = std::sqrt(from * to);
        const int bursts = (int)(p_voice.crowd * octaves * middle / p_voice.cycles * p_seconds);
        // The wander of this band: a few whole waves per loop, so that it closes.
        float waves[SWAYS], phases[SWAYS];
        for (int k = 0; k < SWAYS; k++) { waves[k] = std::floor((0.25f + 2.5f * dice.unit()) * p_seconds); phases[k] = TAU * dice.unit(); }
        for (int b = 0; b < bursts; b++) {
            const float pitch = from * std::pow(to / from, dice.unit());
            const int at = (int)(dice.unit() * (float)n) % n;
            float sway = 0.0f;
            for (int k = 0; k < SWAYS; k++) sway += std::sin(phases[k] + TAU * waves[k] * (float)at / (float)n);
            const float db = -p_voice.dark * std::max(0.0f, std::log2(pitch / p_voice.dark_from)) + p_voice.sway * sway / std::sqrt(0.5f * SWAYS);
            const float loud = std::pow(10.0f, db / 20.0f) * (0.6f + 0.8f * dice.unit());
            // t e^-t: it swells before it dies, a burst that starts at full strength clicks.
            const float decay = pitch / p_voice.cycles / RATE, fade = std::exp(-decay);
            const float turn = TAU * pitch / RATE, c = std::cos(turn), s = std::sin(turn);
            const float start = TAU * dice.unit();
            float x = std::cos(start), y = std::sin(start), body = loud * 2.718f * decay;
            const int length = (int)(7.0f / decay);
            for (int i = 0, w = at; i < length; i++) {
                wave[(size_t)w] += body * (float)i * y;
                const float next = x * c - y * s;
                y = x * s + y * c;
                x = next;
                body *= fade;
                w = w + 1 < n ? w + 1 : 0; // round the end: no seam
            }
        }
    }

    float sum = 0.0f;
    for (const float v : wave) sum += v * v;
    const float gain = LOUDNESS / std::max(1e-9f, std::sqrt(sum / (float)n));
    std::vector<int16_t> out((size_t)n);
    for (int i = 0; i < n; i++) out[(size_t)i] = (int16_t)(std::tanh(wave[(size_t)i] * gain) * 32700.0f);
    return out;
}

float spikes(const std::vector<int16_t> &p_wave, float p_pitch) {
    const float w = TAU * p_pitch / RATE, r = 1.0f - 0.35f * w * 0.5f; // a resonator half an octave wide
    double y1 = 0.0, y2 = 0.0, two = 0.0, four = 0.0;
    for (const int16_t v : p_wave) {
        const double y = v / 32768.0 + 2.0 * r * std::cos(w) * y1 - r * r * y2;
        y2 = y1; y1 = y;
        two += y * y; four += y * y * y * y;
    }
    return two > 0.0 ? (float)(four * (double)p_wave.size() / (two * two)) : 0.0f;
}

} // namespace vivid_water_sound
