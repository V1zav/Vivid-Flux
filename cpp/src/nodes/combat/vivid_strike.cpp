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

} // namespace vivid_strike
