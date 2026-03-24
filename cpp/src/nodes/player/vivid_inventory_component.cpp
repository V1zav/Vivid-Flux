#include "vivid_inventory_component.h"
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividInventoryComponent::VividInventoryComponent() {}

VividInventoryComponent::~VividInventoryComponent() {}

void VividInventoryComponent::add_rune(const Ref<VividRune> &rune) {
    if (rune.is_valid()) {
        runes.append(rune);
    }
}

void VividInventoryComponent::remove_rune(const Ref<VividRune> &rune) {
    if (rune.is_valid()) {
        runes.erase(rune);
    }
}

Ref<VividRune> VividInventoryComponent::get_rune(int index) const {
    if (index >= 0 && index < runes.size()) {
        return runes[index];
    }
    return nullptr;
}

void VividInventoryComponent::clear() {
    runes.clear();
}

void VividInventoryComponent::_bind_methods() {
    ClassDB::bind_method(D_METHOD("add_rune", "rune"), &VividInventoryComponent::add_rune);
    ClassDB::bind_method(D_METHOD("remove_rune", "rune"), &VividInventoryComponent::remove_rune);
    ClassDB::bind_method(D_METHOD("get_runes"), &VividInventoryComponent::get_runes);
    ClassDB::bind_method(D_METHOD("get_rune_count"), &VividInventoryComponent::get_rune_count);
    ClassDB::bind_method(D_METHOD("get_rune", "index"), &VividInventoryComponent::get_rune);
    ClassDB::bind_method(D_METHOD("clear"), &VividInventoryComponent::clear);
    
    // Указываем тип возвращаемого значения для get_runes
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "runes", PROPERTY_HINT_TYPE_STRING, "VividRune"), "", "get_runes");
}
