#include "vivid_melee.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/variant/typed_array.hpp>

using namespace godot;

// A sensor Area3D in front of the body (chest height). It only DEALS damage during the active
// window; it monitors the enemy layer.
void VividMelee::setup() {
    move = ResourceLoader::get_singleton()->load("res://resources/moves/01_jab.tres");
    hitbox = memnew(Area3D);
    hitbox->set_name("MeleeHitbox");
    hitbox->set_collision_layer(vivid_layers::NONE); // не является телом-целью
    hitbox->set_collision_mask(vivid_layers::ENEMY); // sees enemies
    hitbox->set_monitoring(true);
    body.add_child(hitbox);
    hitbox->set_position(Vector3(0.0f, 1.0f, -1.2f)); // forward is -Z
    Ref<BoxShape3D> box;
    box.instantiate();
    box->set_size(Vector3(1.4f, 1.4f, 1.8f));
    CollisionShape3D *cs = memnew(CollisionShape3D);
    cs->set_shape(box);
    hitbox->add_child(cs);
}

bool VividMelee::start() {
    if (phase != IDLE || move.is_null()) return false; // no cancels for now; the input buffer queues it
    phase = STARTUP;
    timer = move->get_windup_time();
    return true;
}

void VividMelee::update(double delta) {
    if (phase == IDLE) return;
    timer -= (float)delta;
    switch (phase) {
        case STARTUP:
            if (timer <= 0.0f) { phase = ACTIVE; timer += move->get_strike_time(); hits.clear(); }
            break;
        case ACTIVE:
            _hit_overlapping();
            if (timer <= 0.0f) { phase = RECOVERY; timer += move->get_recovery_time(); }
            break;
        case RECOVERY:
            if (timer <= 0.0f) phase = IDLE;
            break;
        default: break;
    }
}

void VividMelee::_hit_overlapping() {
    if (!hitbox) return;
    TypedArray<Node3D> bodies = hitbox->get_overlapping_bodies();
    for (int i = 0; i < bodies.size(); i++) {
        Object *b = bodies[i]; // Variant → Object*
        if (!b) continue;
        uint64_t id = b->get_instance_id();
        if (hits.find(id) != hits.end()) continue; // once per target per swing
        if (b->has_method("take_damage")) {
            b->call("take_damage", damage, &body);
            hits.insert(id);
        }
    }
}
