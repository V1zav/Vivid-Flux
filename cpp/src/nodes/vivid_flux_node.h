#ifndef VIVID_FLUX_NODE_H
#define VIVID_FLUX_NODE_H

#include <godot_cpp/classes/node3d.hpp>
#include "../elements/vivid_element_data.h"

namespace godot {

class VividFluxNode : public Node3D {
    GDCLASS(VividFluxNode, Node3D) // Магия Godot для связи

private:
    double stability = 1.0; // Та самая переменная
    Ref<VividElementData> element_data;

protected:
    static void _bind_methods(); // Тут мы свяжем C++ и интерфейс Godot

public:
    VividFluxNode();
    ~VividFluxNode();

    // Функции для изменения стабильности
    void set_stability(double p_stability);
    double get_stability() const;
    void _process(double delta) override;
    void set_element_data(const Ref<VividElementData> p_data);
    Ref<VividElementData> get_element_data() const;
};

}

#endif