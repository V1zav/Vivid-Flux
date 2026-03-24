#include "vivid_flux_node.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/shader_material.hpp>

using namespace godot;

VividFluxNode::VividFluxNode() {}
VividFluxNode::~VividFluxNode() {}

void VividFluxNode::set_stability(double p_stability) { stability = p_stability; }
double VividFluxNode::get_stability() const { return stability; }

void VividFluxNode::set_element_data(const Ref<VividElementData> p_data) {
    element_data = p_data;
    // Обновляем визуал сразу, если узел уже в сцене
    update_visuals();
}

Ref<VividElementData> VividFluxNode::get_element_data() const { return element_data; }

void VividFluxNode::update_visuals() {
    if (element_data.is_null() || !is_inside_tree()) {
        return;
    }

    if (!cached_mesh) {
        cached_mesh = Object::cast_to<MeshInstance3D>(get_node_or_null("MeshInstance3D"));
    }

    if (cached_mesh) {
        Ref<ShaderMaterial> mat = cached_mesh->get_active_material(0);
        if (mat.is_valid()) {
            mat->set_shader_parameter("albedo_color", element_data->get_albedo_color());
            mat->set_shader_parameter("base_emission_strength", element_data->get_emission_strength());
        }
    }
}

void VividFluxNode::_process(double delta) {
    if (element_data.is_valid()) {
        // Вращение (легкая операция)
        double speed = element_data->get_rotation_speed();
        rotate_y(speed * stability * delta);
    }
}

void VividFluxNode::_notification(int p_what) {
    Node3D::_notification(p_what); 

    if (p_what == NOTIFICATION_EXIT_TREE) {
        cached_mesh = nullptr;
    }
}

void VividFluxNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_stability"), &VividFluxNode::get_stability);
    ClassDB::bind_method(D_METHOD("set_stability", "p_stability"), &VividFluxNode::set_stability);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "stability"), "set_stability", "get_stability");

    ClassDB::bind_method(D_METHOD("get_element_data"), &VividFluxNode::get_element_data);
    ClassDB::bind_method(D_METHOD("set_element_data", "p_data"), &VividFluxNode::set_element_data);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "element_data", PROPERTY_HINT_RESOURCE_TYPE, "VividElementData"), "set_element_data", "get_element_data");
}