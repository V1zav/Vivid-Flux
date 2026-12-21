#include "vivid_magic_wall.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividMagicWall::VividMagicWall() {
    set_collision_layer(vivid_layers::BARRIER); // player and enemies have it in their masks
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

    ClassDB::bind_method(D_METHOD("set_element", "p_element"), &VividMagicWall::set_element);
    ClassDB::bind_method(D_METHOD("get_element"), &VividMagicWall::get_element);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "element", PROPERTY_HINT_RESOURCE_TYPE, "VividElementData"), "set_element", "get_element");

    ADD_SIGNAL(MethodInfo("expired"));
}

void VividMagicWall::_notification(int p_what) {
    if (p_what == NOTIFICATION_READY) {
        if (Engine::get_singleton()->is_editor_hint()) return;

        // Visible box mesh, tinted by the element so its optical rule can be read at a glance.
        mesh_instance = memnew(MeshInstance3D);
        Ref<BoxMesh> bm;
        bm.instantiate();
        bm->set_size(wall_size);
        mesh_instance->set_mesh(bm);
        if (element.is_valid()) {
            Color tint = element->get_albedo_color();
            Ref<StandardMaterial3D> mat;
            mat.instantiate();
            mat->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
            mat->set_emission(tint);
            mat->set_emission_energy_multiplier(0.35f);
            tint.a = 0.45f;
            mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
            mat->set_albedo(tint);
            mesh_instance->set_material_override(mat);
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
