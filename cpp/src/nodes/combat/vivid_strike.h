#ifndef VIVID_STRIKE_H
#define VIVID_STRIKE_H

// A blow as physics (STRIKE, docs/design/COMBAT.md 7-8; sources: docs/tech/COMBAT_RESEARCH.md).
// Pure C++, no Godot types: SI units, speeds along the line of the blow, any thread. Whoever calls
// it owns the vectors, the bodies and what a crack means.
//
// There is no "damage": a collision gives the target speed (balance) and breaks it (crack). A shove
// is not a collision but a force held for a time, so it breaks nothing.
namespace vivid_strike {

constexpr float BOUNCE = 0.2f; // restitution of a limb against a body, a guess
constexpr float GRIP = 0.8f;   // of feet on the ground when the target braces, a guess

struct Contact {
    float impulse = 0.0f; // N*s given to the target; the attacker gets the same one back
    float speed = 0.0f;   // m/s the target gains
    float energy = 0.0f;  // J lost in the collision: what can break
    float force = 0.0f;   // N, mean over the contact
};

// Both bodies move along the blow: running in or hitting a body that jumps at you is stronger by itself.
inline float closing_speed(float p_limb, float p_attacker, float p_target) { return p_limb + p_attacker - p_target; }

// One-dimensional collision of the limb's effective mass with the target. Nothing if they part.
Contact collide(float p_limb_mass, float p_closing_speed, float p_contact_time, float p_target_mass);

// Part of the energy that becomes a crack in a surface that holds up to p_threshold newtons.
float crack(const Contact &p_contact, float p_threshold);

// Impulse of a shove. p_brace: 1 ready for it, 0.5 in a stance, 0.1 caught off guard.
float shove(float p_force, float p_time, float p_brace, float p_target_mass, float p_gravity);

// How a body stands. Metres, along the push.
struct Stance {
    float centre_height = 1.0f; // centre of mass above the ground
    float support = 0.12f;      // from under the centre to the edge of the feet
    float step = 0.7f;          // how much farther a foot can be put in time
};

enum Balance { STANDS, STEPS, FALLS };

// Capture point (Pratt): how far from under the centre a foot must land to stop this speed.
// p_speed is the whole speed of the centre, so pushes in a row add up.
float capture_distance(float p_speed, float p_centre_height, float p_gravity);
Balance balance(float p_speed, const Stance &p_stance, float p_gravity);

// Half the width of the feet along a push. They stand in an ellipse; p_along: cosine between the push and the body.
float support_along(float p_lengthwise, float p_sideways, float p_along);

// How fast the foot-high pendulum above comes to rest over the foot it put out: its speed goes as e^(-rate t),
// and all it still travels is the capture distance.
float settle_rate(float p_centre_height, float p_gravity);

// Speed of a body that goes p_distance in p_time, softly at both ends (the clips are drawn with the same step).
float step_speed(float p_distance, float p_time, float p_at);

// How far down the fighter bends from the waist, radians, for a limb that ends p_reach ahead and p_rise above
// the waist to come to a target p_target above it. Up nobody bends: the head and the chest of a person are in reach.
constexpr float WAIST = 1.0f;    // m above the ground
constexpr float MOST_BENT = 0.52f;
float bend_to(float p_reach, float p_rise, float p_target);

// A body of p_mass that flies at her at p_speed (COMBAT 10). Numbers of the two are fitted, not measured.
// Parried it is turned aside by a small angle; what it gets across its way, N*s. It cannot plan a foot for that.
constexpr float PARRY_TURN = 0.12f; // 7 degrees
float turned_aside(float p_mass, float p_speed);
// Caught on the arms it does not bounce, and the arms give way for so long; feet that stand ready hold what
// GRIP lets them. m/s she is left with.
constexpr float ARMS_GIVE = 0.25f;   // s
constexpr float BLOCK_PASSES = 0.25f; // of what the blow would have done
float caught(float p_mass, float p_speed, float p_own_mass, float p_gravity);

} // namespace vivid_strike

#endif // VIVID_STRIKE_H
