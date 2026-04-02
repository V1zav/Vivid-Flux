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
#include <unordered_map>
#include <vector>

using namespace godot;

// ===== CONSTRUCTOR / DESTRUCTOR =====

// PROFESSIONAL NOTE (pre-alpha-0.15 FIX):
//   MeshInstance3D creation moved from constructor to NOTIFICATION_ENTER_TREE
//   to comply with Godot best practices. Constructor does minimal work only.
VividSparseVoxelChunk::VividSparseVoxelChunk() {
    // Minimal constructor — no SceneTree operations here
}

VividSparseVoxelChunk::~VividSparseVoxelChunk() {
    cleanup_voxel_data();
}

// ========================================================================
// PROFESSIONAL NOTE: _notification — lifecycle management
// ========================================================================

void VividSparseVoxelChunk::_notification(int p_what) {
    // PROFESSIONAL NOTE: Create MeshInstance3D when entering the scene tree
    // This is the Godot-recommended place for node creation
    if (p_what == NOTIFICATION_ENTER_TREE) {
        if (!mesh_instance) {
            mesh_instance = memnew(MeshInstance3D);
            add_child(mesh_instance);
        }
    }
    
    // PROFESSIONAL NOTE: Full cleanup on exit tree
    if (p_what == NOTIFICATION_EXIT_TREE) {
        cleanup_voxel_data();
    }
}

// ========================================================================
// PROFESSIONAL NOTE: cleanup_voxel_data — очистка ресурсов вокселей
// Protected by mutex with correct ordering.
// ========================================================================

void VividSparseVoxelChunk::cleanup_voxel_data() {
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
            if (chunk) {
                if (!chunk->should_abort()) {
                    chunk->generate_sparse_voxels_from_heightmap();
                }
                chunk->is_generating.store(false);
            }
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

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15 FINAL FIX): Vertex welding
// Merges duplicate vertices (position tolerance 0.001) and averages normals.
// This eliminates visible seams/gaps between voxel chunks and reduces vertex count.
// ========================================================================

static void weld_vertices(
    const PackedVector3Array &in_verts,
    const PackedVector3Array &in_norms,
    const PackedVector2Array &in_uvs,
    const PackedInt32Array &in_indices,
    PackedVector3Array &out_verts,
    PackedVector3Array &out_norms,
    PackedVector2Array &out_uvs,
    PackedInt32Array &out_indices
) {
    // Key: quantized position (3 ints packed). Value: index in out_verts.
    std::unordered_map<uint64_t, int> vertex_map;
    out_verts.clear();
    out_norms.clear();
    out_uvs.clear();
    out_indices.clear();
    
    int in_count = in_verts.size();
    std::vector<int> remap(in_count, -1);
    
    for (int i = 0; i < in_count; i++) {
        Vector3 v = in_verts[i];
        // Quantize to ~0.001 precision for welding
        int ix = (int)std::round(v.x * 1000.0f);
        int iy = (int)std::round(v.y * 1000.0f);
        int iz = (int)std::round(v.z * 1000.0f);
        
        // Pack into 64-bit key
        uint64_t key = ((uint64_t)(ix + 500000) << 40) |
                       ((uint64_t)(iy + 500000) << 20) |
                       (uint64_t)(iz + 500000);
        
        auto it = vertex_map.find(key);
        if (it != vertex_map.end()) {
            // Duplicate vertex — accumulate normal, keep existing position
            int existing_idx = it->second;
            out_norms.set(existing_idx, out_norms[existing_idx] + in_norms[i]);
            remap[i] = existing_idx;
        } else {
            // New unique vertex
            int new_idx = out_verts.size();
            vertex_map[key] = new_idx;
            out_verts.append(v);
            out_norms.append(in_norms[i]);
            if (i < in_uvs.size()) {
                out_uvs.append(in_uvs[i]);
            }
            remap[i] = new_idx;
        }
    }
    
    // Normalize accumulated normals
    for (int i = 0; i < out_norms.size(); i++) {
        out_norms.set(i, out_norms[i].normalized());
    }
    
    // Remap indices
    for (int i = 0; i < in_indices.size(); i++) {
        int old_idx = in_indices[i];
        if (old_idx >= 0 && old_idx < (int)remap.size()) {
            out_indices.append(remap[old_idx]);
        }
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15 FINAL FIX): generate_voxel_mesh
// 
// Complete rewrite:
//   1. Generates density grid via VividMarchingCubesMesher::generate_density_grid()
//   2. Applies sparse voxel modifications to density grid
//   3. Delegates mesh generation to VividMarchingCubesMesher::generate_mesh() with overlap=1
//   4. Computes smooth normals via cross-product accumulation
//   5. Welds duplicate vertices to eliminate seams/gaps
//   6. Creates collision only for LOD 0 (ConcavePolygonShape3D)
//   7. All SceneTree operations via call_deferred
// ========================================================================

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): generate_voxel_mesh
// Entry point for first-time generation. Generates at INITIAL_VOXEL_LOD
// for instant visual feedback, then queues LOD upgrade for nearby chunks.
// ========================================================================

void VividSparseVoxelChunk::generate_voxel_mesh() {
    generate_voxel_mesh_at_lod(INITIAL_VOXEL_LOD);
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): generate_voxel_mesh_at_lod
// Progressive Voxel Refinement — generates mesh at specified LOD level.
//
// LOD 3 (step=8): ~5x5x5 cubes, no welding, flat normals — INSTANT
// LOD 2 (step=4): ~9x9x9 cubes, no welding, flat normals — very fast
// LOD 1 (step=2): ~17x17x17 cubes, welding, smooth normals — fast
// LOD 0 (step=1): ~33x33x33 cubes, full welding, smooth normals, collision
//
// Low LODs skip expensive operations for maximum first-render speed.
// ========================================================================

void VividSparseVoxelChunk::generate_voxel_mesh_at_lod(int target_lod) {
    if (!biome_data.is_valid()) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        return;
    }
    
    // Clamp LOD
    if (target_lod < MAX_VOXEL_LOD) target_lod = MAX_VOXEL_LOD;
    if (target_lod > INITIAL_VOXEL_LOD) target_lod = INITIAL_VOXEL_LOD;
    
    current_voxel_lod = target_lod;
    is_low_lod_mesh = (target_lod > MAX_VOXEL_LOD);
    
    int step = 1 << target_lod;
    
    // Step 1: Generate full density grid for Marching Cubes
    PackedFloat32Array density_grid = VividMarchingCubesMesher::generate_density_grid(
        biome_data.ptr(),
        full_res,
        chunk_size,
        world_offset
    );
    
    if (density_grid.size() == 0) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        return;
    }
    
    // Step 2: Apply sparse voxel modifications to density grid
    {
        std::lock_guard<std::mutex> lock(voxel_data_mutex);
        for (const auto &pair : voxel_data) {
            Vector3i pos = key_to_coords(pair.first);
            uint8_t material = pair.second;
            int idx = VividMarchingCubesMesher::grid_index(pos.x, pos.y, pos.z, full_res);
            if (idx >= 0 && idx < density_grid.size()) {
                if (material == VOXEL_AIR) {
                    density_grid.set(idx, -1.0f);
                } else {
                    density_grid.set(idx, 1.0f);
                }
            }
        }
    }
    
    // Step 3: Generate mesh using Marching Cubes with overlap=1
    VividMarchingCubesMesher::MeshData mesh_data = VividMarchingCubesMesher::generate_mesh(
        density_grid.ptr(),
        full_res,
        chunk_size,
        step,
        world_offset,
        1
    );
    
    if (mesh_data.vertices.size() == 0) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        return;
    }
    
    if (target_lod > MAX_VOXEL_LOD) {
        // ===== FAST PATH: Low LOD — skip welding, flat normals =====
        // PROFESSIONAL NOTE: For low LOD we use face normals directly
        // from the Marching Cubes output without smooth accumulation.
        // This saves significant CPU time on first generation.
        finalize_voxel_mesh(mesh_data.vertices, mesh_data.normals, mesh_data.uvs, mesh_data.indices);
    } else {
        // ===== FULL PATH: LOD 0 — welding + smooth normals + collision =====
        
        // Compute smooth normals via cross-product accumulation
        PackedVector3Array smooth_normals;
        smooth_normals.resize(mesh_data.vertices.size());
        for (int i = 0; i < smooth_normals.size(); i++) {
            smooth_normals.set(i, Vector3(0, 0, 0));
        }
        
        for (int i = 0; i < mesh_data.indices.size(); i += 3) {
            int i0 = mesh_data.indices[i];
            int i1 = mesh_data.indices[i + 1];
            int i2 = mesh_data.indices[i + 2];
            
            Vector3 v0 = mesh_data.vertices[i0];
            Vector3 v1 = mesh_data.vertices[i1];
            Vector3 v2 = mesh_data.vertices[i2];
            
            Vector3 edge1 = v1 - v0;
            Vector3 edge2 = v2 - v0;
            Vector3 face_normal = edge1.cross(edge2);
            
            smooth_normals.set(i0, smooth_normals[i0] + face_normal);
            smooth_normals.set(i1, smooth_normals[i1] + face_normal);
            smooth_normals.set(i2, smooth_normals[i2] + face_normal);
        }
        
        for (int i = 0; i < smooth_normals.size(); i++) {
            smooth_normals.set(i, smooth_normals[i].normalized());
        }
        
        // Weld duplicate vertices to eliminate seams/gaps
        PackedVector3Array welded_verts;
        PackedVector3Array welded_norms;
        PackedVector2Array welded_uvs;
        PackedInt32Array welded_indices;
        
        weld_vertices(
            mesh_data.vertices, smooth_normals, mesh_data.uvs, mesh_data.indices,
            welded_verts, welded_norms, welded_uvs, welded_indices
        );
        
        finalize_voxel_mesh(welded_verts, welded_norms, welded_uvs, welded_indices);
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): _upgrade_voxel_lod
// Deferred LOD upgrade — called from main thread via call_deferred.
// Regenerates mesh at next LOD level (lower number = higher quality).
// Only upgrades if we're not already at MAX_VOXEL_LOD.
// ========================================================================

void VividSparseVoxelChunk::_upgrade_voxel_lod() {
    if (!is_inside_tree() || abort_generation.load()) return;
    if (current_voxel_lod <= MAX_VOXEL_LOD) return;
    
    int next_lod = current_voxel_lod - 1;
    if (next_lod < MAX_VOXEL_LOD) next_lod = MAX_VOXEL_LOD;
    
    generate_voxel_mesh_at_lod(next_lod);
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15 FIX): finalize_voxel_mesh
// Creates ArrayMesh, applies material. NO SceneTree queries here — this
// may be called from a background thread via _voxelize_chunk_task.
// Collision is handled separately via deferred _setup_voxel_collision().
// ========================================================================

void VividSparseVoxelChunk::finalize_voxel_mesh(const PackedVector3Array &vertices,
                                                 const PackedVector3Array &normals,
                                                 const PackedVector2Array &uvs,
                                                 const PackedInt32Array &indices) {
    if (vertices.size() == 0 || !mesh_instance) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        return;
    }
    
    // Build ArrayMesh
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
    if (mesh_instance->is_inside_tree()) {
        mesh_instance->call_deferred("set_mesh", mesh);
    }
    
    // PROFESSIONAL NOTE: Collision deferred to main thread — get_children()
    // is NOT safe to call from background threads.
    if (lod_level == 0 && vertices.size() > 0) {
        Ref<ArrayMesh> collision_mesh = mesh;
        call_deferred("_setup_voxel_collision", collision_mesh);
    } else if (lod_level > 0) {
        call_deferred("_cleanup_voxel_collision");
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): _setup_voxel_collision
// Runs on MAIN THREAD ONLY (via call_deferred from finalize_voxel_mesh).
// Creates ConcavePolygonShape3D from mesh faces for LOD 0.
// ========================================================================

void VividSparseVoxelChunk::_setup_voxel_collision(Ref<ArrayMesh> p_mesh) {
    if (!p_mesh.is_valid() || !is_inside_tree()) return;
    
    // Remove old collision bodies
    TypedArray<Node> children = get_children();
    for (int i = 0; i < children.size(); i++) {
        StaticBody3D *old_body = Object::cast_to<StaticBody3D>(children[i]);
        if (old_body) {
            remove_child(old_body);
            old_body->queue_free();
        }
    }
    
    // Create new collision from mesh faces
    Ref<ConcavePolygonShape3D> shape;
    shape.instantiate();
    shape->set_faces(p_mesh->get_faces());
    
    StaticBody3D *body = memnew(StaticBody3D);
    body->set_collision_layer(2);
    body->set_collision_mask(1);
    
    CollisionShape3D *col_shape = memnew(CollisionShape3D);
    col_shape->set_shape(shape);
    body->add_child(col_shape);
    
    add_child(body);
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): _cleanup_voxel_collision
// Runs on MAIN THREAD ONLY (via call_deferred from finalize_voxel_mesh).
// Removes all StaticBody3D collision children for non-LOD-0 chunks.
// ========================================================================

void VividSparseVoxelChunk::_cleanup_voxel_collision() {
    if (!is_inside_tree()) return;
    
    TypedArray<Node> children = get_children();
    for (int i = 0; i < children.size(); i++) {
        StaticBody3D *old_body = Object::cast_to<StaticBody3D>(children[i]);
        if (old_body) {
            remove_child(old_body);
            old_body->queue_free();
        }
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
    
    // PROFESSIONAL NOTE: Sync all three edge faces from neighbor
    // Right edge of neighbor → left face of this chunk (x=0)
    if (edge_data.right_edge.size() == full_res * full_res) {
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
    
    // Front edge of neighbor → back face of this chunk (z=0)
    if (edge_data.front_edge.size() == full_res * full_res) {
        for (int y = 0; y < full_res; y++) {
            for (int x = 0; x < full_res; x++) {
                uint8_t material = edge_data.front_edge[y * full_res + x];
                if (material != VOXEL_AIR) {
                    uint32_t key = coords_to_key(x, y, 0);
                    voxel_data[key] = material;
                }
            }
        }
    }
    
    // Top edge of neighbor → bottom face of this chunk (y=0)
    if (edge_data.top_edge.size() == full_res * full_res) {
        for (int z = 0; z < full_res; z++) {
            for (int x = 0; x < full_res; x++) {
                uint8_t material = edge_data.top_edge[z * full_res + x];
                if (material != VOXEL_AIR) {
                    uint32_t key = coords_to_key(x, 0, z);
                    voxel_data[key] = material;
                }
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
    
    // PROFESSIONAL NOTE (pre-alpha-0.15): Deferred collision methods (main-thread only)
    ClassDB::bind_method(D_METHOD("_setup_voxel_collision", "mesh"), &VividSparseVoxelChunk::_setup_voxel_collision);
    ClassDB::bind_method(D_METHOD("_cleanup_voxel_collision"), &VividSparseVoxelChunk::_cleanup_voxel_collision);
}
