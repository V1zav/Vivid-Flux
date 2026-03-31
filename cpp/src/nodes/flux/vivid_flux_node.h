#ifndef VIVID_FLUX_NODE_H
#define VIVID_FLUX_NODE_H

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include "../../data/elements/vivid_element_data.h"

namespace godot {

class VividFluxNode : public Node3D {
    GDCLASS(VividFluxNode, Node3D)

private:
    double stability = 1.0;
    Ref<VividElementData> element_data;
    MeshInstance3D *cached_mesh = nullptr;

    void update_visuals();

protected:
    static void _bind_methods();

public:
    VividFluxNode();
    ~VividFluxNode();

    void set_stability(double p_stability);
    double get_stability() const;

    void set_element_data(const Ref<VividElementData> p_data);
    Ref<VividElementData> get_element_data() const;

    void _process(double delta) override;
    // Используем notification для очистки кэша при выходе из дерева
    void _notification(int p_what); 
};

}

#endif