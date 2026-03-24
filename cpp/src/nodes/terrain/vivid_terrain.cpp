#include "vivid_terrain.h"
#include <godot_cpp/classes/surface_tool.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/material.hpp>

using namespace godot;

VividTerrain::VividTerrain() {
    mesh_instance = memnew(MeshInstance3D);
    add_child(mesh_instance);
}

VividTerrain::~VividTerrain() {}

void VividTerrain::set_biome_data(const Ref<VividBiomeData> p_data) {
    biome_data = p_data;
    generate_terrain();
}

void VividTerrain::set_terrain_material(const Ref<Material> p_material) {
    terrain_material = p_material;
    if (mesh_instance != nullptr) {
        mesh_instance->set_material_override(terrain_material);
    }
}

void VividTerrain::generate_terrain() {
    if (biome_data.is_null() || !is_inside_tree()) return;

    // 1. Подготовка SurfaceTool
    Ref<SurfaceTool> st;
    st.instantiate();
    st->begin(Mesh::PRIMITIVE_TRIANGLES);

    float step = mesh_size / (chunk_size - 1);

    // 2. Генерация вершин и UV
    for (int z = 0; z < chunk_size; z++) {
        for (int x = 0; x < chunk_size; x++) {
            float raw_y = biome_data->calculate_height(x, z);
            Vector3 pos(x * step, raw_y, z * step);
            pos += biome_data->calculate_vertex_offset(x * step, raw_y, z * step);

            st->set_uv(Vector2(x / (float)chunk_size, z / (float)chunk_size));
            st->add_vertex(pos);
        }
    }

    // 3. Генерация индексов (сетка треугольников)
    for (int z = 0; z < chunk_size - 1; z++) {
        for (int x = 0; x < chunk_size - 1; x++) {
            int i = z * chunk_size + x;
            st->add_index(i);
            st->add_index(i + 1);
            st->add_index(i + chunk_size);

            st->add_index(i + 1);
            st->add_index(i + chunk_size + 1);
            st->add_index(i + chunk_size);
        }
    }

    // 4. Очистка старых объектов коллизии
    for (int i = 0; i < get_child_count(); i++) {
        CollisionShape3D *old_shape = Object::cast_to<CollisionShape3D>(get_child(i));
        if (old_shape) {
            remove_child(old_shape);
            old_shape->queue_free();
        }
    }

    // 5. Завершение меша
    st->generate_normals();
    Ref<ArrayMesh> final_mesh = st->commit();
    mesh_instance->set_mesh(final_mesh);

    // Применяем материал, если он задан
    if (terrain_material.is_valid()) {
        mesh_instance->set_material_override(terrain_material);
    }

    // 6. Создание физической формы (коллизии)
    Ref<ConcavePolygonShape3D> shape;
    shape.instantiate();
    shape->set_faces(final_mesh->get_faces());

    CollisionShape3D *col_shape = memnew(CollisionShape3D);
    col_shape->set_shape(shape);
    add_child(col_shape);
}

void VividTerrain::_notification(int p_what) {
    if (p_what == NOTIFICATION_READY) {
        generate_terrain();
    }
}

void VividTerrain::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_biome_data"), &VividTerrain::get_biome_data);
    ClassDB::bind_method(D_METHOD("set_biome_data", "p_data"), &VividTerrain::set_biome_data);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "biome_data", PROPERTY_HINT_RESOURCE_TYPE, "VividBiomeData"), "set_biome_data", "get_biome_data");

    ClassDB::bind_method(D_METHOD("get_terrain_material"), &VividTerrain::get_terrain_material);
    ClassDB::bind_method(D_METHOD("set_terrain_material", "p_material"), &VividTerrain::set_terrain_material);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "terrain_material", PROPERTY_HINT_RESOURCE_TYPE, "Material"), "set_terrain_material", "get_terrain_material");
}