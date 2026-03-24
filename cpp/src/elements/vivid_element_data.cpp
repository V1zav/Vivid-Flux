#include "vivid_element_data.h"
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

void VividElementData::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_element_name"), &VividElementData::get_element_name);
    ClassDB::bind_method(D_METHOD("set_element_name", "p_name"), &VividElementData::set_element_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "element_name"), "set_element_name", "get_element_name");

    ClassDB::bind_method(D_METHOD("get_albedo_color"), &VividElementData::get_albedo_color);
    ClassDB::bind_method(D_METHOD("set_albedo_color", "p_color"), &VividElementData::set_albedo_color);
    ADD_PROPERTY(PropertyInfo(Variant::COLOR, "albedo_color"), "set_albedo_color", "get_albedo_color");

    ClassDB::bind_method(D_METHOD("get_rotation_speed"), &VividElementData::get_rotation_speed);
    ClassDB::bind_method(D_METHOD("set_rotation_speed", "p_speed"), &VividElementData::set_rotation_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "rotation_speed"), "set_rotation_speed", "get_rotation_speed");

    ClassDB::bind_method(D_METHOD("get_emission_strength"), &VividElementData::get_emission_strength);
    ClassDB::bind_method(D_METHOD("set_emission_strength", "p_strength"), &VividElementData::set_emission_strength);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "emission_strength", PROPERTY_HINT_RANGE, "0,100,0.1"), "set_emission_strength", "get_emission_strength");
}