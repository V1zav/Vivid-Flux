#include "vivid_strike.h"

#include <algorithm>
#include <cmath>

namespace vivid_strike {

Contact collide(float p_limb_mass, float p_closing_speed, float p_contact_time, float p_target_mass) {
    Contact c;
    if (p_closing_speed <= 0.0f || p_limb_mass <= 0.0f || p_target_mass <= 0.0f) return c;
    const float reduced = p_limb_mass * p_target_mass / (p_limb_mass + p_target_mass);
    c.impulse = (1.0f + BOUNCE) * reduced * p_closing_speed;
    c.speed = c.impulse / p_target_mass;
    c.energy = 0.5f * reduced * p_closing_speed * p_closing_speed * (1.0f - BOUNCE * BOUNCE);
    c.force = c.impulse / std::max(p_contact_time, 0.001f);
    return c;
}

float crack(const Contact &p_contact, float p_threshold) {
    if (p_contact.force <= p_threshold) return 0.0f; // also keeps an empty contact out of the division
    return p_contact.energy * (1.0f - p_threshold / p_contact.force);
}

float shove(float p_force, float p_time, float p_brace, float p_target_mass, float p_gravity) {
    return std::max(0.0f, p_force - p_brace * GRIP * p_target_mass * p_gravity) * p_time;
}

float capture_distance(float p_speed, float p_centre_height, float p_gravity) {
    // Without weight nothing brings the body back over its feet: any push is a fall.
    return p_speed * std::sqrt(p_centre_height / std::max(p_gravity, 0.001f));
}

Balance balance(float p_speed, const Stance &p_stance, float p_gravity) {
    const float d = capture_distance(p_speed, p_stance.centre_height, p_gravity);
    if (d <= p_stance.support) return STANDS;
    return d <= p_stance.support + p_stance.step ? STEPS : FALLS;
}

float support_along(float p_lengthwise, float p_sideways, float p_along) {
    if (p_lengthwise <= 0.0f || p_sideways <= 0.0f) return 0.0f;
    const float c = std::min(1.0f, std::fabs(p_along)), a = c / p_lengthwise, b2 = (1.0f - c * c) / (p_sideways * p_sideways);
    return 1.0f / std::sqrt(a * a + b2);
}

float settle_rate(float p_centre_height, float p_gravity) {
    return std::sqrt(std::max(p_gravity, 0.001f) / std::max(p_centre_height, 0.01f));
}

float step_speed(float p_distance, float p_time, float p_at) {
    if (p_time <= 0.0f || p_at <= 0.0f || p_at >= p_time) return 0.0f;
    const float x = p_at / p_time;
    return 6.0f * p_distance / p_time * x * (1.0f - x);
}

float bend_to(float p_reach, float p_rise, float p_target) {
    const float reach = std::max(p_reach, 0.05f);
    return std::min(MOST_BENT, std::max(0.0f, std::atan2(p_rise, reach) - std::atan2(p_target, reach)));
}

float turned_aside(float p_mass, float p_speed) {
    return std::max(0.0f, p_mass * p_speed) * std::sin(PARRY_TURN);
}

float caught(float p_mass, float p_speed, float p_own_mass, float p_gravity) {
    if (p_mass <= 0.0f || p_own_mass <= 0.0f || p_speed <= 0.0f) return 0.0f;
    const float impulse = p_mass * p_own_mass / (p_mass + p_own_mass) * p_speed;
    return shove(impulse / ARMS_GIVE, ARMS_GIVE, 1.0f, p_own_mass, p_gravity) / p_own_mass;
}

} // namespace vivid_strike
