#include "vivid_life.h"

#include <algorithm>
#include <cmath>

using godot::Vector3;

namespace vivid_life {
namespace {

constexpr float PI_F = 3.14159265f;
constexpr float PULL = 1.5f;        // a second: how fast the breath falls into step
constexpr float NOTICED = 0.08f;    // seconds over which a change of speed is felt
constexpr float LEAN_SPRING = 9.0f; // a second, critically damped

float mix(float a, float b, float t) { return a + (b - a) * t; }

float wrapped(float x) { return x - std::floor(x + 0.5f); } // -0.5 .. 0.5

} // namespace

float Chance::next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return (float)(state >> 8) / 16777216.0f;
}

// ---- breath
float breath_rate(float p_effort) { return mix(REST_RATE, HARD_RATE, p_effort); }

float breath_in_share(float p_effort) { return mix(0.42f, 0.5f, p_effort); }

int strides_for_breath(float p_stride_seconds) {
    return std::max(2, (int)std::ceil(LONGEST_IN_STEP / std::max(p_stride_seconds, 0.05f) - 1e-3f));
}

void Breath::advance(float p_work, float p_stride, float p_seconds, float p_delta) {
    const float work = std::clamp(p_work, 0.0f, 1.0f);
    effort += (work - effort) * (1.0f - std::exp(-p_delta / (work > effort ? TIRES : RESTS)));

    float step = breath_rate(effort) * p_delta;
    if (p_stride >= 0.0f && p_seconds > 0.0f && effort > IN_STEP) {
        const int n = strides_for_breath(p_seconds);
        if (n != ratio) { // begins to count so that a breath starts with a stride and has the least to catch up
            ratio = n;
            strides = std::round(phase * n - p_stride) + p_stride;
        } else {
            strides += wrapped(p_stride - strides);
        }
        const float behind = wrapped(strides / ratio - phase);
        step = std::max(0.0f, p_delta / (p_seconds * ratio) + behind * (1.0f - std::exp(-PULL * p_delta)));
    } else {
        ratio = 0;
    }
    phase += step;
    if (phase >= 1.0f) {
        phase -= std::floor(phase);
        depth = mix(REST_DEPTH, HARD_DEPTH, effort) * mix(0.85f, 1.1f, chance.next()); // no two are the same
    }
}

float Breath::air() const {
    const float in = breath_in_share(effort);
    if (phase < in) return depth * 0.5f * (1.0f - std::cos(PI_F * phase / in));
    // At rest the air goes out by itself, quickly and then ever slower; in a run it is pushed out evenly
    const float out = std::pow((phase - in) / (1.0f - in), mix(0.62f, 1.0f, effort));
    return depth * 0.5f * (1.0f + std::cos(PI_F * out));
}

// ---- blinks
float Blink::shut_at(float p_seconds) {
    if (p_seconds < 0.0f || p_seconds >= BLINK_CLOSE + BLINK_OPEN) return 0.0f;
    if (p_seconds < BLINK_CLOSE) return std::sin(0.5f * PI_F * p_seconds / BLINK_CLOSE);
    const float open = (p_seconds - BLINK_CLOSE) / BLINK_OPEN;
    return 0.5f * (1.0f + std::cos(PI_F * std::pow(open, 0.8f)));
}

void Blink::start() {
    if (since > BLINK_APART) since = 0.0f;
}

void Blink::advance(float p_often, float p_delta) {
    since += p_delta;
    wait -= p_delta * p_often;
    if (wait > 0.0f) return;
    start();
    // Evenly likely at any moment after the shortest pause: that gives many short and a few long intervals
    wait = BLINK_APART - (BLINK_EVERY - BLINK_APART) * std::log(1.0f - 0.98f * chance.next());
}

// ---- lean
Vector3 lean_for(const Vector3 &p_push, float p_gravity) {
    const float push = p_push.length();
    if (push < 1e-4f || p_gravity < 0.1f) return Vector3();
    const float angle = std::atan(push / p_gravity);
    return p_push / push * (MOST_LEAN * std::tanh(angle / MOST_LEAN)); // small ones as they are, none beyond the limit
}

void Lean::advance(const Vector3 &p_velocity, const Vector3 &p_up, float p_gravity, float p_delta) {
    const Vector3 flat = p_velocity - p_up * p_velocity.dot(p_up);
    if (fresh) {
        fresh = false;
        known = flat;
    }
    const Vector3 push = (flat - known) / NOTICED;
    known += (flat - known) * (1.0f - std::exp(-p_delta / NOTICED));
    // Critically damped, the exact solution over the step: the same at any frame rate
    const Vector3 to = lean_for(push, p_gravity);
    const float fade = std::exp(-LEAN_SPRING * p_delta);
    const Vector3 off = at - to, way = speed + off * LEAN_SPRING;
    at = to + (off + way * p_delta) * fade;
    speed = (speed - way * (LEAN_SPRING * p_delta)) * fade;
    at -= p_up * at.dot(p_up); // gravity may turn
}

} // namespace vivid_life
