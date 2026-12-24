#ifndef VIVID_ENEMY_H
#define VIVID_ENEMY_H

#include "../../data/resources/vivid_enemy_data.h"

#include <godot_cpp/classes/character_body3d.hpp>

#include <vector>

namespace godot {

class CollisionShape3D;
class Node3D;
class VividEnemyDirector;
class VividTerrainManager;

// VividEnemy — a melee enemy. One contract for every kind (VISION 5):
//   IDLE -> ALERT (noticed) -> CHASE -> TELEGRAPH -> ATTACK (lunge) -> RECOVERY (punish window)
// What kind it is comes from VividEnemyData; how it looks, from data.body, which only listens to
// state_changed / damaged / died. Without data it is a plain capsule with default numbers.
//
// Near the player it is a physics body. Farther away there is no ground collider (voxel chunks
// only), so it walks on VividTerrainManager::ground_height, thinking ten times a second (ENEMY-FAR).
// Without a terrain manager in the scene it is always a physics body.
//
// A VividEnemyDirector in the scene adds what needs a view of all enemies: attack turns, a shared
// way around obstacles, distance between neighbours, spawning. Everything works without it.
class VividEnemy : public CharacterBody3D {
    GDCLASS(VividEnemy, CharacterBody3D)

public:
    enum State { STATE_IDLE, STATE_ALERT, STATE_CHASE, STATE_TELEGRAPH, STATE_ATTACK, STATE_RECOVERY, STATE_DYING, STATE_ASLEEP,
        STATE_STAGGER, // pushed out of its stance: steps after its own weight
        STATE_DOWN };  // fell, lies, gets up
    enum Role {
        ROLE_GUARDIAN, // stands at its place and does not go far from it
        ROLE_PATROL,   // walks around its place
        ROLE_AMBUSH,   // lies still, notices late, attacks without a pause
    };

private:
    Ref<VividEnemyData> data; // may be null: see _kind()
    mutable Ref<VividEnemyData> plain;
    const VividEnemyData *_kind() const;

    // Copied from the data when it is set; a scene may then change them for one enemy.
    float max_hp = 30.0f;
    float move_speed = 3.5f;
    float aggro_range = 18.0f;
    float attack_damage = 15.0f;
    bool enable_attack = true; // false: a dummy, stands and takes hits
    int role = ROLE_GUARDIAN;

    float hp = 30.0f;
    int state = STATE_IDLE;
    float state_timer = 0.0f;
    float cooldown = 0.0f;
    bool did_hit = false;

    Vector3 home;
    Vector3 wander;             // PATROL: where it is walking now
    float wander_timer = 0.0f;
    bool going_home = false;    // lost the player: does not notice it again until it is back
    uint32_t dice = 1;
    float _roll();              // 0..1

    uint64_t player_id = 0;     // looked up by group every think; resolved again at each use
    uint64_t director_id = 0;
    bool pooled = false;        // belongs to a director: it is put to sleep, not freed
    int tick = 0;

    // Motion. `up` is against the pull, `heading` is planar to it.
    Vector3 up = Vector3(0, 1, 0);
    Vector3 heading = Vector3(0, 0, -1);
    Vector3 stream; // what the water added to its velocity in the last step
    Vector3 wish;               // planar velocity it wants
    Vector3 last_way;
    float stuck_time = 0.0f;
    float air_time = 0.0f;
    float travel = 0.0f;        // metres walked: drives the gait of the body
    bool far_mode = false;

    // PUSH: what blows and shoves gave it and its feet have not taken back yet (vivid_strike, COMBAT 8). Pushes add up.
    Vector3 reel;               // m/s
    Vector3 press;              // m/s2 of a shove that still goes on ..
    float press_time = 0.0f;    // .. for so long
    void _reel(float p_delta, float p_gravity);

    // The body is drawn between two poses (physics is 60 Hz, far enemies move at 10 Hz).
    struct Part { CollisionShape3D *node; float half, radius; }; // a capsule along the y of its node
    std::vector<Part> parts;    // the body brings areas in its own shape for blows (layer HITBOX); valid while in the tree
    Node3D *body = nullptr;     // child, valid while in the tree
    Transform3D pose_from, pose_to;
    uint64_t pose_tick = 0;
    int pose_ticks = 1;
    bool pose_drawn = false;
    void _set_pose(const Transform3D &p_to, int p_ticks, bool p_jump = false);

    Node3D *_player() const;
    VividEnemyDirector *_director() const;
    VividTerrainManager *_terrain() const;
    Vector3 _centre() const;
    bool _ray(const Vector3 &p_from, const Vector3 &p_to, Vector3 &r_at, Vector3 &r_normal) const;
    bool _sees(const Node3D *p_player) const;
    // Close enough in 3D and nothing solid (terrain, conjured wall) between the two bodies.
    bool _can_reach(const Node3D *p_player, float p_range) const;

    void _enter(int p_state, float p_duration = 0.0f);
    void _build();
    void _think();
    void _think_idle(Node3D *p_player, float p_dist);
    void _think_chase(Node3D *p_player, const Vector3 &p_to, float p_dist);
    Vector3 _steer(const Vector3 &p_want) const;
    void _choose_mode(float p_dist);
    void _run_attack(Node3D *p_player, float p_delta);
    void _near_tick(float p_delta);
    void _far_step(float p_delta);
    void _turn(const Vector3 &p_to, float p_delta);
    void _face();

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividEnemy();
    ~VividEnemy();

    void _physics_process(double delta) override;
    void _process(double delta) override;

    void take_damage(float amount, Object *source);
    // A blow (N*s, at once) or a shove (the same over p_seconds); p_hurt takes hp. Returns vivid_strike::Balance.
    int take_strike(const Vector3 &p_impulse, float p_seconds, float p_hurt, Object *p_source);
    float brace_against(const Vector3 &p_from) const; // how ready it is for a push from there, see vivid_strike::shove
    float get_mass() const { return _kind()->get_mass(); }
    Vector3 get_reel() const { return reel; }
    float get_sway() const; // m: how far aside of its feet the push takes its weight
    // Where a blow from there would go: the nearest place inside the body, r_radius deep under the skin.
    Vector3 aim_point(const Vector3 &p_from, float &r_radius) const;
    bool can_be_struck() const { return hp > 0.0f && state != STATE_ASLEEP; } // the areas of a pooled or a dead one stay where they were
    bool has_hitbox() const { return !parts.empty(); }
    float get_hp() const { return hp; }
    float get_max_hp() const { return max_hp; }
    void set_max_hp(float v) { max_hp = v < 1.0f ? 1.0f : v; hp = max_hp; }

    void set_data(const Ref<VividEnemyData> &p_data);
    Ref<VividEnemyData> get_data() const { return data; }
    void set_enable_attack(bool v) { enable_attack = v; }
    bool get_enable_attack() const { return enable_attack; }
    void set_attack_damage(float v) { attack_damage = v; }
    float get_attack_damage() const { return attack_damage; }
    void set_aggro_range(float v) { aggro_range = v < 0.0f ? 0.0f : v; }
    float get_aggro_range() const { return aggro_range; }
    void set_move_speed(float v) { move_speed = v < 0.0f ? 0.0f : v; }
    float get_move_speed() const { return move_speed; }
    void set_role(int v) { role = v; }
    int get_role() const { return role; }

    int get_state() const { return state; }
    bool is_far() const { return far_mode; }
    float get_travel() const { return travel; }
    bool is_death_over() const { return state == STATE_DYING && state_timer <= 0.0f; }
    bool is_attacking() const { return state == STATE_TELEGRAPH || state == STATE_ATTACK; }

    void notice(); // the player is here: by its own eyes or from a neighbour

    // Pool (VividEnemyDirector): the same node lives many lives.
    void wake(const Vector3 &p_at, int p_role, VividEnemyDirector *p_director);
    void sleep();
};

} // namespace godot

VARIANT_ENUM_CAST(VividEnemy::State);
VARIANT_ENUM_CAST(VividEnemy::Role);

#endif // VIVID_ENEMY_H
