#include "vivid_terrain_chunk.h"
#include "../../core/vivid_physics_layers.h"
#include "vivid_terrain_manager.h"
#include "vivid_sparse_voxel_chunk.h"
#include "../../data/resources/vivid_biome_data.h"
#include "../../core/vivid_log.h"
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
    // FIX #13: Минимум логики в конструкторе — создание mesh_instance безопасно
    mesh_instance = memnew(MeshInstance3D);
    add_child(mesh_instance);
}

VividTerrainChunk::~VividTerrainChunk() {}

// ===== BIND METHODS =====
void VividTerrainChunk::_bind_methods() {
    ClassDB::bind_method(D_METHOD("generate_chunk_optimized"), &VividTerrainChunk::generate_chunk_optimized);
    ClassDB::bind_method(D_METHOD("create_collision"), &VividTerrainChunk::create_collision);
    ClassDB::bind_method(D_METHOD("remove_collision"), &VividTerrainChunk::remove_collision);
    ClassDB::bind_method(D_METHOD("set_instance_shader_parameters"), &VividTerrainChunk::set_instance_shader_parameters);
    ClassDB::bind_method(D_METHOD("_finalize_chunk_generation", "p_mesh"), &VividTerrainChunk::_finalize_chunk_generation);
    ClassDB::bind_method(D_METHOD("set_chunk_coords", "p_coords"), &VividTerrainChunk::set_chunk_coords);
    ClassDB::bind_method(D_METHOD("get_chunk_coords"), &VividTerrainChunk::get_chunk_coords);
    ClassDB::bind_method(D_METHOD("set_lod_level", "p_level"), &VividTerrainChunk::set_lod_level);
    ClassDB::bind_method(D_METHOD("get_lod_level"), &VividTerrainChunk::get_lod_level);

    // hide_heightmap_mesh — editor diagnostic property
    ClassDB::bind_method(D_METHOD("set_hide_heightmap_mesh", "p_hide"), &VividTerrainChunk::set_hide_heightmap_mesh);
    ClassDB::bind_method(D_METHOD("get_hide_heightmap_mesh"), &VividTerrainChunk::get_hide_heightmap_mesh);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "hide_heightmap_mesh"), "set_hide_heightmap_mesh", "get_hide_heightmap_mesh");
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
// PROFESSIONAL NOTE: STATIC EDGE SYNC — устранение дублирования (FIX #7)
// Синхронизирует высоты левого и заднего краёв чанка из кэша рёбер
// ========================================================================

void VividTerrainChunk::sync_chunk_edges(PackedFloat32Array &data, int full_res,
                                          const Vector2i &coords,
                                          const HashMap<Vector2i, EdgeHeights> &edge_cache) {
    // Левый край (x = 0) от соседа слева
    Vector2i left_coords(coords.x - 1, coords.y);
    const EdgeHeights *left_edge = edge_cache.getptr(left_coords);
    if (left_edge && left_edge->valid && left_edge->right_edge.size() == full_res) {
        for (int z = 0; z < full_res; z++) {
            data.set(z * full_res + 0, left_edge->right_edge[z]);
        }
    }
    
    // Задний край (z = 0) от соседа сзади
    Vector2i back_coords(coords.x, coords.y - 1);
    const EdgeHeights *back_edge = edge_cache.getptr(back_coords);
    if (back_edge && back_edge->valid && back_edge->front_edge.size() == full_res) {
        for (int x = 0; x < full_res; x++) {
            data.set(0 * full_res + x, back_edge->front_edge[x]);
        }
    }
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

    // Heightmap already resolved by spawn_chunk (memory cache or disk): build now.
    if (height_data_cache.size() == full_res * full_res) {
        _build_from_heights();
        return;
    }

    // Nowhere to read it from (outside the pregenerated area): computed on the worker pool,
    // applied later by VividVoxelJobs::process_heightmap_results -> apply_generated_heightmap.
    if (terrain_manager) {
        is_generating.store(true);
        terrain_manager->jobs.queue_heightmap(this);
    } else {
        generation_state.store(PENDING);
    }
}

void VividTerrainChunk::apply_generated_heightmap(const PackedFloat32Array &p_heights) {
    height_data_cache = p_heights;
    _build_from_heights();
}

// Edge sync with the neighbours, publish this chunk's own edges, build the heightmap mesh.
// One path for every heightmap source (cache, disk, worker). Main thread only.
void VividTerrainChunk::_build_from_heights() {
    const int full_res = (int)chunk_size + 1;
    if (terrain_manager) {
        std::lock_guard<std::mutex> lock(terrain_manager->edge_cache_mutex);
        sync_chunk_edges(height_data_cache, full_res, chunk_coords, terrain_manager->edge_height_cache);
    }

    compute_edge_heights_from_data();

    // The editor runs no voxel pipeline; the saved cuts are shown on the height mesh (EDIT-HM).
    if (terrain_manager && terrain_manager->is_editor_mode) sync_saved_edits(false);

    if (terrain_manager) {
        std::lock_guard<std::mutex> elock(terrain_manager->edge_cache_mutex);
        terrain_manager->edge_height_cache[chunk_coords] = edge_heights;
    }

    build_mesh_from_cache();
    is_generating.store(false);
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
// PROFESSIONAL NOTE: ПОСТРОЕНИЕ МЕША ИЗ КЭША
// ========================================================================
void VividTerrainChunk::refresh_carved_heightmap() {
    if (!sparse_voxel_chunk || generation_state.load() != MESH_BUILT) return;
    if (sparse_voxel_chunk->get_edits().revision() == heightmap_edit_revision) return;
    build_mesh_from_cache(false);
}

void VividTerrainChunk::sync_saved_edits(bool p_rebuild) {
    if (sparse_voxel_chunk) {
        sparse_voxel_chunk->restore_edits();
    } else {
        if (!terrain_manager->persistence.has_voxel_edits(terrain_manager->seed, chunk_coords)) return;
        get_or_create_sparse_voxel_chunk();
    }
    if (p_rebuild) refresh_carved_heightmap();
}

void VividTerrainChunk::build_mesh_from_cache(bool p_requeue_voxelize) {
    const int full_res = (int)chunk_size + 1;
    
    if (height_data_cache.size() != full_res * full_res) {
        VIVID_ERR("[CACHE] build_mesh_from_cache: height_data_cache size mismatch for chunk ", 
            chunk_coords, " (expected ", full_res * full_res, " got ", height_data_cache.size(), ")");
        return;
    }

    const int stride = get_lod_stride();
    int num_steps = (int)chunk_size / stride;

    // Raw pointer: PackedFloat32Array::operator[] is a GDExtension call per read.
    const float *src = height_data_cache.ptr();
    std::vector<float> carved;
    heightmap_edit_revision = sparse_voxel_chunk ? sparse_voxel_chunk->get_edits().revision() : 0;
    if (sparse_voxel_chunk && !sparse_voxel_chunk->get_edits().is_empty()) {
        carved.resize((size_t)full_res * full_res);
        const float ox = (float)chunk_coords.x * (float)chunk_size;
        const float oz = (float)chunk_coords.y * (float)chunk_size;
        for (int z = 0; z < full_res; z++) {
            for (int x = 0; x < full_res; x++) {
                const int i = z * full_res + x;
                carved[i] = sparse_voxel_chunk->get_edits().carve_height(ox + (float)x, oz + (float)z, src[i]);
            }
        }
        src = carved.data();
    }

    PackedVector3Array vertices;
    PackedVector3Array normals;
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

            float h = src[h_idx];

            vertices.append(Vector3(x_local, h, z_local));

            int hx_next = (x_idx + 1) * stride;
            int hz_next = (z_idx + 1) * stride;
            if (hx_next >= full_res) hx_next = full_res - 1;
            if (hz_next >= full_res) hz_next = full_res - 1;
            
            float h_x = src[hz * full_res + hx_next];
            float h_z = src[hz_next * full_res + hx];
            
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
    if (terrain_manager && terrain_manager->get_biome_data().is_valid()) {
        arrays[Mesh::ARRAY_COLOR] = terrain_manager->get_biome_data()->cover_colors(
            vertices, (float)chunk_coords.x * (float)chunk_size, (float)chunk_coords.y * (float)chunk_size);
    }
    if (!carved.empty()) {
        const PackedVector2Array cut = sparse_voxel_chunk->get_edits().cut_marks(
            vertices, (float)chunk_coords.x * (float)chunk_size, (float)chunk_coords.y * (float)chunk_size);
        if (cut.size() == vertices.size()) arrays[Mesh::ARRAY_TEX_UV] = cut;
    }
    arrays[Mesh::ARRAY_INDEX] = indices;

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);

    mesh_instance->set_mesh(mesh);
    if (terrain_material_cache.is_valid()) {
        mesh_instance->set_material_override(terrain_material_cache);
    }
    set_instance_shader_parameters();
    
    // P0-round2: Unified gate — remove lod_level == 0 restriction.
    if (terrain_manager && terrain_manager->generate_heightmap_collisions) {
        if (!has_collision_node() && !has_voxel_collision()) {
            create_collision();
        }
    }
    
    is_generating.store(false);
    generation_state.store(MESH_BUILT);

    // Heights now exist: (re-)queue voxelization — a dispatch attempted before this point was
    // dropped for lack of height data.
    if (p_requeue_voxelize && terrain_manager && terrain_manager->get_use_voxel_mode()) {
        terrain_manager->queue_voxelize_chunk(chunk_coords);
    }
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

    // Both instance shader parameters this used to push were no-ops: terrain.gdshader declared
    // vivid_chunk_offset as a plain uniform (never an `instance uniform`, so per-instance writes
    // were ignored) and never read it at all, and vivid_chunk_size never existed in the shader.
    // The shader works in world space via MODEL_MATRIX, so it needs no per-chunk offset.
}

// ===== СОЗДАНИЕ КОЛЛИЗИИ =====
void VividTerrainChunk::create_collision() {
    // PROFESSIONAL NOTE: Respect generate_heightmap_collisions flag.
    // This is the single chokepoint for ALL heightmap collision creation.
    if (terrain_manager && !terrain_manager->generate_heightmap_collisions) {
        return;
    }

    remove_collision();

    const int full_res = (int)chunk_size + 1;
    const int expected_size = full_res * full_res;
    
    if (height_data_cache.size() != expected_size) {
        VIVID_ERR("[COL] create_collision: height_data_cache size mismatch for chunk ",
            chunk_coords, " (expected ", expected_size, " got ", height_data_cache.size(), "). Skipping.");
        return;
    }

    StaticBody3D *body = memnew(StaticBody3D);
    static_body = body;
    body->set_collision_layer(vivid_layers::TERRAIN);
    body->set_collision_mask(vivid_layers::PLAYER);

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
// ========================================================================

void VividTerrainChunk::cleanup_resources() {
    VIVID_LOG_HOT("[CHUNK] cleanup_resources() for chunk ", chunk_coords);
    
    // FIX #9: Используем .store(true) для thread-safe atomic доступа
    abort_generation.store(true);
    is_generating.store(false);
    generation_state.store(PENDING);
    
    // Same guard as VividSparseVoxelChunk::_notification, for the case where this chunk is torn
    // down without its sparse layer having gone first. Gated on the claim, so an idle chunk
    // being evicted never blocks.
    if (worker_task_count.load() > 0 && terrain_manager) {
        abort_generation.store(true);
        terrain_manager->jobs.wait_for_workers();
    }

    // Удаляем коллизию
    remove_collision();
    
    // Очищаем меш
    if (mesh_instance) {
        mesh_instance->set_mesh(Ref<ArrayMesh>());
    }
    
    // Очищаем данные высот
    height_data_cache.clear();
    
    // P0-LIFE: Defer sparse_voxel_chunk free if workers are still running on it.
    // The worker may hold a raw pointer obtained via ObjectDB after ObjectID validation.
    // queue_free during worker body → UAF → signal 11.
    if (sparse_voxel_chunk) {
        if (worker_task_count.load() > 0) {
            // Workers still in flight — defer free to main thread next frame.
            // abort_generation is already set to true above.
            VividTerrainManager *mgr = terrain_manager;
            if (mgr) {
                // The parking list belongs to the job system, which is what will drain it.
                mgr->jobs.defer_sparse_free(get_instance_id(), sparse_voxel_chunk->get_instance_id());
            } else {
                // No manager — force free (last resort, may UAF but no alternative)
                sparse_voxel_chunk->queue_free();
            }
            sparse_voxel_chunk = nullptr;
        } else {
            // No workers running — safe to free immediately
            sparse_voxel_chunk->queue_free();
            sparse_voxel_chunk = nullptr;
        }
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

    // P0-round2: Unified gate — remove lod_level == 0 restriction.
    // Every active chunk must have at least one collider.
    if (terrain_manager && terrain_manager->generate_heightmap_collisions) {
        if (!has_collision_node() && !has_voxel_collision()) {
            create_collision();
        }
    }

    is_generating.store(false);
}

void VividTerrainChunk::_on_collision_ready() {
    emit_signal("collision_ready");
}

// ===== VOXEL SUPPORT =====

VividSparseVoxelChunk* VividTerrainChunk::get_or_create_sparse_voxel_chunk() {
    if (sparse_voxel_chunk) {
        return sparse_voxel_chunk;
    }
    
    // FIX #5: add_child через call_deferred — SceneTree operations on main thread
    sparse_voxel_chunk = memnew(VividSparseVoxelChunk);
    sparse_voxel_chunk->set_name("SparseVoxelLayer");
    
    // Setup basic properties
    sparse_voxel_chunk->set_chunk_coords(chunk_coords);
    sparse_voxel_chunk->set_chunk_size(chunk_size);
    sparse_voxel_chunk->set_biome_data(biome_data);
    // The layer needs the manager for the EXIT_TREE worker guard and for edit persistence. It
    // used to be left null, which silently disabled that guard.
    sparse_voxel_chunk->set_terrain_manager(terrain_manager);
    sparse_voxel_chunk->restore_edits(); // EDIT-PERSIST: cuts survive unload and restart
    
    // Copy material
    if (terrain_material_cache.is_valid()) {
        sparse_voxel_chunk->set_material_override(terrain_material_cache);
    }
    
    // call_deferred for SceneTree safety
    call_deferred("add_child", sparse_voxel_chunk);
    
    VIVID_LOG_HOT("[CHUNK] Created sparse voxel layer for chunk ", chunk_coords);
    
    return sparse_voxel_chunk;
}
