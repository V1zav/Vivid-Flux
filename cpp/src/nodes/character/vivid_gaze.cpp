#include "vivid_gaze.h"

#include <algorithm>
#include <cmath>

using namespace godot;

namespace vivid_gaze {
namespace {
constexpr float DEG = 57.29577951f;
}

Vector2 angles_of(const Vector3 &p_way) {
    return Vector2(std::atan2(-p_way.x, -p_way.z), std::atan2(p_way.y, std::hypot(p_way.x, p_way.z))) * DEG;
}

Vector3 way_of(const Vector2 &p_angles) {
    const float side = p_angles.x / DEG, rise = p_angles.y / DEG;
    return Vector3(-std::sin(side) * std::cos(rise), std::sin(rise), -std::cos(side) * std::cos(rise));
}

Quaternion turn_of(const Vector2 &p_angles) {
    return Quaternion(Vector3(0, 1, 0), p_angles.x / DEG) * Quaternion(Vector3(1, 0, 0), p_angles.y / DEG);
}

Share share_of(const Vector2 &p_at, float p_near) {
    const float far = p_at.length(), alone = std::clamp(EYE_SIDE - p_near - 1.0f, 0.0f, EYES_ALONE);
    const Vector2 body = far > alone ? p_at * ((far - alone) / far) : Vector2();
    Share share;
    const float side = std::abs(body.x);
    const float chest = std::clamp((side - NECK_EASY) * 0.5f, 0.0f, CHEST_SIDE);
    // Where the neck comes to its end, the chest takes the rest
    const float neck = std::min(side - chest, HEAD_SIDE);
    share.chest = Vector2(std::copysign(std::clamp(side - neck, 0.0f, CHEST_SIDE), body.x), 0.0f);
    share.head = Vector2(std::copysign(neck, body.x), std::clamp(body.y, -HEAD_DOWN, HEAD_UP));
    return share;
}

Vector2 eye_turn(const Vector3 &p_target, const Vector3 &p_aside) {
    return angles_of(p_target - p_aside * MEET);
}

Vector2 within(const Vector2 &p_turn) {
    return Vector2(std::clamp(p_turn.x, -EYE_SIDE, EYE_SIDE), std::clamp(p_turn.y, -EYE_DOWN, EYE_UP));
}

void Follow::advance(const Vector2 &p_goal, float p_quick, float p_delta) {
    const Vector2 off = at - p_goal, push = speed + off * p_quick;
    const float left = std::exp(-p_quick * p_delta);
    at = p_goal + (off + push * p_delta) * left;
    speed = (speed - push * (p_quick * p_delta)) * left;
}

} // namespace vivid_gaze
