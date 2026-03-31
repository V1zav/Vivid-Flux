#include "vivid_sparse_voxel_chunk.h"
#include "vivid_terrain_manager.h"
#include "vivid_marching_cubes_mesher.h"
#include "vivid_voxel_modification.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cstring>

using namespace godot;

// ===== CONSTRUCTOR / DESTRUCTOR =====

VividSparseVoxelChunk::VividSparseVoxelChunk() {
    mesh_instance = memnew(MeshInstance3D);
    // PROFESSIONAL NOTE: add_child on main thread only — use call_deferred
    call_deferred("add_child", mesh_instance);
}

VividSparseVoxelChunk::~VividSparseVoxelChunk() {
    cleanup_voxel_data();
}

// ========================================================================
// PROFESSIONAL NOTE: cleanup_voxel_data — очистка ресурсов вокселей
// ========================================================================

void VividSparseVoxelChunk::cleanup_voxel_data() {
    UtilityFunctions::print("[SPARSE-VOXEL] cleanup_voxel_data() for chunk ", chunk_coords);
    
    abort_generation = true;
    is_generating.store(false);
    
    {
        std::lock_guard<std::mutex> lock(voxel_data_mutex);
        voxel_data.clear();
    }
    
    height_data_cache.clear();
    
    // PROFESSIONAL NOTE: set_mesh on main thread only
    if (mesh_instance && mesh_instance->is_inside_tree()) {
        mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
    }
    
    edge_voxel_data.right_edge.clear();
    edge_voxel_data.front_edge.clear();
    edge_voxel_data.top_edge.clear();
    edge_voxel_data.valid = false;
}

// ===== SETUP =====

void VividSparseVoxelChunk::set_chunk_coords(const Vector2i &p_coords) {
    chunk_coords = p_coords;
    world_offset = Vector3(
        (float)chunk_coords.x * chunk_size,
        0.0f,
        (float)chunk_coords.y * chunk_size
    );
}

void VividSparseVoxelChunk::set_chunk_size(int p_size) {
    chunk_size = p_size;
    full_res = chunk_size + 1;
}

void VividSparseVoxelChunk::set_biome_data(const Ref<VividBiomeData> &p_data) {
    biome_data = p_data;
}

void VividSparseVoxelChunk::set_lod_level(int p_level) {
    lod_level = p_level;
}

// ===== HEIGHTMAP COMPATIBILITY =====

void VividSparseVoxelChunk::set_heightmap_data(const PackedFloat32Array &p_data) {
    height_data_cache = p_data;
}

// ===== VOXEL DATA ACCESS =====

uint32_t VividSparseVoxelChunk::coords_to_key(int x, int y, int z) const {
    return (uint32_t)(x + y * full_res + z * full_res * full_res);
}

Vector3i VividSparseVoxelChunk::key_to_coords(uint32_t key) const {
    int z = key / (full_res * full_res);
    int remainder = key % (full_res * full_res);
    int y = remainder / full_res;
    int x = remainder % full_res;
    return Vector3i(x, y, z);
}

uint8_t VividSparseVoxelChunk::get_voxel(int local_x, int local_y, int local_z) const {
    std::lock_guard<std::mutex> lock(voxel_data_mutex);
    uint32_t key = coords_to_key(local_x, local_y, local_z);
    auto it = voxel_data.find(key);
    if (it != voxel_data.end()) {
        return it->second;
    }
    return VOXEL_AIR;
}

void VividSparseVoxelChunk::set_voxel(int local_x, int local_y, int local_z, uint8_t material) {
    std::lock_guard<std::mutex> lock(voxel_data_mutex);
    uint32_t key = coords_to_key(local_x, local_y, local_z);
    if (material == VOXEL_AIR) {
        voxel_data.erase(key);
    } else {
        voxel_data[key] = material;
    }
}

bool VividSparseVoxelChunk::has_voxel(int local_x, int local_y, int local_z) const {
    std::lock_guard<std::mutex> lock(voxel_data_mutex);
    uint32_t key = coords_to_key(local_x, local_y, local_z);
    return voxel_data.find(key) != voxel_data.end();
}

uint8_t VividSparseVoxelChunk::get_voxel_at(const Vector3i &local_pos) const {
    return get_voxel(local_pos.x, local_pos.y, local_pos.z);
}

void VividSparseVoxelChunk::set_voxel_at(const Vector3i &local_pos, uint8_t material) {
    set_voxel(local_pos.x, local_pos.y, local_pos.z, material);
}

// ===== SPARSE VOXEL GENERATION =====

void VividSparseVoxelChunk::generate_sparse_voxels_from_heightmap() {
    if (!biome_data.is_valid() || height_data_cache.size() != full_res * full_res) {
        return;
    }
    
    int max_depth = biome_data->get_voxel_max_depth();
    float carve_threshold = biome_data->get_cave_carve_threshold();
    
    for (int z = 0; z < full_res; z++) {
        for (int x = 0; x < full_res; x++) {
            float surface_height = height_data_cache[z * full_res + x];
            int surface_y = (int)std::floor(surface_height);
            
            for (int y = surface_y; y > surface_y - max_depth && y >= 0; --y) {
                float world_x = world_offset.x + x;
                float world_y = (float)y;
                float world_z = world_offset.z + z;
                
                float density = biome_data->get_density(world_x, world_y, world_z);
                
                if (density > carve_threshold) {
                    uint8_t material = VOXEL_STONE;
                    if (y == surface_y) {
                        material = VOXEL_GRASS;
                    } else if (y > surface_y - 3) {
                        material = VOXEL_DIRT;
                    }
                    
                    set_voxel(x, y, z, material);
                }
            }
        }
    }
    
    compute_edge_voxel_data();
}

void VividSparseVoxelChunk::generate_sparse_voxels_background() {
    if (is_generating.load()) return;
    is_generating.store(true);
    
    WorkerThreadPool::get_singleton()->add_native_task(
        [](void *p_userdata) {
            VividSparseVoxelChunk *chunk = static_cast<VividSparseVoxelChunk*>(p_userdata);
            if (chunk && !chunk->should_abort()) {
                chunk->generate_sparse_voxels_from_heightmap();
            }
            chunk->is_generating.store(false);
        },
        this,
        true
    );
}

// ===== MODIFICATION SYSTEM =====

void VividSparseVoxelChunk::apply_modification(const VividVoxelModification &mod) {
    Vector3 mod_pos = mod.position;
    float radius = mod.radius;
    bool is_add = mod.is_add;
    uint8_t material = VOXEL_STONE;
    
    Vector3 local_pos = mod_pos - world_offset;
    
    int min_x = std::max(0, (int)std::floor(local_pos.x - radius));
    int max_x = std::min(chunk_size - 1, (int)std::ceil(local_pos.x + radius));
    int min_y = std::max(0, (int)std::floor(local_pos.y - radius));
    int max_y = std::min(chunk_size - 1, (int)std::ceil(local_pos.y + radius));
    int min_z = std::max(0, (int)std::floor(local_pos.z - radius));
    int max_z = std::min(chunk_size - 1, (int)std::ceil(local_pos.z + radius));
    
    float radius_sq = radius * radius;
    
    for (int z = min_z; z <= max_z; z++) {
        for (int y = min_y; y <= max_y; y++) {
            for (int x = min_x; x <= max_x; x++) {
                Vector3 voxel_pos((float)x + 0.5f, (float)y + 0.5f, (float)z + 0.5f);
                float dist_sq = voxel_pos.distance_squared_to(local_pos);
                
                if (dist_sq <= radius_sq) {
                    if (is_add) {
                        set_voxel(x, y, z, material);
                    } else {
                        set_voxel(x, y, z, VOXEL_AIR);
                    }
                }
            }
        }
    }
    
    edge_voxel_data.valid = false;
}

// ===== MESH GENERATION =====

void VividSparseVoxelChunk::generate_voxel_mesh() {
    if (voxel_data.empty()) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        return;
    }
    
    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedVector2Array uvs;
    PackedInt32Array indices;
    
    {
        std::lock_guard<std::mutex> lock(voxel_data_mutex);
        
        for (const auto &pair : voxel_data) {
            Vector3i pos = key_to_coords(pair.first);
            uint8_t material = pair.second;
            
            if (material == VOXEL_AIR) continue;
            
            Vector3 base_pos = Vector3(pos.x, pos.y, pos.z);
            int base_idx = vertices.size();
            
            // Front face
            vertices.push_back(base_pos + Vector3(0, 0, 0));
            vertices.push_back(base_pos + Vector3(1, 0, 0));
            vertices.push_back(base_pos + Vector3(1, 1, 0));
            vertices.push_back(base_pos + Vector3(0, 1, 0));
            
            for (int i = 0; i < 4; i++) normals.push_back(Vector3(0, 0, -1));
            uvs.push_back(Vector2(0, 0));
            uvs.push_back(Vector2(1, 0));
            uvs.push_back(Vector2(1, 1));
            uvs.push_back(Vector2(0, 1));
            
            indices.push_back(base_idx);
            indices.push_back(base_idx + 1);
            indices.push_back(base_idx + 2);
            indices.push_back(base_idx);
            indices.push_back(base_idx + 2);
            indices.push_back(base_idx + 3);
            
            // Back face
            base_idx = vertices.size();
            vertices.push_back(base_pos + Vector3(0, 0, 1));
            vertices.push_back(base_pos + Vector3(1, 1, 1));
            vertices.push_back(base_pos + Vector3(1, 0, 1));
            vertices.push_back(base_pos + Vector3(0, 1, 1));
            
            for (int i = 0; i < 4; i++) normals.push_back(Vector3(0, 0, 1));
            uvs.push_back(Vector2(0, 0));
            uvs.push_back(Vector2(1, 1));
            uvs.push_back(Vector2(1, 0));
            uvs.push_back(Vector2(0, 1));
            
            indices.push_back(base_idx);
            indices.push_back(base_idx + 1);
            indices.push_back(base_idx + 2);
            indices.push_back(base_idx);
            indices.push_back(base_idx + 3);
            indices.push_back(base_idx + 1);
        }
    }
    
    // PROFESSIONAL NOTE: finalize_voxel_mesh uses call_deferred internally
    finalize_voxel_mesh(vertices, normals, uvs, indices);
}

void VividSparseVoxelChunk::finalize_voxel_mesh(const PackedVector3Array &vertices,
                                                 const PackedVector3Array &normals,
                                                 const PackedVector2Array &uvs,
                                                 const PackedInt32Array &indices) {
    if (vertices.size() == 0) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        return;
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
    
    // PROFESSIONAL NOTE: set_mesh on main thread only via call_deferred
    if (mesh_instance && mesh_instance->is_inside_tree()) {
        mesh_instance->call_deferred("set_mesh", mesh);
    }
}

// ===== EDGE SYNCHRONIZATION =====

void VividSparseVoxelChunk::compute_edge_voxel_data() {
    edge_voxel_data.right_edge.resize(full_res * full_res);
    edge_voxel_data.front_edge.resize(full_res * full_res);
    edge_voxel_data.top_edge.resize(full_res * full_res);
    
    std::lock_guard<std::mutex> lock(voxel_data_mutex);
    
    for (int y = 0; y < full_res; y++) {
        for (int z = 0; z < full_res; z++) {
            uint32_t key = coords_to_key(chunk_size, y, z);
            auto it = voxel_data.find(key);
            edge_voxel_data.right_edge[z * full_res + y] = (it != voxel_data.end()) ? it->second : VOXEL_AIR;
        }
    }
    
    for (int y = 0; y < full_res; y++) {
        for (int x = 0; x < full_res; x++) {
            uint32_t key = coords_to_key(x, y, chunk_size);
            auto it = voxel_data.find(key);
            edge_voxel_data.front_edge[y * full_res + x] = (it != voxel_data.end()) ? it->second : VOXEL_AIR;
        }
    }
    
    for (int z = 0; z < full_res; z++) {
        for (int x = 0; x < full_res; x++) {
            uint32_t key = coords_to_key(x, chunk_size, z);
            auto it = voxel_data.find(key);
            edge_voxel_data.top_edge[z * full_res + x] = (it != voxel_data.end()) ? it->second : VOXEL_AIR;
        }
    }
    
    edge_voxel_data.valid = true;
}

void VividSparseVoxelChunk::set_edge_voxel_data_from_neighbor(const EdgeVoxelData &edge_data) {
    if (!edge_data.valid) return;
    
    std::lock_guard<std::mutex> lock(voxel_data_mutex);
    
    for (int y = 0; y < full_res; y++) {
        for (int z = 0; z < full_res; z++) {
            uint8_t material = edge_data.right_edge[z * full_res + y];
            if (material != VOXEL_AIR) {
                uint32_t key = coords_to_key(0, y, z);
                voxel_data[key] = material;
            }
        }
    }
}

// ===== UTILITY =====

Vector3 VividSparseVoxelChunk::get_world_position(int local_x, int local_y, int local_z) const {
    return world_offset + Vector3(local_x, local_y, local_z);
}

void VividSparseVoxelChunk::set_material_override(const Ref<Material> p_material) {
    if (mesh_instance) {
        mesh_instance->set_material_override(p_material);
    }
}

int VividSparseVoxelChunk::get_voxel_count() const {
    std::lock_guard<std::mutex> lock(voxel_data_mutex);
    return voxel_data.size();
}

void VividSparseVoxelChunk::print_voxel_stats() const {
    UtilityFunctions::print("[SPARSE-VOXEL] Chunk ", chunk_coords, " has ", get_voxel_count(), " voxels");
}

void VividSparseVoxelChunk::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_chunk_coords", "coords"), &VividSparseVoxelChunk::set_chunk_coords);
    ClassDB::bind_method(D_METHOD("get_chunk_coords"), &VividSparseVoxelChunk::get_chunk_coords);
    
    ClassDB::bind_method(D_METHOD("set_chunk_size", "size"), &VividSparseVoxelChunk::set_chunk_size);
    ClassDB::bind_method(D_METHOD("get_chunk_size"), &VividSparseVoxelChunk::get_chunk_size);
    
    ClassDB::bind_method(D_METHOD("set_biome_data", "data"), &VividSparseVoxelChunk::set_biome_data);
    ClassDB::bind_method(D_METHOD("set_heightmap_data", "data"), &VividSparseVoxelChunk::set_heightmap_data);
    
    ClassDB::bind_method(D_METHOD("set_lod_level", "level"), &VividSparseVoxelChunk::set_lod_level);
    ClassDB::bind_method(D_METHOD("get_lod_level"), &VividSparseVoxelChunk::get_lod_level);
    
    ClassDB::bind_method(D_METHOD("generate_sparse_voxels_from_heightmap"), &VividSparseVoxelChunk::generate_sparse_voxels_from_heightmap);
    ClassDB::bind_method(D_METHOD("generate_sparse_voxels_background"), &VividSparseVoxelChunk::generate_sparse_voxels_background);
    
    ClassDB::bind_method(D_METHOD("get_voxel", "x", "y", "z"), &VividSparseVoxelChunk::get_voxel);
    ClassDB::bind_method(D_METHOD("set_voxel", "x", "y", "z", "material"), &VividSparseVoxelChunk::set_voxel);
    
    ClassDB::bind_method(D_METHOD("generate_voxel_mesh"), &VividSparseVoxelChunk::generate_voxel_mesh);
    
    ClassDB::bind_method(D_METHOD("get_voxel_count"), &VividSparseVoxelChunk::get_voxel_count);
    ClassDB::bind_method(D_METHOD("print_voxel_stats"), &VividSparseVoxelChunk::print_voxel_stats);
    
    ClassDB::bind_method(D_METHOD("set_material_override", "material"), &VividSparseVoxelChunk::set_material_override);
}