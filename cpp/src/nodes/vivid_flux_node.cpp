#include "vivid_flux_node.h"
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividFluxNode::VividFluxNode() {}
VividFluxNode::~VividFluxNode() {}

void VividFluxNode::set_stability(double p_stability) {
    stability = p_stability;
}

double VividFluxNode::get_stability() const {
    return stability;
}

void VividFluxNode::_process(double delta) {
    if (element_data.is_valid()) {
        // Используем скорость из ресурса!
        double speed = element_data->get_rotation_speed();
        Vector3 rot = get_rotation();
        rot.y += speed * stability * delta;
        set_rotation(rot);
    }
}

// Связываем переменную с редактором Godot
void VividFluxNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_stability"), &VividFluxNode::get_stability);
    ClassDB::bind_method(D_METHOD("set_stability", "p_stability"), &VividFluxNode::set_stability);
    
    // После этой строки переменная появится в инспекторе Godot (справа)
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "stability"), "set_stability", "get_stability");
}

