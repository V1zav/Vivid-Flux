#ifndef VIVID_INVENTORY_COMPONENT_H
#define VIVID_INVENTORY_COMPONENT_H

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/array.hpp>
#include "../../data/resources/vivid_rune.h"

namespace godot {

class VividInventoryComponent : public Node {
    GDCLASS(VividInventoryComponent, Node)

private:
    Array runes; // Массив Ref<VividRune>

protected:
    static void _bind_methods();

public:
    VividInventoryComponent();
    ~VividInventoryComponent();

    void add_rune(const Ref<VividRune> &rune);
    void remove_rune(const Ref<VividRune> &rune);
    Array get_runes() const { return runes; }
    int get_rune_count() const { return runes.size(); }
    
    // Метод для получения руны по индексу
    Ref<VividRune> get_rune(int index) const;
    
    // Метод для очистки инвентаря
    void clear();
};

}

#endif