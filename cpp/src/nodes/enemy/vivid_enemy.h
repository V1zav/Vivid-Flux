#ifndef VIVID_ENEMY_H
#define VIVID_ENEMY_H

#include <godot_cpp/classes/character_body3d.hpp>

namespace godot {

class Node3D;

// VividEnemy — a primitive combat dummy (capsule). HP + take_damage + death→queue_free. Optionally
// a single telegraphed attack: when the player is in range it winds up (telegraph), then a short
// active window deals damage — which is negated if the player is dashing (is_invulnerable()).
// No pathing/AI yet (stands and gravity-drops onto terrain). Spectrum/element is a later skin.
class VividEnemy : public CharacterBody3D {
    GDCLASS(VividEnemy, CharacterBody3D)

private:
    float max_hp = 30.0f;
    float hp = 30.0f;
    float gravity = 9.8f;

    // Aggro / approach (no navmesh — just walk toward the player's XZ; terrain / magic walls block
    // it via physics). Enemy commits (stops moving) once it is winding up an attack.
    float aggro_range = 18.0f;
    float move_speed = 3.5f;

    // Attack (single telegraphed swing). enable_attack=false → pure passive dummy.
    bool enable_attack = true;
    float attack_range = 2.6f;
    float telegraph_time = 0.5f;   // readable wind-up — the window to dash/back off
    float active_time = 0.12f;     // when damage lands
    float cooldown_time = 1.2f;
    float attack_damage = 15.0f;

    enum EnemyState { E_IDLE, E_TELEGRAPH, E_ACTIVE, E_COOLDOWN };
    int state = E_IDLE;
    float state_timer = 0.0f;
    bool did_hit = false;

    Node3D *_find_player() const; // by group; looked up every tick, never cached (it may be freed)
    // Close enough in 3D and nothing solid (terrain, conjured wall) between the two bodies.
    bool _can_reach(const Node3D *p_player, float p_range) const;

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividEnemy();
    ~VividEnemy();

    void _physics_process(double delta) override;

    void take_damage(float amount, Object *source);
    float get_hp() const { return hp; }
    float get_max_hp() const { return max_hp; }
    void set_max_hp(float v) { max_hp = v < 1.0f ? 1.0f : v; hp = max_hp; }

    void set_enable_attack(bool v) { enable_attack = v; }
    bool get_enable_attack() const { return enable_attack; }
    void set_attack_damage(float v) { attack_damage = v; }
    float get_attack_damage() const { return attack_damage; }
    void set_aggro_range(float v) { aggro_range = v < 0.0f ? 0.0f : v; }
    float get_aggro_range() const { return aggro_range; }
    void set_move_speed(float v) { move_speed = v < 0.0f ? 0.0f : v; }
    float get_move_speed() const { return move_speed; }
};

} // namespace godot

#endif // VIVID_ENEMY_H
