#include "vivid_ground_material.h"

#include <godot_cpp/core/class_db.hpp>

using namespace godot;

void VividGroundMaterial::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_material_name", "p_v"), &VividGroundMaterial::set_material_name);
    ClassDB::bind_method(D_METHOD("get_material_name"), &VividGroundMaterial::get_material_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "material_name"), "set_material_name", "get_material_name");
    ClassDB::bind_method(D_METHOD("set_density", "p_v"), &VividGroundMaterial::set_density);
    ClassDB::bind_method(D_METHOD("get_density"), &VividGroundMaterial::get_density);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "density", PROPERTY_HINT_RANGE, "50,8000,10,suffix:kg/m3"), "set_density", "get_density");
    ClassDB::bind_method(D_METHOD("set_repose_angle", "p_v"), &VividGroundMaterial::set_repose_angle);
    ClassDB::bind_method(D_METHOD("get_repose_angle"), &VividGroundMaterial::get_repose_angle);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "repose_angle", PROPERTY_HINT_RANGE, "5,90,1,suffix:deg"), "set_repose_angle", "get_repose_angle");
    ClassDB::bind_method(D_METHOD("set_friction", "p_v"), &VividGroundMaterial::set_friction);
    ClassDB::bind_method(D_METHOD("get_friction"), &VividGroundMaterial::get_friction);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "friction", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_friction", "get_friction");
    ClassDB::bind_method(D_METHOD("set_bounce", "p_v"), &VividGroundMaterial::set_bounce);
    ClassDB::bind_method(D_METHOD("get_bounce"), &VividGroundMaterial::get_bounce);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "bounce", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_bounce", "get_bounce");
    ClassDB::bind_method(D_METHOD("set_gravity_scale", "p_v"), &VividGroundMaterial::set_gravity_scale);
    ClassDB::bind_method(D_METHOD("get_gravity_scale"), &VividGroundMaterial::get_gravity_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "gravity_scale", PROPERTY_HINT_RANGE, "-1,2,0.05"), "set_gravity_scale", "get_gravity_scale");
    ClassDB::bind_method(D_METHOD("set_softness", "p_v"), &VividGroundMaterial::set_softness);
    ClassDB::bind_method(D_METHOD("get_softness"), &VividGroundMaterial::get_softness);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "softness", PROPERTY_HINT_RANGE, "0,1,0.05"), "set_softness", "get_softness");
    ClassDB::bind_method(D_METHOD("set_merges", "p_v"), &VividGroundMaterial::set_merges);
    ClassDB::bind_method(D_METHOD("get_merges"), &VividGroundMaterial::get_merges);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "merges"), "set_merges", "get_merges");
    ClassDB::bind_method(D_METHOD("set_shard_size", "p_v"), &VividGroundMaterial::set_shard_size);
    ClassDB::bind_method(D_METHOD("get_shard_size"), &VividGroundMaterial::get_shard_size);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "shard_size", PROPERTY_HINT_RANGE, "0,20,0.5,suffix:m"), "set_shard_size", "get_shard_size");
    ClassDB::bind_method(D_METHOD("set_strength", "p_v"), &VividGroundMaterial::set_strength);
    ClassDB::bind_method(D_METHOD("get_strength"), &VividGroundMaterial::get_strength);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "strength", PROPERTY_HINT_RANGE, "0,20,0.01,or_greater,suffix:MPa"), "set_strength", "get_strength");
}
