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
}
