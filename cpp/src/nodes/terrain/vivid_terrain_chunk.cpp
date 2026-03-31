#include "vivid_terrain_chunk.h"
#include "vivid_terrain_manager.h"
#include "vivid_sparse_voxel_chunk.h"
#include "../../data/resources/vivid_biome_data.h"
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/height_map_shape3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

// ===== КОНСТРУКТОР / ДЕСТРУКТОР =====
VividTerrainChunk::VividTerrainChunk() {
    mesh_instance = memnew(MeshInstance3D);
    add_child(mesh_instance);
}

VividTerrainChunk::~VividTerrainChunk() {}

// ===== BIND METHODS =====
void VividTerrainChunk::_bind_methods() {
    ClassDB::bind_method(D_METHOD("generate_chunk_optimized"), &VividTerrainChunk::generate_chunk_optimized);
    ClassDB::bind_method(D_METHOD("create_collision"), &VividTerrainChunk::create_collision);
    ClassDB::bind_method(D_METHOD("remove_collision"), &VividTerrainChunk::remove_collision);
    ClassDB::bind_method(D_METHOD("_log_mesh_ready", "surface_count"), &VividTerrainChunk::_log_mesh_ready);
    ClassDB::bind_method(D_METHOD("set_instance_shader_parameters"), &VividTerrainChunk::set_instance_shader_parameters);
    ClassDB::bind_method(D_METHOD("_finalize_chunk_generation", "p_mesh"), &VividTerrainChunk::_finalize_chunk_generation);
    ClassDB::bind_method(D_METHOD("set_chunk_coords", "p_coords"), &VividTerrainChunk::set_chunk_coords);
    ClassDB::bind_method(D_METHOD("get_chunk_coords"), &VividTerrainChunk::get_chunk_coords);
    ClassDB::bind_method(D_METHOD("set_lod_level", "p_level"), &VividTerrainChunk::set_lod_level);
    ClassDB::bind_method(D_METHOD("get_lod_level"), &VividTerrainChunk::get_lod_level);
}

// ===== SETTERS =====
void VividTerrainChunk::set_biome_data(const Ref<VividBiomeData> &p_data) {
    biome_data = p_data;
}

void VividTerrainChunk::set_chunk_size(int p_size) {
    chunk_size = p_size;
}

void VividTerrainChunk::set_material_override(const Ref<Material> p_material) {
    terrain_material_cache = p_material;
    if (mesh_instance) {
        mesh_instance->set_material_override(p_material);
        if (mesh_instance->get_mesh().is_valid()) {
            mesh_instance->set_surface_override_material(0, p_material);
        }
    }
}

void VividTerrainChunk::set_chunk_coords(const Vector2i &p_coords) {
    chunk_coords = p_coords;
    world_offset_x = (float)chunk_coords.x * chunk_size;
    world_offset_z = (float)chunk_coords.y * chunk_size;
}

// ========================================================================
// PROFESSIONAL NOTE: ГЛАВНЫЙ МЕТОД — ГЕНЕРАЦИЯ С ПРИОРИТЕТОМ КЭШЕЙ
// ========================================================================
void VividTerrainChunk::generate_chunk_optimized() {
    GenerationState state = generation_state.load();
    
    if (state == GENERATING || state == DATA_READY || state == MESH_BUILT) {
        return;
    }

    generation_state.store(GENERATING);
    const int full_res = (int)chunk_size + 1;
    const int expected_size = full_res * full_res;

    // ПРИОРИТЕТ 1: In-memory height_data_cache (из heightmap_cache менеджера)
    if (height_data_cache.size() == expected_size) {
        // Синхронизируем швы с соседями ДАЖЕ при загрузке из кэша
        if (terrain_manager) {
            std::lock_guard<std::mutex> lock(terrain_manager->edge_cache_mutex);
            
            Vector2i left_coords(chunk_coords.x - 1, chunk_coords.y);
            auto *left_edge = terrain_manager->edge_height_cache.getptr(left_coords);
            if (left_edge && left_edge->valid && left_edge->right_edge.size() == full_res) {
                for (int z = 0; z < full_res; z++) {
                    height_data_cache.set(z * full_res + 0, left_edge->right_edge[z]);
                }
            }
            
            Vector2i back_coords(chunk_coords.x, chunk_coords.y - 1);
            auto *back_edge = terrain_manager->edge_height_cache.getptr(back_coords);
            if (back_edge && back_edge->valid && back_edge->front_edge.size() == full_res) {
                for (int x = 0; x < full_res; x++) {
                    height_data_cache.set(0 * full_res + x, back_edge->front_edge[x]);
                }
            }
        }
        
        compute_edge_heights_from_data();
        
        if (terrain_manager) {
            std::lock_guard<std::mutex> elock(terrain_manager->edge_cache_mutex);
            terrain_manager->edge_height_cache[chunk_coords] = edge_heights;
        }
        
        build_mesh_from_cache();
        is_generating.store(false);
        return;
    }

    // ПРИОРИТЕТ 2: Дисковый индивидуальный кэш (fallback)
    if (load_from_cache()) {
        if (terrain_manager) {
            std::lock_guard<std::mutex> lock(terrain_manager->edge_cache_mutex);
            
            Vector2i left_coords(chunk_coords.x - 1, chunk_coords.y);
            auto *left_edge = terrain_manager->edge_height_cache.getptr(left_coords);
            if (left_edge && left_edge->valid && left_edge->right_edge.size() == full_res) {
                for (int z = 0; z < full_res; z++) {
                    height_data_cache.set(z * full_res + 0, left_edge->right_edge[z]);
                }
            }
            
            Vector2i back_coords(chunk_coords.x, chunk_coords.y - 1);
            auto *back_edge = terrain_manager->edge_height_cache.getptr(back_coords);
            if (back_edge && back_edge->valid && back_edge->front_edge.size() == full_res) {
                for (int x = 0; x < full_res; x++) {
                    height_data_cache.set(0 * full_res + x, back_edge->front_edge[x]);
                }
            }
        }
        
        compute_edge_heights_from_data();
        
        if (terrain_manager) {
            std::lock_guard<std::mutex> elock(terrain_manager->edge_cache_mutex);
            terrain_manager->edge_height_cache[chunk_coords] = edge_heights;
        }
        
        build_mesh_from_cache();
        is_generating.store(false);
        return;
    }

    // ПРИОРИТЕТ 3: Полная генерация в WorkerThreadPool (только если ничего нет)
    if (!is_generating.load()) {
        is_generating.store(true);
        WorkerThreadPool::get_singleton()->add_native_task(
            [](void *p_userdata) {
                VividTerrainChunk *chunk = static_cast<VividTerrainChunk*>(p_userdata);
                if (chunk) {
                    chunk->generate_chunk_data();
                }
            },
            this,
            true
        );
    }
}

// ========================================================================
// PROFESSIONAL NOTE: ГЕНЕРАЦИЯ ДАННЫХ (В ФОНОВОМ ПОТОКЕ)
// ========================================================================
void VividTerrainChunk::generate_chunk_data() {
    if (!biome_data.is_valid() || abort_generation.load()) return;

    ChunkGenerationData data;
    data.chunk_id = get_instance_id();
    data.lod_level = lod_level;
    data.valid = true;

    const int stride = get_lod_stride();
    const int full_res = (int)chunk_size + 1;
    const int expected_size = full_res * full_res;
    
    data.height_data.resize(expected_size);
    data.height_data.fill(0.0f);

    // Используем предгенерированные высоты из in-memory кэша (если есть)
    if (height_data_cache.size() == expected_size) {
        data.height_data = height_data_cache;
    } else {
        // Fallback: генерируем на месте
        for (int z = 0; z < full_res; z++) {
            for (int x = 0; x < full_res; x++) {
                // Проверяем abort_generation каждые 64 итерации для быстрого выхода из потока
                if ((z * full_res + x) % 64 == 0 && abort_generation.load()) {
                    return;
                }
                float x_world = (float)x + world_offset_x;
                float z_world = (float)z + world_offset_z;
                float h = biome_data->calculate_height(x_world, z_world);
                data.height_data.set(z * full_res + x, h);
            }
        }
    }
    
    int full_res_m1 = full_res - 1;
    
    // === СИНХРОНИЗАЦИЯ ГРАНИЦ С СОСЕДЯМИ ===
    if (terrain_manager) {
        std::lock_guard<std::mutex> lock(terrain_manager->edge_cache_mutex);
        
        Vector2i left_coords(chunk_coords.x - 1, chunk_coords.y);
        auto *left_edge = terrain_manager->edge_height_cache.getptr(left_coords);
        if (left_edge && left_edge->valid && left_edge->right_edge.size() == full_res) {
            for (int z = 0; z < full_res; z++) {
                data.height_data.set(z * full_res + 0, left_edge->right_edge[z]);
            }
        }
        
        Vector2i back_coords(chunk_coords.x, chunk_coords.y - 1);
        auto *back_edge = terrain_manager->edge_height_cache.getptr(back_coords);
        if (back_edge && back_edge->valid && back_edge->front_edge.size() == full_res) {
            for (int x = 0; x < full_res; x++) {
                data.height_data.set(0 * full_res + x, back_edge->front_edge[x]);
            }
        }
    }
    
    // Сохраняем правый и передний край для будущих соседей
    data.edge_heights.right_edge.resize(full_res);
    data.edge_heights.front_edge.resize(full_res);
    for (int z = 0; z < full_res; z++) {
        data.edge_heights.right_edge.set(z, data.height_data[z * full_res + full_res_m1]);
    }
    for (int x = 0; x < full_res; x++) {
        data.edge_heights.front_edge.set(x, data.height_data[full_res_m1 * full_res + x]);
    }
    data.edge_heights.valid = true;

    // Генерируем меш с учетом stride (LOD)
    int num_steps = (int)chunk_size / stride;
    
    for (int z_idx = 0; z_idx <= num_steps; z_idx++) {
        for (int x_idx = 0; x_idx <= num_steps; x_idx++) {
            float x_local = (float)(x_idx * stride);
            float z_local = (float)(z_idx * stride);
            
            int hx = x_idx * stride;
            int hz = z_idx * stride;
            if (hx >= full_res) hx = full_res - 1;
            if (hz >= full_res) hz = full_res - 1;
            float h = data.height_data[hz * full_res + hx];

            data.vertices.append(Vector3(x_local, h, z_local));
            data.uvs.append(Vector2(x_local / chunk_size, z_local / chunk_size));

            int hx_next = (x_idx + 1) * stride;
            int hz_next = (z_idx + 1) * stride;
            if (hx_next >= full_res) hx_next = full_res - 1;
            if (hz_next >= full_res) hz_next = full_res - 1;
            
            float h_x = data.height_data[hz * full_res + hx_next];
            float h_z = data.height_data[hz_next * full_res + hx];
            
            Vector3 v_x = Vector3((float)stride, h_x - h, 0).normalized();
            Vector3 v_z = Vector3(0, h_z - h, (float)stride).normalized();
            data.normals.append(v_z.cross(v_x));
        }
    }

    int v_line = num_steps + 1;
    for (int z = 0; z < num_steps; z++) {
        for (int x = 0; x < num_steps; x++) {
            int i = z * v_line + x;
            data.indices.append(i);
            data.indices.append(i + 1);
            data.indices.append(i + v_line);

            data.indices.append(i + 1);
            data.indices.append(i + v_line + 1);
            data.indices.append(i + v_line);
        }
    }

    // PROFESSIONAL NOTE: Очередь теперь в Manager'е
    if (terrain_manager) {
        std::lock_guard<std::mutex> lock(terrain_manager->background_generation_queue_mutex);
        terrain_manager->background_generation_queue.push_back(data);
    }
    generation_state.store(DATA_READY);
}

// ========================================================================
// PROFESSIONAL NOTE: ВЫЧИСЛЕНИЕ РЁБЕР ИЗ height_data_cache
// ========================================================================
void VividTerrainChunk::compute_edge_heights_from_data() {
    const int full_res = (int)chunk_size + 1;
    if (height_data_cache.size() != full_res * full_res) return;
    
    int full_res_m1 = full_res - 1;
    
    edge_heights.right_edge.resize(full_res);
    edge_heights.front_edge.resize(full_res);
    
    for (int z = 0; z < full_res; z++) {
        edge_heights.right_edge.set(z, height_data_cache[z * full_res + full_res_m1]);
    }
    for (int x = 0; x < full_res; x++) {
        edge_heights.front_edge.set(x, height_data_cache[full_res_m1 * full_res + x]);
    }
    edge_heights.valid = true;
}

// ========================================================================
// PROFESSIONAL NOTE: ФИНАЛИЗАЦИЯ МЕША (В ГЛАВНОМ ПОТОКЕ)
// ========================================================================
void VividTerrainChunk::finalize_chunk_mesh(const ChunkGenerationData &data) {
    if (generation_state.load() != DATA_READY) {
        UtilityFunctions::print("[TERRAIN] WARN: finalize called but state != DATA_READY for ", chunk_coords);
        return;
    }

    if (!data.valid) return;

    Ref<ArrayMesh> mesh;
    mesh.instantiate();

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = data.vertices;
    arrays[Mesh::ARRAY_NORMAL] = data.normals;
    arrays[Mesh::ARRAY_TEX_UV] = data.uvs;
    arrays[Mesh::ARRAY_INDEX] = data.indices;

    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
    mesh_instance->set_mesh(mesh);

    if (terrain_material_cache.is_valid()) {
        mesh_instance->set_material_override(terrain_material_cache);
    }

    set_instance_shader_parameters();

    height_data_cache = data.height_data;
    
    if (lod_level == 0) {
        create_collision();
    } else {
        remove_collision();
    }

    is_generating.store(false);
    generation_state.store(MESH_BUILT);
    
    save_to_cache();
}

// ========================================================================
// PROFESSIONAL NOTE: ПОСТРОЕНИЕ МЕША ИЗ КЭША
// ========================================================================
void VividTerrainChunk::build_mesh_from_cache() {
    const int full_res = (int)chunk_size + 1;
    
    if (height_data_cache.size() != full_res * full_res) {
        UtilityFunctions::printerr("[CACHE] build_mesh_from_cache: height_data_cache size mismatch for chunk ", 
            chunk_coords, " (expected ", full_res * full_res, " got ", height_data_cache.size(), ")");
        return;
    }

    const int stride = get_lod_stride();
    int num_steps = (int)chunk_size / stride;

    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedVector2Array uvs;
    PackedInt32Array indices;

    for (int z_idx = 0; z_idx <= num_steps; z_idx++) {
        for (int x_idx = 0; x_idx <= num_steps; x_idx++) {
            float x_local = (float)(x_idx * stride);
            float z_local = (float)(z_idx * stride);
            
            int hx = x_idx * stride;
            int hz = z_idx * stride;
            if (hx >= full_res) hx = full_res - 1;
            if (hz >= full_res) hz = full_res - 1;
            int h_idx = hz * full_res + hx;

            float h = height_data_cache[h_idx];

            vertices.append(Vector3(x_local, h, z_local));
            uvs.append(Vector2(x_local / chunk_size, z_local / chunk_size));

            int hx_next = (x_idx + 1) * stride;
            int hz_next = (z_idx + 1) * stride;
            if (hx_next >= full_res) hx_next = full_res - 1;
            if (hz_next >= full_res) hz_next = full_res - 1;
            
            float h_x = height_data_cache[hz * full_res + hx_next];
            float h_z = height_data_cache[hz_next * full_res + hx];
            
            Vector3 v_x((float)stride, h_x - h, 0.0f);
            Vector3 v_z(0.0f, h_z - h, (float)stride);
            normals.append(v_z.cross(v_x).normalized());
        }
    }

    int v_line = num_steps + 1;
    for (int z = 0; z < num_steps; z++) {
        for (int x = 0; x < num_steps; x++) {
            int i = z * v_line + x;
            indices.append(i);
            indices.append(i + 1);
            indices.append(i + v_line);
            indices.append(i + 1);
            indices.append(i + v_line + 1);
            indices.append(i + v_line);
        }
    }

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_TEX_UV] = uvs;
    arrays[Mesh::ARRAY_INDEX] = indices;

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);

    mesh_instance->set_mesh(mesh);
    if (terrain_material_cache.is_valid()) {
        mesh_instance->set_material_override(terrain_material_cache);
    }
    set_instance_shader_parameters();
    
    if (lod_level == 0) {
        create_collision();
    } else {
        remove_collision();
    }
    
    is_generating.store(false);
    generation_state.store(MESH_BUILT);
}

// ===== SHADER ПАРАМЕТРЫ =====
void VividTerrainChunk::set_instance_shader_parameters() {
    if (!mesh_instance || terrain_material_cache.is_null()) return;

    if (mesh_instance->get_material_override().is_null()) {
        mesh_instance->set_material_override(terrain_material_cache);
    }

    if (!is_inside_tree()) {
        return;
    }

    Vector3 global_pos = get_global_position();
    mesh_instance->set_instance_shader_parameter("vivid_chunk_offset", Vector2(global_pos.x, global_pos.z));
    mesh_instance->set_instance_shader_parameter("vivid_chunk_size", chunk_size);
}

// ===== СОЗДАНИЕ КОЛЛИЗИИ =====
void VividTerrainChunk::create_collision() {
    remove_collision();

    if (height_data_cache.is_empty()) return;

    StaticBody3D *body = memnew(StaticBody3D);
    static_body = body;
    body->set_collision_layer(2);
    body->set_collision_mask(1);

    add_child(body);
    body->set_position(Vector3(0, 0, 0));

    Ref<HeightMapShape3D> h_shape;
    h_shape.instantiate();
    h_shape->set_map_width((int)chunk_size + 1);
    h_shape->set_map_depth((int)chunk_size + 1);
    h_shape->set_map_data(height_data_cache);

    CollisionShape3D *shape_node = memnew(CollisionShape3D);
    shape_node->set_shape(h_shape);
    shape_node->set_position(Vector3(chunk_size / 2.0f, 0, chunk_size / 2.0f));

    body->add_child(shape_node);
    has_collision = true;
}

// ===== УДАЛЕНИЕ КОЛЛИЗИИ =====
void VividTerrainChunk::remove_collision() {
    TypedArray<Node> children = get_children();
    for (int i = 0; i < children.size(); ++i) {
        StaticBody3D *body = Object::cast_to<StaticBody3D>(children[i]);
        if (body) {
            remove_child(body);
            body->queue_free();
        }
    }
    static_body = nullptr;
    has_collision = false;
    collision_queued = false;
    in_collision_queue = false;
}

// ===== DEBUG =====
void VividTerrainChunk::debug_heights_summary() {
    if (height_data_cache.is_empty()) return;
    float min_h = height_data_cache[0], max_h = height_data_cache[0];
    for (int i = 0; i < height_data_cache.size(); i++) {
        float h = height_data_cache[i];
        if (h < min_h) min_h = h;
        if (h > max_h) max_h = h;
    }
}

void VividTerrainChunk::_log_mesh_ready(int surface_count) {}

// ===== LOD STRIDE =====
int VividTerrainChunk::get_lod_stride() const {
    switch (lod_level) {
        case 0: return 1;
        case 1: return 2;
        case 2: return 4;
        default: return 1;
    }
}

// ===== NOTIFICATION =====
void VividTerrainChunk::_notification(int p_what) {
    if (p_what == NOTIFICATION_ENTER_TREE || p_what == NOTIFICATION_READY) {
        if (mesh_instance && mesh_instance->get_material_override().is_null()) {
            if (terrain_material_cache.is_valid()) {
                mesh_instance->set_material_override(terrain_material_cache);
            }
        }
    }
    
    // PROFESSIONAL NOTE: Full cleanup on exit tree — clear density_grid and mesh
    if (p_what == NOTIFICATION_EXIT_TREE) {
        cleanup_resources();
    }
}

// ========================================================================
// PROFESSIONAL NOTE: cleanup_resources — полная очистка ресурсов при удалении чанка
// Очищает height_data_cache, меши, коллизии и sparse_voxel_chunk
// ========================================================================

void VividTerrainChunk::cleanup_resources() {
    UtilityFunctions::print("[CHUNK] cleanup_resources() for chunk ", chunk_coords);
    
    // Останавливаем генерацию
    abort_generation = true;
    is_generating.store(false);
    generation_state.store(PENDING);
    
    // Удаляем коллизию
    remove_collision();
    
    // Очищаем меш
    if (mesh_instance) {
        mesh_instance->set_mesh(Ref<ArrayMesh>());
    }
    
    // Очищаем данные высот
    height_data_cache.clear();
    
    // Очищаем sparse voxel chunk
    if (sparse_voxel_chunk) {
        sparse_voxel_chunk->queue_free();
        sparse_voxel_chunk = nullptr;
    }
    is_voxelized = false;
    
    // Очищаем рёбра
    edge_heights.right_edge.clear();
    edge_heights.front_edge.clear();
    edge_heights.valid = false;
}

// ===== ФИНАЛИЗАЦИЯ ГЕНЕРАЦИИ (из другого потока) =====
void VividTerrainChunk::_finalize_chunk_generation(Ref<ArrayMesh> p_mesh) {
    if (abort_generation.load() || is_queued_for_deletion() || !is_inside_tree()) return;
    if (!p_mesh.is_valid()) return;

    mesh_instance->set_mesh(p_mesh);

    if (terrain_material_cache.is_valid()) {
        mesh_instance->set_material_override(terrain_material_cache);
    }

    set_instance_shader_parameters();

    if (lod_level == 0) {
        create_collision();
    } else {
        remove_collision();
    }

    is_generating.store(false);
}

// ========================================================================
// PROFESSIONAL NOTE: ДИСКОВЫЙ КЭШ (индивидуальный для чанка)
// ========================================================================
bool VividTerrainChunk::load_from_cache() {
    if (!biome_data.is_valid()) return false;

    String cache_dir = "user://terrain_cache/";
    String cache_file = cache_dir + "chunk_" + String::num_int64(chunk_coords.x) + "_" + String::num_int64(chunk_coords.y) + ".bin";

    Ref<DirAccess> dir = DirAccess::open(cache_dir);
    if (!dir.is_valid()) {
        DirAccess::make_dir_absolute(cache_dir);
        dir = DirAccess::open(cache_dir);
    }
    if (!dir.is_valid()) return false;
    
    if (!dir->file_exists(cache_file)) return false;

    Ref<FileAccess> file = FileAccess::open(cache_file, FileAccess::READ);
    if (file.is_null() || file->get_error() != OK) return false;

    int res = (int)chunk_size + 1;
    height_data_cache.resize(res * res);
    for (int i = 0; i < height_data_cache.size(); i++) {
        height_data_cache.set(i, file->get_float());
    }
    file->close();

    return height_data_cache.size() > 0;
}

void VividTerrainChunk::save_to_cache() {
    if (!biome_data.is_valid() || height_data_cache.is_empty()) return;

    String cache_dir = "user://terrain_cache/";
    String cache_file = cache_dir + "chunk_" + String::num_int64(chunk_coords.x) + "_" + String::num_int64(chunk_coords.y) + ".bin";

    Ref<DirAccess> dir = DirAccess::open(cache_dir);
    if (!dir.is_valid()) {
        DirAccess::make_dir_recursive_absolute(cache_dir);
        dir = DirAccess::open(cache_dir);
    }
    if (!dir.is_valid()) return;

    Ref<FileAccess> file = FileAccess::open(cache_file, FileAccess::WRITE);
    if (file.is_null() || file->get_error() != OK) return;

    for (int i = 0; i < height_data_cache.size(); i++) {
        file->store_float(height_data_cache[i]);
    }
    file->close();
}

void VividTerrainChunk::_on_collision_ready() {
    emit_signal("collision_ready");
}

// ===== СОЗДАНИЕ МЕША ОПТИМИЗИРОВАННОЕ (legacy) =====
Ref<ArrayMesh> VividTerrainChunk::create_chunk_mesh_optimized() {
    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedVector2Array uvs;
    PackedInt32Array indices;

    const int stride = get_lod_stride();
    const int full_res = (int)chunk_size + 1;

    if (height_data_cache.size() != full_res * full_res) {
        height_data_cache.clear();
        height_data_cache.resize(full_res * full_res);
        height_data_cache.fill(0.0f);

        for (int z = 0; z < full_res; z++) {
            for (int x = 0; x < full_res; x++) {
                float x_world = (float)x + world_offset_x;
                float z_world = (float)z + world_offset_z;
                float h = biome_data->calculate_height(x_world, z_world);
                height_data_cache.set(z * full_res + x, h);
            }
        }
    }

    int num_steps = (int)chunk_size / stride;

    for (int z_idx = 0; z_idx <= num_steps; z_idx++) {
        for (int x_idx = 0; x_idx <= num_steps; x_idx++) {
            float x_local = (float)(x_idx * stride);
            float z_local = (float)(z_idx * stride);
            
            int hx = x_idx * stride;
            int hz = z_idx * stride;
            if (hx >= full_res) hx = full_res - 1;
            if (hz >= full_res) hz = full_res - 1;
            float h = height_data_cache[hz * full_res + hx];

            vertices.append(Vector3(x_local, h, z_local));
            uvs.append(Vector2(x_local / chunk_size, z_local / chunk_size));

            int hx_next = (x_idx + 1) * stride;
            int hz_next = (z_idx + 1) * stride;
            if (hx_next >= full_res) hx_next = full_res - 1;
            if (hz_next >= full_res) hz_next = full_res - 1;
            
            float h_x = height_data_cache[hz * full_res + hx_next];
            float h_z = height_data_cache[hz_next * full_res + hx];
            
            Vector3 v_x = Vector3((float)stride, h_x - h, 0).normalized();
            Vector3 v_z = Vector3(0, h_z - h, (float)stride).normalized();
            normals.append(v_z.cross(v_x));
        }
    }

    int v_line = num_steps + 1;
    for (int z = 0; z < num_steps; z++) {
        for (int x = 0; x < num_steps; x++) {
            int i = z * v_line + x;
            indices.append(i);
            indices.append(i + 1);
            indices.append(i + v_line);
            indices.append(i + 1);
            indices.append(i + v_line + 1);
            indices.append(i + v_line);
        }
    }

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_TEX_UV] = uvs;
    arrays[Mesh::ARRAY_INDEX] = indices;

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);

    return mesh;
}

void VividTerrainChunk::apply_generated_data(const ChunkGenerationData &data) {}

// ========================================================================
// PROFESSIONAL NOTE: VOXEL SUPPORT — Get or create sparse voxel layer
// ========================================================================

VividSparseVoxelChunk* VividTerrainChunk::get_or_create_sparse_voxel_chunk() {
    if (sparse_voxel_chunk) {
        return sparse_voxel_chunk;
    }
    
    // PROFESSIONAL NOTE: Create new sparse voxel chunk
    // add_child must be called on main thread only — use call_deferred
    sparse_voxel_chunk = memnew(VividSparseVoxelChunk);
    sparse_voxel_chunk->set_name("SparseVoxelLayer");
    
    // Setup basic properties (thread-safe — no SceneTree operations)
    sparse_voxel_chunk->set_chunk_coords(chunk_coords);
    sparse_voxel_chunk->set_chunk_size(chunk_size);
    sparse_voxel_chunk->set_biome_data(biome_data);
    
    // Copy material
    if (terrain_material_cache.is_valid()) {
        sparse_voxel_chunk->set_material_override(terrain_material_cache);
    }
    
    // PROFESSIONAL NOTE: add_child on main thread only via call_deferred
    call_deferred("add_child", sparse_voxel_chunk);
    
    UtilityFunctions::print("[CHUNK] Created sparse voxel layer for chunk ", chunk_coords);
    
    return sparse_voxel_chunk;
}

// ========================================================================
// PROFESSIONAL NOTE: VOXEL SUPPORT — Upgrade chunk to voxel (seamless)
// ========================================================================

void VividTerrainChunk::upgrade_to_voxel() {
    if (is_voxelized) return;
    if (!biome_data.is_valid()) return;
    
    UtilityFunctions::print("[CHUNK] Upgrading chunk ", chunk_coords, " to voxel mode");
    
    // Get or create sparse voxel chunk
    VividSparseVoxelChunk* voxel_chunk = get_or_create_sparse_voxel_chunk();
    if (!voxel_chunk) return;
    
    // Pass height data to voxel chunk
    voxel_chunk->set_heightmap_data(height_data_cache);
    
    // Generate sparse voxels from heightmap
    voxel_chunk->generate_sparse_voxels_from_heightmap();
    
    // Generate voxel mesh
    voxel_chunk->generate_voxel_mesh();
    
    // Mark as voxelized
    is_voxelized = true;
    
    UtilityFunctions::print("[CHUNK] Chunk ", chunk_coords, " upgraded to voxel mode");
}
