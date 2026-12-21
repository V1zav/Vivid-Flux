#include "vivid_magic_wall.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividMagicWall::VividMagicWall() {
    // On the terrain layer (2) so both the player (mask 2) and enemies (mask 2) collide with it.
    set_collision_layer(vivid_layers::TERRAIN);
    set_collision_mask(vivid_layers::NONE);
}

VividMagicWall::~VividMagicWall() {}

void VividMagicWall::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_wall_size", "s"), &VividMagicWall::set_wall_size);
    ClassDB::bind_method(D_METHOD("get_wall_size"), &VividMagicWall::get_wall_size);
    ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "wall_size"), "set_wall_size", "get_wall_size");

    ClassDB::bind_method(D_METHOD("set_lifetime", "v"), &VividMagicWall::set_lifetime);
    ClassDB::bind_method(D_METHOD("get_lifetime"), &VividMagicWall::get_lifetime);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lifetime"), "set_lifetime", "get_lifetime");

    ClassDB::bind_method(D_METHOD("set_wall_material", "m"), &VividMagicWall::set_wall_material);

    ADD_SIGNAL(MethodInfo("expired"));
}

void VividMagicWall::_notification(int p_what) {
    if (p_what == NOTIFICATION_READY) {
        if (Engine::get_singleton()->is_editor_hint()) return;

        // Visible box mesh (borrow a material — the terrain material for now).
        mesh_instance = memnew(MeshInstance3D);
        Ref<BoxMesh> bm;
        bm.instantiate();
        bm->set_size(wall_size);
        mesh_instance->set_mesh(bm);
        if (wall_material.is_valid()) {
            mesh_instance->set_material_override(wall_material);
        }
        add_child(mesh_instance);

        // Matching box collision.
        Ref<BoxShape3D> bs;
        bs.instantiate();
        bs->set_size(wall_size);
        CollisionShape3D *cs = memnew(CollisionShape3D);
        cs->set_shape(bs);
        add_child(cs);
    }
}

void VividMagicWall::_process(double delta) {
    if (Engine::get_singleton()->is_editor_hint()) return;
    lifetime -= (float)delta;
    if (lifetime <= 0.0f) {
        emit_signal("expired");
        queue_free();
    }
}
