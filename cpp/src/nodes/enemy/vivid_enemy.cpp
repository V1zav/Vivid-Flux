#include "vivid_enemy.h"
#include "../../core/vivid_fluid.h"
#include "vivid_enemy_director.h"
#include "vivid_enemy_path.h"
#include "../combat/vivid_strike.h"
#include "../player/vivid_player.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/geometry3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <cmath>

using namespace godot;

namespace {

constexpr uint32_t SOLID = vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS;
constexpr int THINK_TICKS = 6;        // 10 Hz; enemies think on different ticks
constexpr float FAR_OUT = 48.0f;      // ENEMY-FAR: colliders reach at least full_voxel_distance chunks (64 m)
constexpr float FAR_IN = 40.0f;
constexpr float PLAYER_RADIUS = 0.5f;
constexpr float ACCEL = 45.0f;        // m/s2 along the ground
constexpr float BRAKE = 130.0f;       // m/s2, out of a lunge
constexpr float HEARING = 0.4f;       // share of aggro_range where walls do not hide the player
constexpr float DEATH_TIME = 0.7f;    // for the body to fall apart
constexpr float HOP_HEIGHT = 1.5f;    // it jumps over what is lower than this
constexpr float WANDER_RADIUS = 12.0f;
constexpr float STAGGER_TIME = 0.7f;  // until it stands again: three times what its pendulum needs (settle_rate)
constexpr float DOWN_TIME = 1.9f;     // falls, lies, gets up
constexpr float FAR_SLOPE = 1.2f;     // rise per metre a far enemy walks up (about 50 degrees)

Vector3 planar(const Vector3 &p_v, const Vector3 &p_up) { return p_v - p_up * p_v.dot(p_up); }

} // namespace

VividEnemy::VividEnemy() {
    // Found by the player's melee hitbox and beam; stands on terrain, blocked by conjured walls.
    set_collision_layer(vivid_layers::ENEMY);
    set_collision_mask(SOLID);
    set_floor_max_angle(Math::deg_to_rad(50.0f)); // = vivid_enemy_path::WALK_COS
}

VividEnemy::~VividEnemy() {}

void VividEnemy::_bind_methods() {
    ClassDB::bind_method(D_METHOD("take_damage", "amount", "source"), &VividEnemy::take_damage);
    ClassDB::bind_method(D_METHOD("take_strike", "impulse", "seconds", "hurt", "source"), &VividEnemy::take_strike);
    ClassDB::bind_method(D_METHOD("get_reel"), &VividEnemy::get_reel);
    ClassDB::bind_method(D_METHOD("get_sway"), &VividEnemy::get_sway);
    ClassDB::bind_method(D_METHOD("get_hp"), &VividEnemy::get_hp);
    ClassDB::bind_method(D_METHOD("get_state"), &VividEnemy::get_state);
    ClassDB::bind_method(D_METHOD("is_far"), &VividEnemy::is_far);
    ClassDB::bind_method(D_METHOD("get_travel"), &VividEnemy::get_travel);

    // First: setting it fills the properties below, which a scene may then override.
    ClassDB::bind_method(D_METHOD("set_data", "p_data"), &VividEnemy::set_data);
    ClassDB::bind_method(D_METHOD("get_data"), &VividEnemy::get_data);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "data", PROPERTY_HINT_RESOURCE_TYPE, "VividEnemyData"), "set_data", "get_data");

    ClassDB::bind_method(D_METHOD("get_max_hp"), &VividEnemy::get_max_hp);
    ClassDB::bind_method(D_METHOD("set_max_hp", "v"), &VividEnemy::set_max_hp);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "max_hp", PROPERTY_HINT_RANGE, "1,1000,1"), "set_max_hp", "get_max_hp");

    ClassDB::bind_method(D_METHOD("set_enable_attack", "v"), &VividEnemy::set_enable_attack);
    ClassDB::bind_method(D_METHOD("get_enable_attack"), &VividEnemy::get_enable_attack);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enable_attack"), "set_enable_attack", "get_enable_attack");

    ClassDB::bind_method(D_METHOD("set_attack_damage", "v"), &VividEnemy::set_attack_damage);
    ClassDB::bind_method(D_METHOD("get_attack_damage"), &VividEnemy::get_attack_damage);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "attack_damage", PROPERTY_HINT_RANGE, "0,200,1"), "set_attack_damage", "get_attack_damage");

    ClassDB::bind_method(D_METHOD("set_aggro_range", "v"), &VividEnemy::set_aggro_range);
    ClassDB::bind_method(D_METHOD("get_aggro_range"), &VividEnemy::get_aggro_range);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "aggro_range", PROPERTY_HINT_RANGE, "0,100,0.5"), "set_aggro_range", "get_aggro_range");

    ClassDB::bind_method(D_METHOD("set_move_speed", "v"), &VividEnemy::set_move_speed);
    ClassDB::bind_method(D_METHOD("get_move_speed"), &VividEnemy::get_move_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "move_speed", PROPERTY_HINT_RANGE, "0,20,0.1"), "set_move_speed", "get_move_speed");

    ClassDB::bind_method(D_METHOD("set_role", "v"), &VividEnemy::set_role);
    ClassDB::bind_method(D_METHOD("get_role"), &VividEnemy::get_role);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "role", PROPERTY_HINT_ENUM, "Guardian,Patrol,Ambush"), "set_role", "get_role");

    ADD_SIGNAL(MethodInfo("damaged", PropertyInfo(Variant::FLOAT, "amount"), PropertyInfo(Variant::FLOAT, "hp")));
    ADD_SIGNAL(MethodInfo("died"));
    // duration: how long the state lasts, 0 when it has no fixed end.
    ADD_SIGNAL(MethodInfo("state_changed", PropertyInfo(Variant::INT, "state"), PropertyInfo(Variant::FLOAT, "duration")));

    BIND_ENUM_CONSTANT(STATE_IDLE);
    BIND_ENUM_CONSTANT(STATE_ALERT);
    BIND_ENUM_CONSTANT(STATE_CHASE);
    BIND_ENUM_CONSTANT(STATE_TELEGRAPH);
    BIND_ENUM_CONSTANT(STATE_ATTACK);
    BIND_ENUM_CONSTANT(STATE_RECOVERY);
    BIND_ENUM_CONSTANT(STATE_DYING);
    BIND_ENUM_CONSTANT(STATE_ASLEEP);
    BIND_ENUM_CONSTANT(STATE_STAGGER);
    BIND_ENUM_CONSTANT(STATE_DOWN);
    BIND_ENUM_CONSTANT(ROLE_GUARDIAN);
    BIND_ENUM_CONSTANT(ROLE_PATROL);
    BIND_ENUM_CONSTANT(ROLE_AMBUSH);
}

const VividEnemyData *VividEnemy::_kind() const {
    if (data.is_valid()) return data.ptr();
    if (plain.is_null()) plain.instantiate();
    return plain.ptr();
}

void VividEnemy::set_data(const Ref<VividEnemyData> &p_data) {
    data = p_data;
    if (data.is_null()) return;
    set_max_hp(data->get_max_hp());
    move_speed = data->get_move_speed();
    aggro_range = data->get_aggro_range();
    attack_damage = data->get_attack_damage();
}

float VividEnemy::_roll() {
    dice = dice * 1664525u + 1013904223u;
    return (float)(dice >> 8) / (float)(1u << 24);
}

// ========================================================================
// LIFE: node set-up, pool, damage
// ========================================================================

void VividEnemy::_notification(int p_what) {
    if (p_what != NOTIFICATION_READY || Engine::get_singleton()->is_editor_hint()) return;
    dice = (uint32_t)(get_instance_id() * 2654435761u) | 1u;
    tick = (int)(_roll() * THINK_TICKS);
    if (state != STATE_ASLEEP) add_to_group("enemy"); // the minimap looks here
    _build();
    home = get_global_position();
    wander = home;
    heading = -get_global_transform().basis.get_column(2).normalized();
    _set_pose(get_global_transform(), 1, true);
}

// Shape and looks from the data. Children already in the scene are kept.
void VividEnemy::_build() {
    bool has_shape = false, has_mesh = false;
    const TypedArray<Node> kids = get_children();
    for (int i = 0; i < kids.size(); i++) {
        has_shape = has_shape || Object::cast_to<CollisionShape3D>(kids[i]);
        has_mesh = has_mesh || Object::cast_to<MeshInstance3D>(kids[i]);
    }
    const VividEnemyData *kind = _kind();
    // The plain capsule keeps the size of a person: spell tests aim at it.
    const float radius = data.is_valid() ? kind->get_body_radius() : 0.5f;
    const float height = MAX(data.is_valid() ? kind->get_body_height() : 1.8f, radius * 2.0f);
    if (!has_shape) {
        Ref<CapsuleShape3D> cap;
        cap.instantiate();
        cap->set_radius(radius);
        cap->set_height(height);
        CollisionShape3D *cs = memnew(CollisionShape3D);
        cs->set_shape(cap);
        cs->set_position(Vector3(0.0f, height * 0.5f, 0.0f));
        add_child(cs);
    }
    if (kind->get_body().is_valid()) {
        body = Object::cast_to<Node3D>(kind->get_body()->instantiate());
    } else if (!has_mesh) {
        Ref<CapsuleMesh> cm;
        cm.instantiate();
        cm->set_radius(radius);
        cm->set_height(height);
        Ref<StandardMaterial3D> mat;
        mat.instantiate();
        mat->set_albedo(kind->get_element().is_valid() ? kind->get_element()->get_albedo_color()
                                                       : Color(0.75f, 0.10f, 0.14f)); // crimson reads as "enemy"
        mat->set_roughness(0.7f);
        MeshInstance3D *mi = memnew(MeshInstance3D);
        mi->set_mesh(cm);
        mi->set_material_override(mat);
        mi->set_position(Vector3(0.0f, height * 0.5f, 0.0f));
        body = memnew(Node3D);
        body->add_child(mi);
    }
    if (body) {
        body->set_name("Body");
        add_child(body);
        const TypedArray<Node> areas = body->find_children("*", "Area3D", true, false);
        for (int i = 0; i < areas.size(); i++) {
            const TypedArray<Node> shapes = Object::cast_to<Node>(areas[i])->find_children("*", "CollisionShape3D", true, false);
            for (int k = 0; k < shapes.size(); k++) {
                CollisionShape3D *node = Object::cast_to<CollisionShape3D>(shapes[k]);
                const Ref<CapsuleShape3D> cap = node->get_shape();
                if (cap.is_valid()) parts.push_back({ node, MAX(0.0f, cap->get_height() * 0.5f - cap->get_radius()), cap->get_radius() });
                else VIVID_ERR("[ENEMY] a hitbox must be made of capsules: ", node->get_name());
            }
        }
    }
}

void VividEnemy::wake(const Vector3 &p_at, int p_role, VividEnemyDirector *p_director) {
    pooled = true;
    director_id = p_director->get_instance_id();
    role = p_role;
    hp = max_hp;
    cooldown = stuck_time = air_time = 0.0f;
    going_home = false;
    wish = last_way = reel = Vector3();
    press_time = 0.0f;
    up = Vector3(0, 1, 0);
    heading = Vector3(1, 0, 0).rotated(up, _roll() * (float)Math_TAU);
    set_velocity(Vector3());
    set_collision_layer(vivid_layers::ENEMY);
    set_global_position(p_at);
    home = wander = p_at;
    far_mode = _terrain() != nullptr; // no collider is promised here; _choose_mode finds out
    _face();
    _set_pose(get_global_transform(), 1, true);
    add_to_group("enemy");
    set_visible(true);
    set_process(true);
    set_physics_process(true);
    _enter(STATE_IDLE);
}

void VividEnemy::sleep() {
    pooled = true;
    if (is_in_group("enemy")) remove_from_group("enemy");
    set_collision_layer(vivid_layers::NONE);
    set_visible(false);
    set_process(false);
    set_physics_process(false);
    _enter(STATE_ASLEEP);
}

void VividEnemy::_enter(int p_state, float p_duration) {
    state = p_state;
    state_timer = p_duration;
    emit_signal("state_changed", p_state, p_duration);
}

void VividEnemy::take_damage(float amount, Object *source) {
    (void)source;
    if (amount <= 0.0f || hp <= 0.0f || state == STATE_ASLEEP) return;
    if (state == STATE_RECOVERY) amount *= _kind()->get_punish_scale();
    hp -= amount;
    emit_signal("damaged", amount, hp);
    VIVID_LOG("[ENEMY] Took ", amount, " dmg → HP ", hp);
    if (hp <= 0.0f) {
        set_collision_layer(vivid_layers::NONE);
        remove_from_group("enemy");
        wish = Vector3();
        _enter(STATE_DYING, DEATH_TIME);
        emit_signal("died");
        VIVID_LOG("[ENEMY] Died.");
        return;
    }
    if (enable_attack && state == STATE_IDLE) {
        going_home = false;
        _enter(STATE_CHASE);
        if (VividEnemyDirector *director = _director()) director->alarm(this);
    }
}

Vector3 VividEnemy::aim_point(const Vector3 &p_from, float &r_radius) const {
    r_radius = data.is_valid() ? data->get_body_radius() : 0.5f;
    const float height = data.is_valid() ? data->get_body_height() : 1.8f;
    const Vector3 feet = get_global_position();
    Vector3 best = Geometry3D::get_singleton()->get_closest_point_to_segment(p_from, feet + up * MIN(r_radius, height * 0.5f), feet + up * MAX(height - r_radius, height * 0.5f));
    float nearest = 1e9f;
    for (const Part &part : parts) {
        const Transform3D t = part.node->get_global_transform();
        const Vector3 end = t.basis.get_column(1).normalized() * part.half;
        const Vector3 at = Geometry3D::get_singleton()->get_closest_point_to_segment(p_from, t.origin - end, t.origin + end);
        const float away = at.distance_to(p_from) - part.radius;
        if (away >= nearest) continue;
        nearest = away;
        best = at;
        r_radius = part.radius;
    }
    return best;
}

float VividEnemy::get_sway() const {
    return reel.length() / vivid_strike::settle_rate(_kind()->get_centre_height(), get_gravity().length());
}

float VividEnemy::brace_against(const Vector3 &p_from) const {
    if (state == STATE_STAGGER || state == STATE_DOWN || state == STATE_RECOVERY || state == STATE_ATTACK) return 0.1f;
    const Vector3 to = planar(p_from - get_global_position(), up);
    if (to.length_squared() > 1e-4f && heading.dot(to.normalized()) < 0.3f) return 0.1f; // from behind, from the side
    return state == STATE_TELEGRAPH ? 1.0f : 0.5f;
}

int VividEnemy::take_strike(const Vector3 &p_impulse, float p_seconds, float p_hurt, Object *p_source) {
    using namespace vivid_strike;
    if (!can_be_struck()) return STANDS;
    const VividEnemyData *kind = _kind();
    const Vector3 gains = planar(p_impulse, up) / kind->get_mass(), all = reel + gains;
    const float speed = all.length();
    const Stance stance{ kind->get_centre_height(),
                         support_along(kind->get_support(), kind->get_support_side(), speed > 1e-4f ? heading.dot(all / speed) : 1.0f), kind->get_step() };
    const Balance ends = state == STATE_DOWN ? FALLS : balance(speed, stance, get_gravity().length());
    if (p_seconds > 0.0f) {
        press = gains / p_seconds;
        press_time = p_seconds;
    } else {
        reel = all;
    }
    take_damage(p_hurt, p_source);
    if (hp <= 0.0f || far_mode || state == STATE_DOWN) return ends;
    if (ends == STANDS) set_velocity(get_velocity() + (p_seconds > 0.0f ? Vector3() : gains)); // its feet take it back at once
    else _enter(ends == FALLS ? STATE_DOWN : STATE_STAGGER, ends == FALLS ? DOWN_TIME : STAGGER_TIME + p_seconds); // and whatever it was about to do is over
    return ends;
}

// The pendulum over the foot it put out: all the way it goes is the capture distance. Lying it slides.
void VividEnemy::_reel(float p_delta, float p_gravity) {
    if (press_time > 0.0f) {
        reel += press * MIN(p_delta, press_time);
        press_time -= p_delta;
    } else if (state == STATE_DOWN) {
        reel = reel.move_toward(Vector3(), vivid_strike::GRIP * p_gravity * p_delta);
    } else {
        reel *= std::exp(-vivid_strike::settle_rate(_kind()->get_centre_height(), p_gravity) * p_delta);
        if (reel.length_squared() < 1e-4f) reel = Vector3();
    }
}

void VividEnemy::notice() {
    if (state != STATE_IDLE || !enable_attack) return;
    going_home = false;
    if (role == ROLE_AMBUSH) _enter(STATE_CHASE);
    else _enter(STATE_ALERT, _kind()->get_alert_time());
}

// ========================================================================
// SENSES
// ========================================================================

Node3D *VividEnemy::_player() const {
    return Object::cast_to<Node3D>(ObjectDB::get_instance(player_id));
}

VividEnemyDirector *VividEnemy::_director() const {
    return Object::cast_to<VividEnemyDirector>(ObjectDB::get_instance(director_id));
}

VividTerrainManager *VividEnemy::_terrain() const {
    return Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
}

Vector3 VividEnemy::_centre() const {
    return get_global_position() + up * (data.is_valid() ? data->get_body_height() * 0.5f : 0.9f);
}

bool VividEnemy::_ray(const Vector3 &p_from, const Vector3 &p_to, Vector3 &r_at, Vector3 &r_normal) const {
    PhysicsDirectSpaceState3D *space = get_world_3d()->get_direct_space_state();
    if (!space) return false;
    const Dictionary hit = space->intersect_ray(PhysicsRayQueryParameters3D::create(p_from, p_to, SOLID));
    if (hit.is_empty()) return false;
    r_at = hit["position"];
    r_normal = hit["normal"];
    return true;
}

bool VividEnemy::_sees(const Node3D *p_player) const {
    Vector3 at, normal;
    return !_ray(_centre(), p_player->get_global_position(), at, normal);
}

bool VividEnemy::_can_reach(const Node3D *p_player, float p_range) const {
    return _centre().distance_to(p_player->get_global_position()) <= p_range && _sees(p_player);
}

// ========================================================================
// THOUGHT: ten times a second
// ========================================================================

void VividEnemy::_think() {
    wish = Vector3();
    if (!enable_attack) return;
    Node3D *player = Object::cast_to<Node3D>(get_tree()->get_first_node_in_group("player"));
    player_id = player ? player->get_instance_id() : 0;
    if (!_director()) {
        const Node *d = get_tree()->get_first_node_in_group("enemy_director");
        director_id = d ? d->get_instance_id() : 0;
    }
    const Vector3 to = player ? player->get_global_position() - _centre() : Vector3();
    const float dist = player ? to.length() : 1e9f;
    if (player) _choose_mode(dist);

    if (state == STATE_IDLE) _think_idle(player, dist);
    else if (state == STATE_CHASE) _think_chase(player, to, dist);
}

void VividEnemy::_think_idle(Node3D *p_player, float p_dist) {
    const float sight = role == ROLE_AMBUSH ? aggro_range * 0.5f : aggro_range;
    const Vector3 back = planar(home - get_global_position(), up);
    if (going_home && back.length() < 2.0f) going_home = false;
    if (p_player && !going_home && p_dist <= sight && (p_dist <= sight * HEARING || (!far_mode && _sees(p_player)))) {
        notice();
        if (VividEnemyDirector *director = _director()) director->alarm(this);
        return;
    }
    Vector3 goal = home;
    if (role == ROLE_PATROL && !going_home) {
        wander_timer -= THINK_TICKS / 60.0f;
        if (wander_timer <= 0.0f) {
            wander_timer = 3.0f + 5.0f * _roll();
            const float a = _roll() * (float)Math_TAU, r = WANDER_RADIUS * std::sqrt(_roll());
            wander = home + Vector3(std::cos(a) * r, 0.0f, std::sin(a) * r);
        }
        goal = wander;
    }
    const Vector3 way = planar(goal - get_global_position(), up);
    if (way.length() > 1.5f) wish = _steer(way.normalized()) * move_speed * (going_home ? 0.7f : 0.3f);
}

void VividEnemy::_think_chase(Node3D *p_player, const Vector3 &p_to, float p_dist) {
    const VividEnemyData *kind = _kind();
    const bool strayed = role == ROLE_GUARDIAN && home.distance_to(get_global_position()) > kind->get_leash_range() * 0.5f;
    if (!p_player || p_dist > kind->get_leash_range() || strayed) {
        going_home = true;
        _enter(STATE_IDLE);
        return;
    }
    VividEnemyDirector *director = _director();
    const float reach = kind->get_attack_range();
    const bool sees = !far_mode && _sees(p_player);
    const bool turn = cooldown <= 0.0f && (!director || director->has_attack_turn());
    if (turn && sees && p_dist <= reach && is_on_floor() && (!director || director->take_attack_turn(this))) {
        _enter(STATE_TELEGRAPH, kind->get_telegraph_time());
        return;
    }

    const Vector3 flat = planar(p_to, up);
    const float flat_dist = flat.length();
    if (flat_dist < 0.05f) return;
    const Vector3 straight = flat / flat_dist;
    // Whoever may attack comes into reach, the others wait in a ring behind them.
    const float ring = turn ? reach * 0.85f : reach + 2.0f;
    if (sees && flat_dist < ring + 1.0f && !(turn && p_dist > reach)) {
        const float side = (get_instance_id() & 2) ? 1.0f : -1.0f;
        const Vector3 around = up.cross(straight) * side + straight * CLAMP(flat_dist - ring, -1.0f, 1.0f);
        wish = _steer(around.normalized()) * move_speed * 0.5f;
        return;
    }
    Vector3 way = straight;
    if (!sees && !far_mode && director) director->way_to_player(get_global_position(), way);
    wish = _steer(way) * move_speed;
}

Vector3 VividEnemy::_steer(const Vector3 &p_want) const {
    const VividEnemyDirector *director = _director();
    const Vector3 apart = director ? planar(director->push_from_neighbours(this), up) : Vector3();
    if (far_mode) return (p_want + apart * 0.5f).normalized(); // _far_step looks at the slope itself
    const Vector3 knee = get_global_position() + up * 0.6f;
    const Vector3 hop = get_global_position() + up * HOP_HEIGHT;
    const float look = _kind()->get_body_radius() + 1.4f;
    return vivid_enemy_path::steer(p_want, apart, last_way, up, [&](const Vector3 &p_dir) {
        Vector3 at, normal;
        return _ray(knee, knee + p_dir * look, at, normal) && normal.dot(up) < vivid_enemy_path::WALK_COS &&
                _ray(hop, hop + p_dir * look, at, normal); // lower than that: it jumps (_near_tick)
    });
}

// ENEMY-FAR: a body needs a collider under it, and only the chunks around the player have one.
void VividEnemy::_choose_mode(float p_dist) {
    if (!far_mode) {
        const bool lost_ground = air_time > 1.5f && [&] {
            Vector3 at, normal;
            return !_ray(get_global_position() + up, get_global_position() - up * 80.0f, at, normal);
        }();
        if ((p_dist > FAR_OUT || lost_ground) && _terrain()) {
            far_mode = true;
            air_time = 0.0f;
            up = Vector3(0, 1, 0);
            if (state != STATE_IDLE && state != STATE_DYING) _enter(STATE_CHASE);
        }
        return;
    }
    if (p_dist > FAR_IN) return;
    const Vector3 at = get_global_position();
    Vector3 ground, normal;
    if (!_ray(at + Vector3(0, 2, 0), at - Vector3(0, 3, 0), ground, normal)) return;
    far_mode = false;
    set_velocity(Vector3());
    set_global_position(ground + Vector3(0, 0.02f, 0));
}

// ========================================================================
// BODY: every physics tick
// ========================================================================

void VividEnemy::_physics_process(double delta) {
    if (Engine::get_singleton()->is_editor_hint()) return;
    VIVID_PROF_SCOPE(ENEMIES);
    const float dt = (float)delta;
    tick++;
    if (state_timer > 0.0f) state_timer -= dt;
    if (cooldown > 0.0f) cooldown -= dt;

    if (state == STATE_DYING) {
        if (state_timer <= 0.0f && !pooled) queue_free(); // a pooled one is collected by its director
        return;
    }
    const bool thinks = tick % THINK_TICKS == 0;
    if (thinks) _think();
    if (far_mode) {
        if (state == STATE_ALERT && state_timer <= 0.0f) _enter(STATE_CHASE);
        if (thinks) _far_step(dt * THINK_TICKS);
        return;
    }
    if (state != STATE_IDLE && state != STATE_CHASE) _run_attack(_player(), dt);
    _near_tick(dt);
}

void VividEnemy::_run_attack(Node3D *p_player, float p_delta) {
    const VividEnemyData *kind = _kind();
    const Vector3 to = p_player ? planar(p_player->get_global_position() - get_global_position(), up) : heading;
    switch (state) {
        case STATE_ALERT:
            _turn(to, p_delta);
            if (state_timer <= 0.0f) _enter(STATE_CHASE);
            break;
        case STATE_TELEGRAPH:
            if (state_timer > kind->get_lock_time()) _turn(to, p_delta);
            if (state_timer <= 0.0f) {
                did_hit = false;
                _enter(STATE_ATTACK, kind->get_lunge_time());
            }
            break;
        case STATE_ATTACK:
            if (!did_hit && p_player && _can_reach(p_player, kind->get_hit_radius() + PLAYER_RADIUS)) {
                did_hit = true; // a dodge spends the lunge as well
                VividPlayer *player = Object::cast_to<VividPlayer>(p_player);
                const int end = player ? player->take_blow(attack_damage, kind->get_mass(), heading * (kind->get_lunge_distance() / kind->get_lunge_time()), this)
                                       : (int)VividPlayer::BLOW_DODGED;
                if (state != STATE_ATTACK) break; // turned aside it stumbles
                if (end != VividPlayer::BLOW_DODGED) { // she took its run: it stops in front of her, else it flies on past
                    state_timer = 0.0f;
                    set_velocity(up * get_velocity().dot(up));
                }
            }
            if (state_timer <= 0.0f) _enter(STATE_RECOVERY, kind->get_recovery_time());
            break;
        case STATE_STAGGER:
        case STATE_DOWN:
            if (state_timer <= 0.0f) _enter(enable_attack ? STATE_CHASE : STATE_IDLE);
            break;
        case STATE_RECOVERY:
            if (state_timer <= 0.0f) {
                cooldown = kind->get_attack_cooldown();
                _enter(STATE_CHASE);
            }
            break;
        default: break;
    }
}

void VividEnemy::_near_tick(float p_delta) {
    const bool still = state == STATE_IDLE && wish == Vector3() && reel == Vector3() && press_time <= 0.0f && air_time == 0.0f && get_velocity().length_squared() < 0.05f;
    if (still && tick % 10 != 0) return; // stands: looks now and then whether the ground is still there

    const Vector3 pull = get_gravity(); // world + any gravity zone (GRAVITY)
    if (pull.length_squared() > 0.25f) {
        const Vector3 want = -pull.normalized();
        const float angle = up.angle_to(want);
        if (angle > 0.01f) {
            const Vector3 axis = up.cross(want);
            up = up.rotated(axis.length_squared() > 1e-6f ? axis.normalized() : heading, MIN(angle, 8.0f * p_delta)).normalized();
            const Vector3 ahead = planar(heading, up);
            heading = ahead.length_squared() > 1e-4f ? ahead.normalized() : up.cross(Vector3(up.y, up.z, up.x)).normalized();
            set_up_direction(up);
        }
    }

    Vector3 v = get_velocity() - stream;
    float rise = v.dot(up);
    Vector3 along = v - up * rise;
    const bool floor = is_on_floor();
    rise = floor && rise <= 0.0f ? -0.1f : rise + pull.dot(up) * p_delta;
    air_time = floor ? 0.0f : air_time + p_delta;

    _reel(p_delta, pull.length());
    if (state == STATE_STAGGER || state == STATE_DOWN) {
        along = reel; // its own run is lost in the stumble
    } else if (state == STATE_ATTACK) {
        along = heading * (_kind()->get_lunge_distance() / _kind()->get_lunge_time());
    } else {
        const bool walks = state == STATE_IDLE || state == STATE_CHASE;
        along = along.move_toward(walks ? wish : Vector3(), (walks ? ACCEL : BRAKE) * p_delta);
        // Pushes into something it could jump over.
        const bool stuck = floor && wish.length() > 1.0f && along.length() < 0.3f * wish.length();
        stuck_time = stuck ? stuck_time + p_delta : 0.0f;
        if (stuck_time > 0.3f) {
            stuck_time = 0.0f;
            const Vector3 over = get_global_position() + up * HOP_HEIGHT;
            Vector3 at, normal;
            if (!_ray(over, over + wish.normalized() * 1.5f, at, normal)) {
                rise = std::sqrt(2.0f * pull.length() * (HOP_HEIGHT + 0.3f));
                along = wish;
            }
        }
        if (wish.length_squared() > 0.01f) {
            last_way = wish.normalized();
            // Waiting in the ring it walks sideways and keeps its eyes on the player.
            const Node3D *player = state == STATE_CHASE ? _player() : nullptr;
            const Vector3 to = player ? planar(player->get_global_position() - get_global_position(), up) : Vector3();
            _turn(player && to.length() < _kind()->get_attack_range() + 4.0f ? to : wish, p_delta);
        }
    }
    stream = Vector3();
    if (const VividTerrainManager *terrain = _terrain(); terrain && terrain->water && up.y > 0.7f) {
        const Vector3 feet = get_global_position();
        const VividWater::State water = terrain->water->at(feet);
        const float under = water.near ? vivid_fluid::sunk(water.level, feet.y, _kind()->get_body_height()) : 0.0f;
        if (under > 0.0f) { // it swims as well as anyone (WATER)
            if (!floor) rise += vivid_fluid::lift(pull.length(), under, vivid_fluid::BODY) * p_delta;
            rise = vivid_fluid::drag(rise, 3.0f * vivid_fluid::BODY_DRAG * under, p_delta);
            along = along.limit_length(move_speed * vivid_fluid::slowed(under));
            stream = water.flow * vivid_fluid::carried(under);
        }
    }
    set_velocity(along + stream + up * rise);
    move_and_slide();
    travel += planar(get_velocity(), up).length() * p_delta;
    _face();
    _set_pose(get_global_transform(), still ? 10 : 1);
}

// Walks on the height of the land, without physics.
void VividEnemy::_far_step(float p_delta) {
    const VividTerrainManager *terrain = _terrain();
    if (!terrain) {
        far_mode = false;
        return;
    }
    const Vector3 from = get_global_position();
    Vector3 to = from;
    const float step = wish.length() * p_delta;
    if (step > 0.001f) {
        for (const float turn : { 0.0f, 0.8f, -0.8f, 1.6f, -1.6f }) {
            const Vector3 way = wish.rotated(Vector3(0, 1, 0), turn) * p_delta;
            float h = terrain->ground_height(from.x + way.x, from.z + way.z);
            const vivid_hydrology::Water water = terrain->get_biome_data()->water_at(from.x + way.x, from.z + way.z);
            if (water.here) h = MAX(h, water.level - vivid_fluid::BODY * _kind()->get_body_height()); // swims
            if (h - from.y > step * FAR_SLOPE) continue;
            to = Vector3(from.x + way.x, h, from.z + way.z);
            heading = way.normalized();
            break;
        }
    }
    if (to == from) to.y = terrain->ground_height(from.x, from.z); // the land may have been cut
    travel += from.distance_to(to);
    if (to.is_equal_approx(from)) {
        if (pose_from != pose_to) _set_pose(pose_to, 1, true);
        return;
    }
    set_global_position(to);
    _face();
    _set_pose(get_global_transform(), THINK_TICKS);
}

void VividEnemy::_turn(const Vector3 &p_to, float p_delta) {
    if (p_to.length_squared() < 1e-4f) return;
    const Vector3 want = p_to.normalized();
    const float angle = heading.signed_angle_to(want, up);
    const float most = Math::deg_to_rad(_kind()->get_turn_speed()) * p_delta;
    heading = planar(heading.rotated(up, CLAMP(angle, -most, most)), up).normalized();
}

void VividEnemy::_face() {
    Transform3D t = get_global_transform();
    t.basis = Basis(heading.cross(up), up, -heading);
    set_global_transform(t);
}

void VividEnemy::_set_pose(const Transform3D &p_to, int p_ticks, bool p_jump) {
    pose_from = p_jump ? p_to : pose_to;
    pose_to = p_to;
    pose_ticks = p_ticks;
    pose_tick = Engine::get_singleton()->get_physics_frames();
    pose_drawn = false;
}

void VividEnemy::_process(double delta) {
    (void)delta;
    if (!body || pose_drawn) return;
    if (pose_from == pose_to) { // came to rest: the body stands exactly where the node is
        body->set_transform(Transform3D());
        pose_drawn = true;
        return;
    }
    const Engine *engine = Engine::get_singleton();
    const float t = ((float)(engine->get_physics_frames() - pose_tick) + (float)engine->get_physics_interpolation_fraction()) / pose_ticks;
    body->set_global_transform(pose_from.interpolate_with(pose_to, CLAMP(t, 0.0f, 1.0f)));
}
