#include "vivid_gravity_zone.h"
#include "../../core/vivid_physics_layers.h"
#include "../terrain/vivid_terrain_manager.h"

#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividGravityZone::VividGravityZone() {
    set_collision_layer(vivid_layers::NONE);
    set_collision_mask(vivid_layers::PLAYER | vivid_layers::ENEMY | vivid_layers::DEBRIS);
    set_gravity_space_override_mode(Area3D::SPACE_OVERRIDE_REPLACE);
    set_pull(Vector3(0.0f, 1.5f, 0.0f));
}

void VividGravityZone::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_pull", "p_pull"), &VividGravityZone::set_pull);
    ClassDB::bind_method(D_METHOD("get_pull"), &VividGravityZone::get_pull);
    // Stored by the inherited gravity / gravity_direction, so only shown in the editor.
    ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "pull", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_EDITOR), "set_pull", "get_pull");
    ClassDB::bind_method(D_METHOD("set_radius", "p_radius"), &VividGravityZone::set_radius);
    ClassDB::bind_method(D_METHOD("get_radius"), &VividGravityZone::get_radius);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "radius", PROPERTY_HINT_RANGE, "0.5,60,0.5"), "set_radius", "get_radius");
    ClassDB::bind_method(D_METHOD("set_lifetime", "p_seconds"), &VividGravityZone::set_lifetime);
    ClassDB::bind_method(D_METHOD("get_lifetime"), &VividGravityZone::get_lifetime);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lifetime", PROPERTY_HINT_RANGE, "0,120,0.5"), "set_lifetime", "get_lifetime");
}

void VividGravityZone::set_pull(const Vector3 &p_pull) {
    const float g = p_pull.length();
    set_gravity(g);
    set_gravity_direction(g > 0.0f ? p_pull / g : Vector3(0, -1, 0));
}

// Pieces of ground at rest are static, no area reaches them: they are let go when the zone comes, moves
// or goes.
void VividGravityZone::_tell_ground() {
    told = get_global_position();
    if (auto *terrain = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"))) terrain->pull_changed(told, radius);
}

void VividGravityZone::_notification(int p_what) {
    if (Engine::get_singleton()->is_editor_hint()) return;
    if (p_what == NOTIFICATION_READY) {
        set_notify_transform(true);
        add_to_group("gravity_zone"); // big blocks weigh how much of them is inside
    }
    if (p_what == NOTIFICATION_READY || p_what == NOTIFICATION_EXIT_TREE || (p_what == NOTIFICATION_TRANSFORM_CHANGED && is_node_ready() && told.distance_to(get_global_position()) > 0.5f)) _tell_ground();
}

void VividGravityZone::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) return;
    set_physics_process(lifetime > 0.0f);

    Ref<SphereShape3D> shape;
    shape.instantiate();
    shape->set_radius(radius);
    CollisionShape3D *cs = memnew(CollisionShape3D);
    cs->set_shape(shape);
    add_child(cs);

    Ref<SphereMesh> ball;
    ball.instantiate();
    ball->set_radius(radius);
    ball->set_height(radius * 2.0f);
    Ref<StandardMaterial3D> mat;
    mat.instantiate();
    mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
    mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
    mat->set_cull_mode(BaseMaterial3D::CULL_DISABLED); // seen from inside as well
    mat->set_albedo(Color(0.55f, 0.45f, 1.0f, 0.10f));
    MeshInstance3D *mi = memnew(MeshInstance3D);
    mi->set_mesh(ball);
    mi->set_material_override(mat);
    mi->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    add_child(mi);
}

void VividGravityZone::_physics_process(double delta) {
    lifetime -= (float)delta;
    if (lifetime <= 0.0f) queue_free();
}
