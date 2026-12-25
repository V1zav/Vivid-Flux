#include "vivid_move.h"

#include <godot_cpp/core/class_db.hpp>

using namespace godot;

namespace {
const char *const POSITIONS = "Rush,Spring,Twist,Crouch,Close,Guard,Turned,Left wound"; // VividMove::Position
}

void VividMove::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_display_name", "p_v"), &VividMove::set_display_name);
    ClassDB::bind_method(D_METHOD("get_display_name"), &VividMove::get_display_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "display_name"), "set_display_name", "get_display_name");
    ClassDB::bind_method(D_METHOD("set_nature", "p_v"), &VividMove::set_nature);
    ClassDB::bind_method(D_METHOD("get_nature"), &VividMove::get_nature);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "nature", PROPERTY_HINT_ENUM, "Direct,Round,Light,Heavy"), "set_nature", "get_nature");
    ADD_GROUP("Input", "");
    ClassDB::bind_method(D_METHOD("set_action", "p_v"), &VividMove::set_action);
    ClassDB::bind_method(D_METHOD("get_action"), &VividMove::get_action);
    ADD_PROPERTY(PropertyInfo(Variant::STRING_NAME, "action"), "set_action", "get_action");
    ClassDB::bind_method(D_METHOD("set_chord", "p_v"), &VividMove::set_chord);
    ClassDB::bind_method(D_METHOD("get_chord"), &VividMove::get_chord);
    ADD_PROPERTY(PropertyInfo(Variant::STRING_NAME, "chord"), "set_chord", "get_chord");
    ClassDB::bind_method(D_METHOD("set_direction", "p_v"), &VividMove::set_direction);
    ClassDB::bind_method(D_METHOD("get_direction"), &VividMove::get_direction);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "direction", PROPERTY_HINT_ENUM, "None,Forward,Back,Side"), "set_direction", "get_direction");
    ClassDB::bind_method(D_METHOD("set_hold", "p_v"), &VividMove::set_hold);
    ClassDB::bind_method(D_METHOD("get_hold"), &VividMove::get_hold);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "hold"), "set_hold", "get_hold");
    ClassDB::bind_method(D_METHOD("set_from", "p_v"), &VividMove::set_from);
    ClassDB::bind_method(D_METHOD("get_from"), &VividMove::get_from);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "from", PROPERTY_HINT_FLAGS, POSITIONS), "set_from", "get_from");
    ClassDB::bind_method(D_METHOD("set_opens", "p_v"), &VividMove::set_opens);
    ClassDB::bind_method(D_METHOD("get_opens"), &VividMove::get_opens);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "opens", PROPERTY_HINT_FLAGS, POSITIONS), "set_opens", "get_opens");
    ClassDB::bind_method(D_METHOD("set_gives", "p_v"), &VividMove::set_gives);
    ClassDB::bind_method(D_METHOD("get_gives"), &VividMove::get_gives);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "gives", PROPERTY_HINT_FLAGS, POSITIONS), "set_gives", "get_gives");
    ClassDB::bind_method(D_METHOD("set_likes", "p_v"), &VividMove::set_likes);
    ClassDB::bind_method(D_METHOD("get_likes"), &VividMove::get_likes);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "likes", PROPERTY_HINT_FLAGS, POSITIONS), "set_likes", "get_likes");
    ADD_GROUP("Physics", "");
    ClassDB::bind_method(D_METHOD("set_mass", "p_v"), &VividMove::set_mass);
    ClassDB::bind_method(D_METHOD("get_mass"), &VividMove::get_mass);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "mass", PROPERTY_HINT_RANGE, "0,60,0.1,suffix:kg"), "set_mass", "get_mass");
    ClassDB::bind_method(D_METHOD("set_speed", "p_v"), &VividMove::set_speed);
    ClassDB::bind_method(D_METHOD("get_speed"), &VividMove::get_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "speed", PROPERTY_HINT_RANGE, "0,30,0.1,suffix:m/s"), "set_speed", "get_speed");
    ClassDB::bind_method(D_METHOD("set_contact_time", "p_v"), &VividMove::set_contact_time);
    ClassDB::bind_method(D_METHOD("get_contact_time"), &VividMove::get_contact_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "contact_time", PROPERTY_HINT_RANGE, "0.001,1,0.001,suffix:s"), "set_contact_time", "get_contact_time");
    ClassDB::bind_method(D_METHOD("set_push_force", "p_v"), &VividMove::set_push_force);
    ClassDB::bind_method(D_METHOD("get_push_force"), &VividMove::get_push_force);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "push_force", PROPERTY_HINT_RANGE, "0,2000,10,suffix:N"), "set_push_force", "get_push_force");
    ADD_GROUP("Motion", "");
    ClassDB::bind_method(D_METHOD("set_windup_time", "p_v"), &VividMove::set_windup_time);
    ClassDB::bind_method(D_METHOD("get_windup_time"), &VividMove::get_windup_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "windup_time", PROPERTY_HINT_RANGE, "0,2,0.01,suffix:s"), "set_windup_time", "get_windup_time");
    ClassDB::bind_method(D_METHOD("set_strike_time", "p_v"), &VividMove::set_strike_time);
    ClassDB::bind_method(D_METHOD("get_strike_time"), &VividMove::get_strike_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "strike_time", PROPERTY_HINT_RANGE, "0,2,0.01,suffix:s"), "set_strike_time", "get_strike_time");
    ClassDB::bind_method(D_METHOD("set_recovery_time", "p_v"), &VividMove::set_recovery_time);
    ClassDB::bind_method(D_METHOD("get_recovery_time"), &VividMove::get_recovery_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "recovery_time", PROPERTY_HINT_RANGE, "0,2,0.01,suffix:s"), "set_recovery_time", "get_recovery_time");
    ClassDB::bind_method(D_METHOD("set_clip", "p_v"), &VividMove::set_clip);
    ClassDB::bind_method(D_METHOD("get_clip"), &VividMove::get_clip);
    ADD_PROPERTY(PropertyInfo(Variant::STRING_NAME, "clip"), "set_clip", "get_clip");
    ClassDB::bind_method(D_METHOD("set_limb_path", "p_v"), &VividMove::set_limb_path);
    ClassDB::bind_method(D_METHOD("get_limb_path"), &VividMove::get_limb_path);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "limb_path", PROPERTY_HINT_RESOURCE_TYPE, "Curve3D"), "set_limb_path", "get_limb_path");
    ClassDB::bind_method(D_METHOD("set_limb_radius", "p_v"), &VividMove::set_limb_radius);
    ClassDB::bind_method(D_METHOD("get_limb_radius"), &VividMove::get_limb_radius);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "limb_radius", PROPERTY_HINT_RANGE, "0.01,1,0.01,suffix:m"), "set_limb_radius", "get_limb_radius");
    ClassDB::bind_method(D_METHOD("set_plants", "p_v"), &VividMove::set_plants);
    ClassDB::bind_method(D_METHOD("get_plants"), &VividMove::get_plants);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "plants"), "set_plants", "get_plants");
    ClassDB::bind_method(D_METHOD("set_step_distance", "p_v"), &VividMove::set_step_distance);
    ClassDB::bind_method(D_METHOD("get_step_distance"), &VividMove::get_step_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "step_distance", PROPERTY_HINT_RANGE, "-3,3,0.01,suffix:m"), "set_step_distance", "get_step_distance");
    ClassDB::bind_method(D_METHOD("set_step_time", "p_v"), &VividMove::set_step_time);
    ClassDB::bind_method(D_METHOD("get_step_time"), &VividMove::get_step_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "step_time", PROPERTY_HINT_RANGE, "0,2,0.01,suffix:s"), "set_step_time", "get_step_time");
}
