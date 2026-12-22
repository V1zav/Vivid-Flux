#include "vivid_pickup.h"

#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include "../../core/vivid_log.h"

using namespace godot;

VividPickup::VividPickup() {}
VividPickup::~VividPickup() {}

void VividPickup::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_item_id", "id"), &VividPickup::set_item_id);
    ClassDB::bind_method(D_METHOD("get_item_id"), &VividPickup::get_item_id);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "item_id"), "set_item_id", "get_item_id");

    ClassDB::bind_method(D_METHOD("set_consume_on_pickup", "v"), &VividPickup::set_consume_on_pickup);
    ClassDB::bind_method(D_METHOD("get_consume_on_pickup"), &VividPickup::get_consume_on_pickup);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "consume_on_pickup"), "set_consume_on_pickup", "get_consume_on_pickup");

    ClassDB::bind_method(D_METHOD("on_player_interact", "player"), &VividPickup::on_player_interact);

    ADD_SIGNAL(MethodInfo("picked_up", PropertyInfo(Variant::STRING, "item_id")));
}

void VividPickup::_notification(int p_what) {
    // Convenience: if the scene didn't add a collision shape, give a bare node a small box so the
    // player's interact ray can hit it immediately in a test scene. Real pickups get proper
    // shapes/meshes in the scene.
    if (p_what == NOTIFICATION_READY) {
        if (Engine::get_singleton()->is_editor_hint()) return;
        add_to_group("pickup"); // the minimap looks here
        bool has_shape = false;
        TypedArray<Node> kids = get_children();
        for (int i = 0; i < kids.size(); i++) {
            if (Object::cast_to<CollisionShape3D>(kids[i])) { has_shape = true; break; }
        }
        if (!has_shape) {
            Ref<BoxShape3D> box;
            box.instantiate();
            box->set_size(Vector3(1.0f, 1.0f, 1.0f));
            CollisionShape3D *cs = memnew(CollisionShape3D);
            cs->set_shape(box);
            add_child(cs);
        }
    }
}

void VividPickup::on_player_interact(Object *player) {
    if (!player) return;
    if (player->has_method("pickup_run_item")) {
        player->call("pickup_run_item", item_id);
        emit_signal("picked_up", item_id);
        VIVID_LOG("[PICKUP] '", item_id, "' collected.");
        if (consume_on_pickup) {
            queue_free();
        }
    }
}
