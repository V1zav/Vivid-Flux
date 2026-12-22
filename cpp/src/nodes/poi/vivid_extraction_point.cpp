#include "vivid_extraction_point.h"

#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include "../../core/vivid_log.h"

using namespace godot;

VividExtractionPoint::VividExtractionPoint() {}
VividExtractionPoint::~VividExtractionPoint() {}

void VividExtractionPoint::_bind_methods() {
    ClassDB::bind_method(D_METHOD("on_player_interact", "player"), &VividExtractionPoint::on_player_interact);
    ADD_SIGNAL(MethodInfo("extraction_used"));
}

void VividExtractionPoint::_notification(int p_what) {
    // Bare-node convenience shape (see VividPickup) so a test scene works without manual setup.
    if (p_what == NOTIFICATION_READY) {
        if (Engine::get_singleton()->is_editor_hint()) return;
        add_to_group("extraction"); // the minimap looks here
        bool has_shape = false;
        TypedArray<Node> kids = get_children();
        for (int i = 0; i < kids.size(); i++) {
            if (Object::cast_to<CollisionShape3D>(kids[i])) { has_shape = true; break; }
        }
        if (!has_shape) {
            Ref<BoxShape3D> box;
            box.instantiate();
            box->set_size(Vector3(2.0f, 3.0f, 2.0f));
            CollisionShape3D *cs = memnew(CollisionShape3D);
            cs->set_shape(box);
            add_child(cs);
        }
    }
}

void VividExtractionPoint::on_player_interact(Object *player) {
    if (!player) return;
    if (player->has_method("extract_run")) {
        emit_signal("extraction_used");
        VIVID_LOG("[EXTRACT] Player used the extraction point.");
        player->call("extract_run");
    }
}
