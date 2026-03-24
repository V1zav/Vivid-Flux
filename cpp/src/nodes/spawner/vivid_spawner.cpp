#include "vivid_spawner.h"
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

void VividSpawner::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_cube_scene"), &VividSpawner::get_cube_scene);
    ClassDB::bind_method(D_METHOD("set_cube_scene", "p_scene"), &VividSpawner::set_cube_scene);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "cube_scene", PROPERTY_HINT_RESOURCE_TYPE, "PackedScene"), "set_cube_scene", "get_cube_scene");

    ClassDB::bind_method(D_METHOD("get_count"), &VividSpawner::get_count);
    ClassDB::bind_method(D_METHOD("set_count", "p_count"), &VividSpawner::set_count);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "count"), "set_count", "get_count");

    ClassDB::bind_method(D_METHOD("get_radius"), &VividSpawner::get_radius);
    ClassDB::bind_method(D_METHOD("set_radius", "p_radius"), &VividSpawner::set_radius);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "radius"), "set_radius", "get_radius");
}

VividSpawner::VividSpawner() {}
VividSpawner::~VividSpawner() {}

void VividSpawner::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) return;
    if (cube_scene.is_null()) return;

    Ref<RandomNumberGenerator> rng;
    rng.instantiate();
    rng->randomize();

    // Получаем состояние физического мира
    World3D *world = get_world_3d().ptr();
    if (!world) return;
    PhysicsDirectSpaceState3D *space_state = world->get_direct_space_state();

    for (int i = 0; i < count; i++) {
        float angle = rng->randf_range(0, Math_TAU);
        float dist = rng->randf_range(0, radius);
        
        float spawn_x = cos(angle) * dist;
        float spawn_z = sin(angle) * dist;

        // Настройка луча: пускаем из поднебесья (100) до глубокого низа (-100)
        Vector3 ray_from(spawn_x, 100.0f, spawn_z);
        Vector3 ray_to(spawn_x, -100.0f, spawn_z);

        Ref<PhysicsRayQueryParameters3D> query = PhysicsRayQueryParameters3D::create(ray_from, ray_to);
        Dictionary result = space_state->intersect_ray(query);

        if (!result.is_empty()) {
            // Если луч во что-то попал (наш террейн), берем точку столкновения
            Vector3 hit_pos = result["position"];

            Node *instance = cube_scene->instantiate();
            Node3D *obj = Object::cast_to<Node3D>(instance);
            if (obj) {
                add_child(obj);
                obj->set_position(hit_pos);
                
                // Опционально: можно чуть приподнять куб, чтобы он не утопал в земле
                // obj->translate(Vector3(0, 0.5f, 0)); 
            }
        }
    }
}