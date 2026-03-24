#include "vivid_rune.h"
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividRune::VividRune() {}

VividRune::~VividRune() {}

void VividRune::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_rune_name", "name"), &VividRune::set_rune_name);
    ClassDB::bind_method(D_METHOD("get_rune_name"), &VividRune::get_rune_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "rune_name"), "set_rune_name", "get_rune_name");

    ClassDB::bind_method(D_METHOD("set_type", "p_type"), &VividRune::set_type);
    ClassDB::bind_method(D_METHOD("get_type"), &VividRune::get_type);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "type", PROPERTY_HINT_ENUM, "Passive,Elemental"), "set_type", "get_type");

    ClassDB::bind_method(D_METHOD("set_frequency_color", "color"), &VividRune::set_frequency_color);
    ClassDB::bind_method(D_METHOD("get_frequency_color"), &VividRune::get_frequency_color);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "frequency_color", PROPERTY_HINT_ENUM, "Ash,Smoke,Silver,Gold,White"), "set_frequency_color", "get_frequency_color");

    ClassDB::bind_method(D_METHOD("set_power_multiplier", "multiplier"), &VividRune::set_power_multiplier);
    ClassDB::bind_method(D_METHOD("get_power_multiplier"), &VividRune::get_power_multiplier);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "power_multiplier", PROPERTY_HINT_RANGE, "0.1,5.0,0.1"), "set_power_multiplier", "get_power_multiplier");
}