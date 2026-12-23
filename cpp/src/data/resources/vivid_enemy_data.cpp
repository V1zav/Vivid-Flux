#include "vivid_enemy_data.h"

#include <godot_cpp/core/class_db.hpp>

using namespace godot;

void VividEnemyData::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_display_name", "p_v"), &VividEnemyData::set_display_name);
    ClassDB::bind_method(D_METHOD("get_display_name"), &VividEnemyData::get_display_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "display_name"), "set_display_name", "get_display_name");
    ClassDB::bind_method(D_METHOD("set_body", "p_v"), &VividEnemyData::set_body);
    ClassDB::bind_method(D_METHOD("get_body"), &VividEnemyData::get_body);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "body", PROPERTY_HINT_RESOURCE_TYPE, "PackedScene"), "set_body", "get_body");
    ClassDB::bind_method(D_METHOD("set_element", "p_v"), &VividEnemyData::set_element);
    ClassDB::bind_method(D_METHOD("get_element"), &VividEnemyData::get_element);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "element", PROPERTY_HINT_RESOURCE_TYPE, "VividElementData"), "set_element", "get_element");
    ClassDB::bind_method(D_METHOD("set_threat", "p_v"), &VividEnemyData::set_threat);
    ClassDB::bind_method(D_METHOD("get_threat"), &VividEnemyData::get_threat);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "threat", PROPERTY_HINT_RANGE, "1,50,1"), "set_threat", "get_threat");
    ClassDB::bind_method(D_METHOD("set_max_hp", "p_v"), &VividEnemyData::set_max_hp);
    ClassDB::bind_method(D_METHOD("get_max_hp"), &VividEnemyData::get_max_hp);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "max_hp", PROPERTY_HINT_RANGE, "1,2000,1,or_greater"), "set_max_hp", "get_max_hp");
    ClassDB::bind_method(D_METHOD("set_body_radius", "p_v"), &VividEnemyData::set_body_radius);
    ClassDB::bind_method(D_METHOD("get_body_radius"), &VividEnemyData::get_body_radius);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "body_radius", PROPERTY_HINT_RANGE, "0.1,3,0.05,suffix:m"), "set_body_radius", "get_body_radius");
    ClassDB::bind_method(D_METHOD("set_body_height", "p_v"), &VividEnemyData::set_body_height);
    ClassDB::bind_method(D_METHOD("get_body_height"), &VividEnemyData::get_body_height);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "body_height", PROPERTY_HINT_RANGE, "0.2,6,0.05,suffix:m"), "set_body_height", "get_body_height");
    ClassDB::bind_method(D_METHOD("set_move_speed", "p_v"), &VividEnemyData::set_move_speed);
    ClassDB::bind_method(D_METHOD("get_move_speed"), &VividEnemyData::get_move_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "move_speed", PROPERTY_HINT_RANGE, "0,30,0.1,suffix:m/s"), "set_move_speed", "get_move_speed");
    ClassDB::bind_method(D_METHOD("set_turn_speed", "p_v"), &VividEnemyData::set_turn_speed);
    ClassDB::bind_method(D_METHOD("get_turn_speed"), &VividEnemyData::get_turn_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "turn_speed", PROPERTY_HINT_RANGE, "30,2000,10,suffix:deg/s"), "set_turn_speed", "get_turn_speed");
    ClassDB::bind_method(D_METHOD("set_aggro_range", "p_v"), &VividEnemyData::set_aggro_range);
    ClassDB::bind_method(D_METHOD("get_aggro_range"), &VividEnemyData::get_aggro_range);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "aggro_range", PROPERTY_HINT_RANGE, "0,100,0.5,suffix:m"), "set_aggro_range", "get_aggro_range");
    ClassDB::bind_method(D_METHOD("set_leash_range", "p_v"), &VividEnemyData::set_leash_range);
    ClassDB::bind_method(D_METHOD("get_leash_range"), &VividEnemyData::get_leash_range);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "leash_range", PROPERTY_HINT_RANGE, "5,300,1,suffix:m"), "set_leash_range", "get_leash_range");
    ClassDB::bind_method(D_METHOD("set_alert_time", "p_v"), &VividEnemyData::set_alert_time);
    ClassDB::bind_method(D_METHOD("get_alert_time"), &VividEnemyData::get_alert_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "alert_time", PROPERTY_HINT_RANGE, "0,3,0.05,suffix:s"), "set_alert_time", "get_alert_time");
    ClassDB::bind_method(D_METHOD("set_attack_range", "p_v"), &VividEnemyData::set_attack_range);
    ClassDB::bind_method(D_METHOD("get_attack_range"), &VividEnemyData::get_attack_range);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "attack_range", PROPERTY_HINT_RANGE, "0.5,30,0.1,suffix:m"), "set_attack_range", "get_attack_range");
    ClassDB::bind_method(D_METHOD("set_telegraph_time", "p_v"), &VividEnemyData::set_telegraph_time);
    ClassDB::bind_method(D_METHOD("get_telegraph_time"), &VividEnemyData::get_telegraph_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "telegraph_time", PROPERTY_HINT_RANGE, "0.1,3,0.05,suffix:s"), "set_telegraph_time", "get_telegraph_time");
    ClassDB::bind_method(D_METHOD("set_lock_time", "p_v"), &VividEnemyData::set_lock_time);
    ClassDB::bind_method(D_METHOD("get_lock_time"), &VividEnemyData::get_lock_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lock_time", PROPERTY_HINT_RANGE, "0,1,0.05,suffix:s"), "set_lock_time", "get_lock_time");
    ClassDB::bind_method(D_METHOD("set_lunge_distance", "p_v"), &VividEnemyData::set_lunge_distance);
    ClassDB::bind_method(D_METHOD("get_lunge_distance"), &VividEnemyData::get_lunge_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lunge_distance", PROPERTY_HINT_RANGE, "0,20,0.1,suffix:m"), "set_lunge_distance", "get_lunge_distance");
    ClassDB::bind_method(D_METHOD("set_lunge_time", "p_v"), &VividEnemyData::set_lunge_time);
    ClassDB::bind_method(D_METHOD("get_lunge_time"), &VividEnemyData::get_lunge_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lunge_time", PROPERTY_HINT_RANGE, "0.05,1,0.01,suffix:s"), "set_lunge_time", "get_lunge_time");
    ClassDB::bind_method(D_METHOD("set_hit_radius", "p_v"), &VividEnemyData::set_hit_radius);
    ClassDB::bind_method(D_METHOD("get_hit_radius"), &VividEnemyData::get_hit_radius);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "hit_radius", PROPERTY_HINT_RANGE, "0.1,5,0.05,suffix:m"), "set_hit_radius", "get_hit_radius");
    ClassDB::bind_method(D_METHOD("set_attack_damage", "p_v"), &VividEnemyData::set_attack_damage);
    ClassDB::bind_method(D_METHOD("get_attack_damage"), &VividEnemyData::get_attack_damage);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "attack_damage", PROPERTY_HINT_RANGE, "0,200,1"), "set_attack_damage", "get_attack_damage");
    ClassDB::bind_method(D_METHOD("set_recovery_time", "p_v"), &VividEnemyData::set_recovery_time);
    ClassDB::bind_method(D_METHOD("get_recovery_time"), &VividEnemyData::get_recovery_time);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "recovery_time", PROPERTY_HINT_RANGE, "0,5,0.05,suffix:s"), "set_recovery_time", "get_recovery_time");
    ClassDB::bind_method(D_METHOD("set_punish_scale", "p_v"), &VividEnemyData::set_punish_scale);
    ClassDB::bind_method(D_METHOD("get_punish_scale"), &VividEnemyData::get_punish_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "punish_scale", PROPERTY_HINT_RANGE, "1,5,0.1"), "set_punish_scale", "get_punish_scale");
    ClassDB::bind_method(D_METHOD("set_attack_cooldown", "p_v"), &VividEnemyData::set_attack_cooldown);
    ClassDB::bind_method(D_METHOD("get_attack_cooldown"), &VividEnemyData::get_attack_cooldown);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "attack_cooldown", PROPERTY_HINT_RANGE, "0,10,0.1,suffix:s"), "set_attack_cooldown", "get_attack_cooldown");
}
