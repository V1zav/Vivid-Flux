#ifndef VIVID_INERTIA_H
#define VIVID_INERTIA_H

#include <godot_cpp/variant/quaternion.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cmath>

// INERTIA: how a body goes over from one motion into another. Pure numbers, no nodes: the tests know the answers.
//
// Two clips are not mixed: the new one plays alone from its first frame, and what is left of the old one is a
// difference that dies away (inertialization: Bollo, GDC 2018). It begins with the place AND the speed the body
// had, so a fist that flew goes on for a moment and is caught, as a mass is. The difference is a critically
// damped spring, solved exactly (Holden, theorangeduck.com, "Inertialization Transition Cost"): the same at any frame rate.
namespace vivid_inertia {

constexpr float GONE = 5.83f; // (1 + z) e^-z = 0.02: at this many turns of the spring 2 % are left

inline float stiffness(float p_seconds) { return GONE / p_seconds; }

struct Rest { // what is left of the old motion
    godot::Vector3 x, v;
    void advance(float p_stiffness, float p_delta) {
        const godot::Vector3 j = v + x * p_stiffness;
        const float e = std::exp(-p_stiffness * p_delta);
        x = (x + j * p_delta) * e;
        v = (v - j * (p_stiffness * p_delta)) * e;
    }
};

// A turn as axis times angle, the short way round.
inline godot::Vector3 to_vector(const godot::Quaternion &p_q) {
    const float s = p_q.w < 0.0f ? -1.0f : 1.0f;
    const godot::Vector3 v = godot::Vector3(p_q.x, p_q.y, p_q.z) * s;
    const float l = v.length();
    return l < 1e-7f ? v * 2.0f : v * (2.0f * std::atan2(l, p_q.w * s) / l);
}

inline godot::Quaternion to_turn(const godot::Vector3 &p_v) {
    const float a = p_v.length();
    const godot::Vector3 v = p_v * (a < 1e-6f ? 0.5f : std::sin(a * 0.5f) / a);
    return godot::Quaternion(v.x, v.y, v.z, std::cos(a * 0.5f));
}

} // namespace vivid_inertia

#endif // VIVID_INERTIA_H
