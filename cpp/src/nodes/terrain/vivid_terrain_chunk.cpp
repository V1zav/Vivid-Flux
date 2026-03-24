#include "vivid_terrain_chunk.h"
#include "vivid_terrain_manager.h"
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

// ===== СТАТИЧЕСКИЕ ОЧЕРЕДИ =====
List<VividTerrainChunk*> VividTerrainChunk::generation_queue;
std::mutex VividTerrainChunk::queue_mutex;

List<VividTerrainChunk::ChunkGenerationData> VividTerrainChunk::background_generation_queue;
std::mutex VividTerrainChunk::background_queue_mutex;

void VividTerrainChunk::process_generation_queue() {
    const int MAX_PROCESS = 2;
    for (int i = 0; i < MAX_PROCESS && !generation_queue.is_empty(); ++i) {
        std::lock_guard<std::mutex> lock(queue_mutex);
        VividTerrainChunk *chunk = generation_queue.front()->get();
        generation_queue.pop_front();
        
        if (ObjectDB::get_instance(chunk->get_instance_id())) {
            chunk->generate_chunk_optimized();
        }
    }
}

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
// 
// Приоритет загрузки высот (именно в таком порядке):
//   1. cached_heightmap (из heightmap_cache менеджера) — самый быстрый путь
//   2. Дисковый индивидуальный кэш (user://terrain_cache/chunk_x_z.bin) — fallback
//   3. Полная генерация в WorkerThreadPool (только если ничего нет)
//
// Ключевое исправление: РАНЬШЕ load_from_cache() проверял только диск и всегда
// возвращал false (путь не совпадал с save_system). ТЕПЕРЬ сначала проверяем
// in-memory cached_heightmap, который гарантированно заполнен менеджером.
// ========================================================================
void VividTerrainChunk::generate_chunk_optimized() {
    GenerationState state = generation_state.load();
    UtilityFunctions::print("[CHUNK-DEBUG] generate_chunk_optimized(", chunk_coords, "): state=", (int)state);
    
    if (state == GENERATING || state == DATA_READY || state == MESH_BUILT) {
        UtilityFunctions::print("[CHUNK-DEBUG] generate_chunk_optimized(", chunk_coords, "): SKIPPING, already in state ", (int)state);
        return;
    }

    generation_state.store(GENERATING);
    const int full_res = (int)chunk_size + 1;
    const int expected_size = full_res * full_res;
    
    UtilityFunctions::print("[CHUNK-DEBUG] generate_chunk_optimized(", chunk_coords, "): cached_heightmap.size()=", cached_heightmap.size(), " expected=", expected_size);

    // ────────────────────────────────────────────────────────────────────
    // ПРИОРИТЕТ 1: In-memory cached_heightmap (из heightmap_cache менеджера)
    // Это самый быстрый путь — данные уже в RAM, не надо ничего читать с диска
    // ────────────────────────────────────────────────────────────────────
    if (cached_heightmap.size() == expected_size) {
        UtilityFunctions::print("[CACHE-DEBUG] In-memory hit for chunk ", chunk_coords, 
            " (", cached_heightmap.size(), " floats) → USING IN-MEMORY CACHE");
        
        // PROFESSIONAL NOTE: Копируем ссылку — cached_heightmap больше не нужен
        height_data_cache = cached_heightmap;
        
        // PROFESSIONAL NOTE: Синхронизируем швы с соседями ДАЖЕ при загрузке из кэша
        if (terrain_manager) {
            std::lock_guard<std::mutex> lock(terrain_manager->edge_cache_mutex);
            
            // Левая граница (x=0) ← правый край левого соседа
            Vector2i left_coords(chunk_coords.x - 1, chunk_coords.y);
            auto *left_edge = terrain_manager->edge_height_cache.getptr(left_coords);
            if (left_edge && left_edge->valid && left_edge->right_edge.size() == full_res) {
                for (int z = 0; z < full_res; z++) {
                    height_data_cache.set(z * full_res + 0, left_edge->right_edge[z]);
                }
                UtilityFunctions::print("[SEAM] [CACHE] Chunk ", chunk_coords, 
                    " left edge synced from (", left_coords.x, ",", left_coords.y, ")");
            }
            
            // Задняя граница (z=0) ← передний край заднего соседа
            Vector2i back_coords(chunk_coords.x, chunk_coords.y - 1);
            auto *back_edge = terrain_manager->edge_height_cache.getptr(back_coords);
            if (back_edge && back_edge->valid && back_edge->front_edge.size() == full_res) {
                for (int x = 0; x < full_res; x++) {
                    height_data_cache.set(0 * full_res + x, back_edge->front_edge[x]);
                }
                UtilityFunctions::print("[SEAM] [CACHE] Chunk ", chunk_coords, 
                    " back edge synced from (", back_coords.x, ",", back_coords.y, ")");
            }
        }
        
        // PROFESSIONAL NOTE: Вычисляем и кэшируем рёбра для будущих соседей
        compute_edge_heights_from_data();
        
        // Сохраняем рёбра в менеджер для соседей
        if (terrain_manager) {
            std::lock_guard<std::mutex> elock(terrain_manager->edge_cache_mutex);
            terrain_manager->edge_height_cache[chunk_coords] = edge_heights;
        }
        
        // Строим меш из кэша
        build_mesh_from_cache();
        is_generating = false;
        return;
    }

    // ────────────────────────────────────────────────────────────────────
    // ПРИОРИТЕТ 2: Дисковый индивидуальный кэш (fallback)
    // ────────────────────────────────────────────────────────────────────
    if (load_from_cache()) {
        UtilityFunctions::print("[CACHE] Disk hit for chunk ", chunk_coords);
        
        // Синхронизируем швы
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
        is_generating = false;
        return;
    }

    // ────────────────────────────────────────────────────────────────────
    // ПРИОРИТЕТ 3: Полная генерация в WorkerThreadPool (только если ничего нет)
    // ────────────────────────────────────────────────────────────────────
    UtilityFunctions::print("[GEN] Full generation required for chunk ", chunk_coords);
    
    if (!is_generating) {
        is_generating = true;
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
// 
// Исправление: Если cached_heightmap уже заполнен, используем его напрямую
// без вызова calculate_height(). Это ключевая оптимизация для загрузки из кэша.
// ========================================================================
void VividTerrainChunk::generate_chunk_data() {
    if (!biome_data.is_valid() || abort_generation) return;

    ChunkGenerationData data;
    data.chunk_id = get_instance_id();
    data.lod_level = lod_level;
    data.valid = true;

    const int stride = get_lod_stride();
    const int full_res = (int)chunk_size + 1;
    const int expected_size = full_res * full_res;
    
    // PROFESSIONAL NOTE: Заполняем height_data
    data.height_data.resize(expected_size);
    data.height_data.fill(0.0f);

    // Используем предгенерированные высоты из in-memory кэша (если есть)
    if (cached_heightmap.size() == expected_size) {
        UtilityFunctions::print("[CACHE] In-memory (async) for chunk ", chunk_coords);
        data.height_data = cached_heightmap;
    } else {
        // Fallback: генерируем на месте
        UtilityFunctions::print("[GEN] Computing heights for chunk ", chunk_coords);
        for (int z = 0; z < full_res; z++) {
            for (int x = 0; x < full_res; x++) {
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
        
        // Левая граница (x=0) ← правый край левого соседа (x-1, y)
        Vector2i left_coords(chunk_coords.x - 1, chunk_coords.y);
        auto *left_edge = terrain_manager->edge_height_cache.getptr(left_coords);
        if (left_edge && left_edge->valid && left_edge->right_edge.size() == full_res) {
            for (int z = 0; z < full_res; z++) {
                data.height_data.set(z * full_res + 0, left_edge->right_edge[z]);
            }
            UtilityFunctions::print("[SEAM] Chunk ", chunk_coords, 
                " left edge synced from (", left_coords.x, ",", left_coords.y, ")");
        }
        
        // Задняя граница (z=0) ← передний край заднего соседа (x, y-1)
        Vector2i back_coords(chunk_coords.x, chunk_coords.y - 1);
        auto *back_edge = terrain_manager->edge_height_cache.getptr(back_coords);
        if (back_edge && back_edge->valid && back_edge->front_edge.size() == full_res) {
            for (int x = 0; x < full_res; x++) {
                data.height_data.set(0 * full_res + x, back_edge->front_edge[x]);
            }
            UtilityFunctions::print("[SEAM] Chunk ", chunk_coords, 
                " back edge synced from (", back_coords.x, ",", back_coords.y, ")");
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

    // Генерируем меш с учетом stride (LOD) — читаем ВСЕГДА из height_data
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

    // Индексы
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

    std::lock_guard<std::mutex> lock(background_queue_mutex);
    background_generation_queue.push_back(data);
    generation_state.store(DATA_READY);
    
    UtilityFunctions::print("[TERRAIN] Data pushed to background_queue for chunk ", 
        chunk_coords, " vertices=", data.vertices.size());
}

// ========================================================================
// PROFESSIONAL NOTE: ВЫЧИСЛЕНИЕ РЁБЕР ИЗ height_data_cache
// Нужно для корректной стыковки чанков при загрузке из любого кэша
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
    
    UtilityFunctions::print("[SEAM] Chunk ", chunk_coords, 
        " edges computed: right[0]=", edge_heights.right_edge[0],
        " front[0]=", edge_heights.front_edge[0]);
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
    UtilityFunctions::print("[TERRAIN] Mesh set OK for chunk ", chunk_coords);

    if (terrain_material_cache.is_valid()) {
        mesh_instance->set_material_override(terrain_material_cache);
    }

    set_instance_shader_parameters();

    // Сохраняем высоты всегда (для кэша и будущей коллизии)
    height_data_cache = data.height_data;
    
    // Коллизия только для LOD 0
    if (lod_level == 0) {
        create_collision();
    } else {
        remove_collision();
    }

    is_generating = false;
    generation_state.store(MESH_BUILT);
    UtilityFunctions::print("[TERRAIN] Chunk ", chunk_coords, " -> MESH_BUILT");
    
    save_to_cache();
}

// ========================================================================
// PROFESSIONAL NOTE: ПОСТРОЕНИЕ МЕША ИЗ КЭША
// 
// Исправление: Теперь читает из height_data_cache (который заполняется в
// generate_chunk_optimized() из cached_heightmap). Раньше метод работал,
// но не вызывался из-за бага в приоритете кэшей.
// 
// Поддерживает LOD, корректно вычисляет нормали и рёбра.
// ========================================================================
void VividTerrainChunk::build_mesh_from_cache() {
    const int full_res = (int)chunk_size + 1;
    
    // PROFESSIONAL NOTE: Источник данных — height_data_cache (уже заполнен в generate_chunk_optimized)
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
    
    // Создаем коллизию только для LOD 0
    if (lod_level == 0) {
        create_collision();
    } else {
        remove_collision();
    }
    
    is_generating = false;
    generation_state.store(MESH_BUILT);
    
    UtilityFunctions::print("[CACHE] Mesh built from cache for chunk ", chunk_coords, 
        " (LOD ", lod_level, ", ", vertices.size(), " verts)");
}

// ===== SHADER ПАРАМЕТРЫ =====
void VividTerrainChunk::set_instance_shader_parameters() {
    if (!mesh_instance || terrain_material_cache.is_null()) return;

    if (mesh_instance->get_material_override().is_null()) {
        mesh_instance->set_material_override(terrain_material_cache);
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
    
    // HeightMapShape3D центрируется автоматически относительно своего origin
    // Ставим в центр чанка
    shape_node->set_position(Vector3(chunk_size / 2.0f, 0, chunk_size / 2.0f));

    body->add_child(shape_node);
    has_collision = true;
    
    // ===== ОТЛАДОЧНЫЙ ЛОГ: высоты углов и центра =====
    int full_res = (int)chunk_size + 1;
    float h_00 = height_data_cache[0 * full_res + 0];
    float h_10 = height_data_cache[0 * full_res + (full_res-1)];
    float h_01 = height_data_cache[(full_res-1) * full_res + 0];
    float h_11 = height_data_cache[(full_res-1) * full_res + (full_res-1)];
    float h_center = height_data_cache[(full_res/2) * full_res + (full_res/2)];
    
    UtilityFunctions::print("[COLLISION] Chunk ", chunk_coords, 
        " corners: (0,0)=", h_00, 
        " (1,0)=", h_10, 
        " (0,1)=", h_01, 
        " (1,1)=", h_11,
        " center=", h_center);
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

void VividTerrainChunk::_log_mesh_ready(int surface_count) {
}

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
}

// ===== ФИНАЛИЗАЦИЯ ГЕНЕРАЦИИ (из другого потока) =====
void VividTerrainChunk::_finalize_chunk_generation(Ref<ArrayMesh> p_mesh) {
    if (abort_generation || is_queued_for_deletion() || !is_inside_tree()) return;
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

    is_generating = false;
}

// ========================================================================
// PROFESSIONAL NOTE: ДИСКОВЫЙ КЭШ (индивидуальный для чанка)
// Это fallback для случая, когда in-memory кэш недоступен.
// Путь: user://terrain_cache/chunk_x_z.bin
// ========================================================================
bool VividTerrainChunk::load_from_cache() {
    if (!biome_data.is_valid()) return false;

    String cache_dir = "user://terrain_cache/";
    String cache_file = cache_dir + "chunk_" + String::num_int64(chunk_coords.x) + "_" + String::num_int64(chunk_coords.y) + ".bin";

    UtilityFunctions::print("[CACHE-DEBUG] load_from_cache(", chunk_coords, ") → checking: ", cache_file);

    Ref<DirAccess> dir = DirAccess::open(cache_dir);
    if (!dir.is_valid()) {
        DirAccess::make_dir_absolute(cache_dir);
        dir = DirAccess::open(cache_dir);
    }
    if (!dir.is_valid()) {
        UtilityFunctions::print("[CACHE-DEBUG] load_from_cache(", chunk_coords, ") → FAILED to open dir: ", cache_dir);
        return false;
    }
    
    bool file_exists = dir->file_exists(cache_file);
    UtilityFunctions::print("[CACHE-DEBUG] load_from_cache(", chunk_coords, ") → file exists: ", file_exists ? "YES" : "NO");
    
    if (!file_exists) return false;

    Ref<FileAccess> file = FileAccess::open(cache_file, FileAccess::READ);
    if (file.is_null() || file->get_error() != OK) {
        UtilityFunctions::printerr("[CACHE-DEBUG] load_from_cache(", chunk_coords, ") → FAILED to open file: ", cache_file);
        return false;
    }

    int res = (int)chunk_size + 1;
    height_data_cache.resize(res * res);
    for (int i = 0; i < height_data_cache.size(); i++) {
        height_data_cache.set(i, file->get_float());
    }
    file->close();

    UtilityFunctions::print("[CACHE-DEBUG] load_from_cache(", chunk_coords, ") → LOADED OK, size=", height_data_cache.size());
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

// ===== СОЗДАНИЕ МЕША ОПТИМИЗИРОВАННОЕ (legacy, используется в _generate_chunk_task) =====
Ref<ArrayMesh> VividTerrainChunk::create_chunk_mesh_optimized() {
    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedVector2Array uvs;
    PackedInt32Array indices;

    const int stride = get_lod_stride();
    const int full_res = (int)chunk_size + 1;

    height_data_cache.clear();
    height_data_cache.resize(full_res * full_res);
    height_data_cache.fill(0.0f);

    // PROFESSIONAL NOTE: Приоритет кэшей (тот же что в generate_chunk_optimized)
    if (cached_heightmap.size() == full_res * full_res) {
        height_data_cache = cached_heightmap;
        UtilityFunctions::print("[CACHE] In-memory (legacy path) for chunk ", chunk_coords);
    } else {
        // Генерируем высоты
        for (int z = 0; z < full_res; z++) {
            for (int x = 0; x < full_res; x++) {
                float x_world = (float)x + world_offset_x;
                float z_world = (float)z + world_offset_z;
                float h = biome_data->calculate_height(x_world, z_world);
                height_data_cache.set(z * full_res + x, h);
            }
        }
    }

    // Генерируем меш с учетом stride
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

void VividTerrainChunk::apply_generated_data(const ChunkGenerationData &data) {
}