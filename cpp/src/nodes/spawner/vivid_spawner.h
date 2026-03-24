#ifndef VIVID_SPAWNER_H
#define VIVID_SPAWNER_H

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/packed_scene.hpp>

namespace godot {

class VividSpawner : public Node3D {
    GDCLASS(VividSpawner, Node3D)

private:
    Ref<PackedScene> cube_scene;
    int count = 10;
    float radius = 20.0f;

protected:
    static void _bind_methods();

public:
    VividSpawner();
    ~VividSpawner();

    void _ready() override;

    void set_cube_scene(const Ref<PackedScene> p_scene) { cube_scene = p_scene; }
    Ref<PackedScene> get_cube_scene() const { return cube_scene; }

    void set_count(int p_count) { count = p_count; }
    int get_count() const { return count; }

    void set_radius(float p_radius) { radius = p_radius; }
    float get_radius() const { return radius; }
};

}

#endif