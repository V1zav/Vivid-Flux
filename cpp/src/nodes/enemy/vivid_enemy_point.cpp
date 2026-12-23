#include "vivid_enemy_point.h"

#include <godot_cpp/core/class_db.hpp>

using namespace godot;

void VividEnemyPoint::_notification(int p_what) {
    if (p_what == NOTIFICATION_ENTER_TREE) add_to_group("enemy_point"); // the director looks here
}

void VividEnemyPoint::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_kind", "p_v"), &VividEnemyPoint::set_kind);
    ClassDB::bind_method(D_METHOD("get_kind"), &VividEnemyPoint::get_kind);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "kind", PROPERTY_HINT_RESOURCE_TYPE, "VividEnemyData"), "set_kind", "get_kind");
    ClassDB::bind_method(D_METHOD("set_count", "p_v"), &VividEnemyPoint::set_count);
    ClassDB::bind_method(D_METHOD("get_count"), &VividEnemyPoint::get_count);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "count", PROPERTY_HINT_RANGE, "1,20,1"), "set_count", "get_count");
    ClassDB::bind_method(D_METHOD("set_role", "p_v"), &VividEnemyPoint::set_role);
    ClassDB::bind_method(D_METHOD("get_role"), &VividEnemyPoint::get_role);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "role", PROPERTY_HINT_ENUM, "Guardian,Patrol,Ambush"), "set_role", "get_role");
}
