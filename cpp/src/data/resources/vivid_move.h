#ifndef VIVID_MOVE_H
#define VIVID_MOVE_H

#include <godot_cpp/classes/curve3d.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/string_name.hpp>

namespace godot {

// One move of a fighter as DATA (MOVES, docs/design/COMBAT.md 4): a new blow is a new .tres in
// res://resources/moves/. What it does to a body is counted by vivid_strike from mass, speed and
// contact time; its weight and cost come from the same numbers and are never written here.
class VividMove : public Resource {
    GDCLASS(VividMove, Resource)

public:
    enum Nature { DIRECT, ROUND, LIGHT, HEAVY };
    enum Direction { ANY_WAY, FORWARD, BACK, SIDE };
    // Where the last move left the body (COMBAT 3). Bits.
    enum Position { RUSH = 1, SPRING = 2, TWIST = 4, CROUCH = 8, CLOSE = 16, GUARD = 32, TURNED = 64,
                    LEFT_WOUND = 128 }; // goes with TWIST: the left side is the wound one, else the right

private:
    String display_name;
    int nature = DIRECT;          // Nature: which element it is native to
    StringName action = "attack"; // what is pressed (vivid_input)
    StringName chord;             // another action held down meanwhile: Shift+Q and the like. Empty = none
    int direction = ANY_WAY;      // Direction held with it
    bool hold = false;            // the button is held, not tapped
    int from = 0;                 // positions it can only start from; 0 = any
    int opens = 0;                // positions in which the button alone, with no direction, gives this move (COMBAT 3)
    int gives = 0;                // where it leaves the body
    int likes = 0;                // what makes it flow from the move before
    float mass = 2.0f;            // effective, behind the contact
    float speed = 7.0f;           // of the limb at the contact
    float contact_time = 0.012f;
    float push_force = 0.0f;      // above 0 it is a shove held for contact_time, not a blow
    // Its three moments, marked in the clip: the limb sets off, touches, is back.
    float windup_time = 0.12f;
    float strike_time = 0.08f;
    float recovery_time = 0.22f;
    StringName clip;              // of the body that shows it; empty = none yet
    // What strikes, 60 points a second from the moment it sets off: metres from the ground under the body,
    // -Z ahead. It goes on a little past the touch, for a target that stands farther (LIMB-PATH).
    Ref<Curve3D> limb_path;
    float limb_radius = 0.1f;
    bool plants = false;          // the feet are busy: the body stops for it, no matter what is pressed
    float step_distance = 0.0f;   // the body goes so far ahead ..
    float step_time = 0.0f;       // .. in so long from the beginning, softly at both ends

protected:
    static void _bind_methods();

public:
    void set_display_name(const String &p_v) { display_name = p_v; }
    String get_display_name() const { return display_name; }
    void set_nature(int p_v) { nature = p_v; }
    int get_nature() const { return nature; }
    void set_action(const StringName &p_v) { action = p_v; }
    StringName get_action() const { return action; }
    void set_chord(const StringName &p_v) { chord = p_v; }
    StringName get_chord() const { return chord; }
    void set_direction(int p_v) { direction = p_v; }
    int get_direction() const { return direction; }
    void set_hold(bool p_v) { hold = p_v; }
    bool get_hold() const { return hold; }
    void set_from(int p_v) { from = p_v; }
    int get_from() const { return from; }
    void set_opens(int p_v) { opens = p_v; }
    int get_opens() const { return opens; }
    void set_gives(int p_v) { gives = p_v; }
    int get_gives() const { return gives; }
    void set_likes(int p_v) { likes = p_v; }
    int get_likes() const { return likes; }
    void set_mass(float p_v) { mass = p_v < 0.0f ? 0.0f : p_v; }
    float get_mass() const { return mass; }
    void set_speed(float p_v) { speed = p_v < 0.0f ? 0.0f : p_v; }
    float get_speed() const { return speed; }
    void set_contact_time(float p_v) { contact_time = p_v < 0.001f ? 0.001f : p_v; }
    float get_contact_time() const { return contact_time; }
    void set_push_force(float p_v) { push_force = p_v < 0.0f ? 0.0f : p_v; }
    float get_push_force() const { return push_force; }
    void set_windup_time(float p_v) { windup_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_windup_time() const { return windup_time; }
    void set_strike_time(float p_v) { strike_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_strike_time() const { return strike_time; }
    void set_clip(const StringName &p_v) { clip = p_v; }
    StringName get_clip() const { return clip; }
    void set_recovery_time(float p_v) { recovery_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_recovery_time() const { return recovery_time; }
    void set_limb_path(const Ref<Curve3D> &p_v) { limb_path = p_v; }
    Ref<Curve3D> get_limb_path() const { return limb_path; }
    void set_limb_radius(float p_v) { limb_radius = p_v < 0.01f ? 0.01f : p_v; }
    float get_limb_radius() const { return limb_radius; }
    void set_plants(bool p_v) { plants = p_v; }
    bool get_plants() const { return plants; }
    void set_step_distance(float p_v) { step_distance = p_v; }
    float get_step_distance() const { return step_distance; }
    void set_step_time(float p_v) { step_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_step_time() const { return step_time; }
    bool is_shove() const { return push_force > 0.0f; }
};

} // namespace godot

#endif // VIVID_MOVE_H
