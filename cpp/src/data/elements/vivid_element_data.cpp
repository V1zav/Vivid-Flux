#include "vivid_element_data.h"
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividElementData::VividElementData() {}

VividElementData::~VividElementData() {}

void VividElementData::set_albedo_color(const Color &p_color) {
    albedo_color = p_color;
}

Color VividElementData::get_albedo_color() const {
    return albedo_color;
}

void VividElementData::set_emission_strength(float p_strength) {
    emission_strength = p_strength;
}

float VividElementData::get_emission_strength() const {
    return emission_strength;
}

void VividElementData::set_rotation_speed(float p_speed) {
    rotation_speed = p_speed;
}

float VividElementData::get_rotation_speed() const {
    return rotation_speed;
}

void VividElementData::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_element_name"), &VividElementData::get_element_name);
    ClassDB::bind_method(D_METHOD("set_element_name", "p_name"), &VividElementData::set_element_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "element_name"), "set_element_name", "get_element_name");

    ClassDB::bind_method(D_METHOD("get_beam_gravity"), &VividElementData::get_beam_gravity);
    ClassDB::bind_method(D_METHOD("set_beam_gravity", "p_g"), &VividElementData::set_beam_gravity);
    ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "beam_gravity"), "set_beam_gravity", "get_beam_gravity");

    ClassDB::bind_method(D_METHOD("get_albedo_color"), &VividElementData::get_albedo_color);
    ClassDB::bind_method(D_METHOD("set_albedo_color", "p_color"), &VividElementData::set_albedo_color);
    ADD_PROPERTY(PropertyInfo(Variant::COLOR, "albedo_color"), "set_albedo_color", "get_albedo_color");

    ClassDB::bind_method(D_METHOD("get_emission_strength"), &VividElementData::get_emission_strength);
    ClassDB::bind_method(D_METHOD("set_emission_strength", "p_strength"), &VividElementData::set_emission_strength);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "emission_strength", PROPERTY_HINT_RANGE, "0.0,10.0,0.1"), "set_emission_strength", "get_emission_strength");

    ClassDB::bind_method(D_METHOD("get_rotation_speed"), &VividElementData::get_rotation_speed);
    ClassDB::bind_method(D_METHOD("set_rotation_speed", "p_speed"), &VividElementData::set_rotation_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "rotation_speed", PROPERTY_HINT_RANGE, "0.0,20.0,0.1"), "set_rotation_speed", "get_rotation_speed");

    ADD_GROUP("Optics", "optic_");
    ClassDB::bind_method(D_METHOD("get_optic_rule"), &VividElementData::get_optic_rule);
    ClassDB::bind_method(D_METHOD("set_optic_rule", "p_rule"), &VividElementData::set_optic_rule);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "optic_rule", PROPERTY_HINT_ENUM, "Block,Reflect,Split,Bend,Ignite"), "set_optic_rule", "get_optic_rule");
    ClassDB::bind_method(D_METHOD("get_optic_angle"), &VividElementData::get_optic_angle);
    ClassDB::bind_method(D_METHOD("set_optic_angle", "p_degrees"), &VividElementData::set_optic_angle);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "optic_angle", PROPERTY_HINT_RANGE, "0,90,0.5"), "set_optic_angle", "get_optic_angle");
    ClassDB::bind_method(D_METHOD("get_optic_gain"), &VividElementData::get_optic_gain);
    ClassDB::bind_method(D_METHOD("set_optic_gain", "p_gain"), &VividElementData::set_optic_gain);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "optic_gain", PROPERTY_HINT_RANGE, "0,3,0.05"), "set_optic_gain", "get_optic_gain");

    BIND_ENUM_CONSTANT(OPTIC_BLOCK);
    BIND_ENUM_CONSTANT(OPTIC_REFLECT);
    BIND_ENUM_CONSTANT(OPTIC_SPLIT);
    BIND_ENUM_CONSTANT(OPTIC_BEND);
    BIND_ENUM_CONSTANT(OPTIC_IGNITE);
}