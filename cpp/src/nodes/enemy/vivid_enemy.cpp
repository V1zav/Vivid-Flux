#include "vivid_enemy.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include "../../core/vivid_log.h"

using namespace godot;

VividEnemy::VividEnemy() {
    hp = max_hp;
    // Found by the player's melee hitbox and beam; stands on terrain, blocked by conjured walls.
    set_collision_layer(vivid_layers::ENEMY);
    set_collision_mask(vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS);
}

VividEnemy::~VividEnemy() {}

void VividEnemy::_bind_methods() {
    ClassDB::bind_method(D_METHOD("take_damage", "amount", "source"), &VividEnemy::take_damage);
    ClassDB::bind_method(D_METHOD("get_hp"), &VividEnemy::get_hp);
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

    ADD_SIGNAL(MethodInfo("damaged", PropertyInfo(Variant::FLOAT, "amount"), PropertyInfo(Variant::FLOAT, "hp")));
    ADD_SIGNAL(MethodInfo("died"));
}

void VividEnemy::_notification(int p_what) {
    if (p_what == NOTIFICATION_READY) {
        if (Engine::get_singleton()->is_editor_hint()) return;
        add_to_group("enemy"); // the minimap looks here
        // Auto capsule so a bare node works in a test scene.
        bool has_shape = false;
        TypedArray<Node> kids = get_children();
        for (int i = 0; i < kids.size(); i++) {
            if (Object::cast_to<CollisionShape3D>(kids[i])) { has_shape = true; break; }
        }
        if (!has_shape) {
            Ref<CapsuleShape3D> cap;
            cap.instantiate();
            cap->set_radius(0.5f);
            cap->set_height(1.8f);
            CollisionShape3D *cs = memnew(CollisionShape3D);
            cs->set_shape(cap);
            cs->set_position(Vector3(0.0f, 0.9f, 0.0f));
            add_child(cs);
        }

        // Visible body: a capsule mesh with a distinct (crimson) material so the enemy reads in the
        // world without collision debug. Real model/VFX land later (GDScript/scene).
        bool has_mesh = false;
        for (int i = 0; i < kids.size(); i++) {
            if (Object::cast_to<MeshInstance3D>(kids[i])) { has_mesh = true; break; }
        }
        if (!has_mesh) {
            Ref<CapsuleMesh> cm;
            cm.instantiate();
            cm->set_radius(0.5f);
            cm->set_height(1.8f);
            Ref<StandardMaterial3D> mat;
            mat.instantiate();
            mat->set_albedo(Color(0.75f, 0.10f, 0.14f)); // crimson — reads as "enemy"
            mat->set_metallic(0.0f);
            mat->set_roughness(0.7f);
            MeshInstance3D *mi = memnew(MeshInstance3D);
            mi->set_mesh(cm);
            mi->set_material_override(mat);
            mi->set_position(Vector3(0.0f, 0.9f, 0.0f));
            add_child(mi);
        }
    }
}

Node3D *VividEnemy::_find_player() const {
    return Object::cast_to<Node3D>(get_tree()->get_first_node_in_group("player"));
}

bool VividEnemy::_can_reach(const Node3D *p_player, float p_range) const {
    // Body centres: an enemy's origin is at its feet, the player's at the capsule centre.
    const Vector3 from = get_global_position() + Vector3(0.0f, 0.9f, 0.0f);
    const Vector3 to = p_player->get_global_position();
    if (from.distance_to(to) > p_range) return false;
    PhysicsDirectSpaceState3D *space = get_world_3d()->get_direct_space_state();
    if (!space) return false;
    return space->intersect_ray(PhysicsRayQueryParameters3D::create(from, to,
            vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS)).is_empty();
}

void VividEnemy::_physics_process(double delta) {
    if (Engine::get_singleton()->is_editor_hint()) return;

    Vector3 v = get_velocity();
    const Vector3 pull = get_gravity(); // world + any gravity zone (GRAVITY)
    if (!is_on_floor() || pull.y > 0.0f) v += pull * (float)delta;
    else if (v.y < 0.0f) v.y = -0.1f;

    // Approach: when active (enable_attack) and NOT committed to a swing, walk toward the player's
    // XZ if within aggro range and outside attack range. No navmesh — physics (terrain + magic
    // walls) blocks the path, which is exactly where the wall form earns its keep.
    float hx = 0.0f, hz = 0.0f;
    Node3D *player = enable_attack ? _find_player() : nullptr;
    if (player) {
        Vector3 to = player->get_global_position() - get_global_position();
        to.y = 0.0f;
        const float dist = to.length();
        const bool committed = (state == E_TELEGRAPH || state == E_ACTIVE);
        if (!committed && dist <= aggro_range && dist > attack_range * 0.9f) {
            hx = to.x / dist * move_speed;
            hz = to.z / dist * move_speed;
        }
    }
    v.x = hx;
    v.z = hz;
    set_velocity(v);
    move_and_slide();

    if (!player) return;

    if (state_timer > 0.0f) state_timer -= (float)delta;

    switch (state) {
        case E_IDLE:
            if (_can_reach(player, attack_range)) {
                state = E_TELEGRAPH; state_timer = telegraph_time;
                VIVID_LOG("[ENEMY] Telegraph — winding up.");
            }
            break;
        case E_TELEGRAPH:
            if (state_timer <= 0.0f) { state = E_ACTIVE; state_timer = active_time; did_hit = false; }
            break;
        case E_ACTIVE:
            if (!did_hit) {
                did_hit = true;
                bool invuln = player->has_method("is_invulnerable") ? (bool)player->call("is_invulnerable") : false;
                if (!invuln && _can_reach(player, attack_range * 1.25f) && player->has_method("take_damage")) {
                    player->call("take_damage", attack_damage, this);
                } else {
                    VIVID_LOG("[ENEMY] Attack whiffed (dodged / out of reach).");
                }
            }
            if (state_timer <= 0.0f) { state = E_COOLDOWN; state_timer = cooldown_time; }
            break;
        case E_COOLDOWN:
            if (state_timer <= 0.0f) state = E_IDLE;
            break;
        default: break;
    }
}

void VividEnemy::take_damage(float amount, Object *source) {
    (void)source;
    if (amount <= 0.0f || hp <= 0.0f) return; // already dead, waiting for queue_free
    hp -= amount;
    emit_signal("damaged", amount, hp);
    VIVID_LOG("[ENEMY] Took ", amount, " dmg → HP ", hp);
    if (hp <= 0.0f) {
        emit_signal("died");
        VIVID_LOG("[ENEMY] Died.");
        queue_free();
    }
}
