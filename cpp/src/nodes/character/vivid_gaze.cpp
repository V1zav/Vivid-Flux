#include "vivid_gaze.h"

#include <algorithm>
#include <cmath>

using namespace godot;

namespace vivid_gaze {
namespace {
constexpr float DEG = 57.29577951f;

// How much of what the eyes can do this is: 1 is the end, whichever way
float effort(const Vector2 &p_turn, float p_near) {
    return Vector2(p_turn.x / std::max(1.0f, EYE_SIDE - p_near), p_turn.y / (p_turn.y > 0.0f ? EYE_UP : EYE_DOWN)).length();
}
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
    const float far = effort(p_at, p_near);
    const float left = REST + (EASY - REST) * std::exp(EASY - far); // to the eyes, the less the farther the target
    const Vector2 body = far > EASY ? p_at * (1.0f - left / far) : Vector2();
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

Vector2 eased(const Vector2 &p_turn, float p_near) {
    const float far = effort(p_turn, p_near);
    if (far <= EASY) return p_turn;
    return p_turn * ((1.0f - (1.0f - EASY) * std::exp((EASY - far) / (1.0f - EASY))) / far);
}

void Follow::advance(const Vector2 &p_goal, float p_quick, float p_delta) {
    if (p_delta <= 0.0f) return;
    const Vector2 pace = (p_goal - goal) / p_delta;
    const Vector2 along = pace * (GO_ALONG * std::exp(-pace.length_squared() / (JUMPS_FROM * JUMPS_FROM)));
    goal = p_goal;
    // The way left to a goal that goes on at `along` and is at p_goal by the end of the step
    const Vector2 off = at - (p_goal - along * p_delta), own = speed - along, push = own + off * p_quick;
    const float left = std::exp(-p_quick * p_delta);
    at = p_goal + (off + push * p_delta) * left;
    speed = along + (own - push * (p_quick * p_delta)) * left;
}

} // namespace vivid_gaze
