#ifndef VIVID_ENEMY_DATA_H
#define VIVID_ENEMY_DATA_H

#include "../elements/vivid_element_data.h"

#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/string.hpp>

namespace godot {

// One kind of enemy as DATA (ENEMY-DATA, 2026-12-23): a new enemy with the same behaviour is a new
// .tres in res://resources/enemies/ and a body scene. The body is only looks: it listens to the
// signals of the VividEnemy above it, so a placeholder can be swapped for a real model.
class VividEnemyData : public Resource {
    GDCLASS(VividEnemyData, Resource)

    String display_name;
    Ref<PackedScene> body;          // empty = plain capsule
    Ref<VividElementData> element;  // a skin: colour now, damage type and weakness later (VISION 5)
    int threat = 1;                 // what it takes from VividEnemyDirector.threat_budget
    float max_hp = 30.0f;
    float body_radius = 0.45f;
    float body_height = 1.2f;
    // How it stands against a push (COMBAT 8): height of the centre of mass, from under it to the edge of the
    // feet along the body and across, how far a foot can be put out in time.
    float mass = 35.0f;
    float centre_height = 0.55f;
    float support = 0.3f;
    float support_side = 0.2f;
    float step = 0.5f;
    float move_speed = 3.5f;
    float turn_speed = 540.0f;
    float aggro_range = 18.0f; // notices the player: in sight, or closer than 0.4 of it
    float leash_range = 60.0f; // gives up when the player is farther than this
    float alert_time = 0.3f; // noticed the player, has not moved yet
    float attack_range = 2.6f; // starts the telegraph from here
    float telegraph_time = 0.5f; // the warning; its last lock_time no longer turns
    float lock_time = 0.15f;
    float lunge_distance = 1.5f;
    float lunge_time = 0.15f; // damage lands only inside it
    float hit_radius = 0.8f; // from the body's centre to the player's surface
    float attack_damage = 15.0f;
    float recovery_time = 1.2f; // the punish window: stands still
    float punish_scale = 1.5f; // damage taken inside the punish window is multiplied by this
    float attack_cooldown = 0.8f; // circles at least this long before the next attack

protected:
    static void _bind_methods();

public:
    void set_display_name(const String &p_v) { display_name = p_v; }
    String get_display_name() const { return display_name; }
    void set_body(const Ref<PackedScene> &p_v) { body = p_v; }
    Ref<PackedScene> get_body() const { return body; }
    void set_element(const Ref<VividElementData> &p_v) { element = p_v; }
    Ref<VividElementData> get_element() const { return element; }
    void set_threat(int p_v) { threat = p_v < 1 ? 1 : p_v; }
    int get_threat() const { return threat; }
    void set_max_hp(float p_v) { max_hp = p_v < 1.0f ? 1.0f : p_v; }
    float get_max_hp() const { return max_hp; }
    void set_body_radius(float p_v) { body_radius = p_v < 0.1f ? 0.1f : p_v; }
    float get_body_radius() const { return body_radius; }
    void set_body_height(float p_v) { body_height = p_v < 0.2f ? 0.2f : p_v; }
    float get_body_height() const { return body_height; }
    void set_mass(float p_v) { mass = p_v < 1.0f ? 1.0f : p_v; }
    float get_mass() const { return mass; }
    void set_centre_height(float p_v) { centre_height = p_v < 0.05f ? 0.05f : p_v; }
    float get_centre_height() const { return centre_height; }
    void set_support(float p_v) { support = p_v < 0.0f ? 0.0f : p_v; }
    float get_support() const { return support; }
    void set_support_side(float p_v) { support_side = p_v < 0.0f ? 0.0f : p_v; }
    float get_support_side() const { return support_side; }
    void set_step(float p_v) { step = p_v < 0.0f ? 0.0f : p_v; }
    float get_step() const { return step; }
    void set_move_speed(float p_v) { move_speed = p_v < 0.0f ? 0.0f : p_v; }
    float get_move_speed() const { return move_speed; }
    void set_turn_speed(float p_v) { turn_speed = p_v < 30.0f ? 30.0f : p_v; }
    float get_turn_speed() const { return turn_speed; }
    void set_aggro_range(float p_v) { aggro_range = p_v < 0.0f ? 0.0f : p_v; }
    float get_aggro_range() const { return aggro_range; }
    void set_leash_range(float p_v) { leash_range = p_v < 5.0f ? 5.0f : p_v; }
    float get_leash_range() const { return leash_range; }
    void set_alert_time(float p_v) { alert_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_alert_time() const { return alert_time; }
    void set_attack_range(float p_v) { attack_range = p_v < 0.5f ? 0.5f : p_v; }
    float get_attack_range() const { return attack_range; }
    void set_telegraph_time(float p_v) { telegraph_time = p_v < 0.1f ? 0.1f : p_v; }
    float get_telegraph_time() const { return telegraph_time; }
    void set_lock_time(float p_v) { lock_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_lock_time() const { return lock_time; }
    void set_lunge_distance(float p_v) { lunge_distance = p_v < 0.0f ? 0.0f : p_v; }
    float get_lunge_distance() const { return lunge_distance; }
    void set_lunge_time(float p_v) { lunge_time = p_v < 0.05f ? 0.05f : p_v; }
    float get_lunge_time() const { return lunge_time; }
    void set_hit_radius(float p_v) { hit_radius = p_v < 0.1f ? 0.1f : p_v; }
    float get_hit_radius() const { return hit_radius; }
    void set_attack_damage(float p_v) { attack_damage = p_v < 0.0f ? 0.0f : p_v; }
    float get_attack_damage() const { return attack_damage; }
    void set_recovery_time(float p_v) { recovery_time = p_v < 0.0f ? 0.0f : p_v; }
    float get_recovery_time() const { return recovery_time; }
    void set_punish_scale(float p_v) { punish_scale = p_v < 1.0f ? 1.0f : p_v; }
    float get_punish_scale() const { return punish_scale; }
    void set_attack_cooldown(float p_v) { attack_cooldown = p_v < 0.0f ? 0.0f : p_v; }
    float get_attack_cooldown() const { return attack_cooldown; }
};

} // namespace godot

#endif // VIVID_ENEMY_DATA_H
