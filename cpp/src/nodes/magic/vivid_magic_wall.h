#ifndef VIVID_MAGIC_WALL_H
#define VIVID_MAGIC_WALL_H

#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include "../../data/elements/vivid_element_data.h"
#include <godot_cpp/variant/vector3.hpp>

namespace godot {

// VividMagicWall — the second magic FORM: a short-lived static blocker (a "refraction wall" /
// ice wall) the player conjures for space control. It has a visible box mesh + box collision and
// self-frees after `lifetime`. Set size/element/lifetime BEFORE add_child (the mesh is built in
// NOTIFICATION_READY). Its element decides what it does to beams (vivid_beam_optics.h).
// Presentation is intentionally primitive (a tinted translucent box); real VFX/model land later.
class VividMagicWall : public StaticBody3D {
    GDCLASS(VividMagicWall, StaticBody3D)

private:
    Vector3 wall_size = Vector3(4.0f, 3.0f, 0.5f); // width (X) × height (Y) × thickness (Z=forward)
    float lifetime = 6.0f;
    Ref<VividElementData> element;
    MeshInstance3D *mesh_instance = nullptr;

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividMagicWall();
    ~VividMagicWall();

    void _process(double delta) override; // lifetime countdown → queue_free

    void set_wall_size(const Vector3 &s) { wall_size = s; }
    Vector3 get_wall_size() const { return wall_size; }
    void set_lifetime(float v) { lifetime = v; }
    float get_lifetime() const { return lifetime; }
    void set_element(const Ref<VividElementData> &p_element) { element = p_element; }
    Ref<VividElementData> get_element() const { return element; }
};

} // namespace godot

#endif // VIVID_MAGIC_WALL_H
