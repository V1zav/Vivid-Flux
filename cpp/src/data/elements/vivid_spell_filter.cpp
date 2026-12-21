#include "vivid_spell_filter.h"
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

void VividSpellFilter::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_filter_name", "p_value"), &VividSpellFilter::set_filter_name);
    ClassDB::bind_method(D_METHOD("get_filter_name"), &VividSpellFilter::get_filter_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "filter_name"), "set_filter_name", "get_filter_name");
    ClassDB::bind_method(D_METHOD("set_beam_count", "p_value"), &VividSpellFilter::set_beam_count);
    ClassDB::bind_method(D_METHOD("get_beam_count"), &VividSpellFilter::get_beam_count);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "beam_count", PROPERTY_HINT_RANGE, "1,9,1"), "set_beam_count", "get_beam_count");
    ClassDB::bind_method(D_METHOD("set_beam_spread", "p_value"), &VividSpellFilter::set_beam_spread);
    ClassDB::bind_method(D_METHOD("get_beam_spread"), &VividSpellFilter::get_beam_spread);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "beam_spread", PROPERTY_HINT_RANGE, "0,45,0.5"), "set_beam_spread", "get_beam_spread");
    ClassDB::bind_method(D_METHOD("set_damage_scale", "p_value"), &VividSpellFilter::set_damage_scale);
    ClassDB::bind_method(D_METHOD("get_damage_scale"), &VividSpellFilter::get_damage_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "damage_scale", PROPERTY_HINT_RANGE, "0,5,0.05"), "set_damage_scale", "get_damage_scale");
    ClassDB::bind_method(D_METHOD("set_range_scale", "p_value"), &VividSpellFilter::set_range_scale);
    ClassDB::bind_method(D_METHOD("get_range_scale"), &VividSpellFilter::get_range_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "range_scale", PROPERTY_HINT_RANGE, "0.1,5,0.05"), "set_range_scale", "get_range_scale");
    ClassDB::bind_method(D_METHOD("set_overload_scale", "p_value"), &VividSpellFilter::set_overload_scale);
    ClassDB::bind_method(D_METHOD("get_overload_scale"), &VividSpellFilter::get_overload_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "overload_scale", PROPERTY_HINT_RANGE, "0,5,0.05"), "set_overload_scale", "get_overload_scale");
    ClassDB::bind_method(D_METHOD("set_burn_radius", "p_value"), &VividSpellFilter::set_burn_radius);
    ClassDB::bind_method(D_METHOD("get_burn_radius"), &VividSpellFilter::get_burn_radius);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "burn_radius", PROPERTY_HINT_RANGE, "0,8,0.1"), "set_burn_radius", "get_burn_radius");
}
