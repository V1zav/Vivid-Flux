#ifndef VIVID_TERRAIN_CHUNK_H
#define VIVID_TERRAIN_CHUNK_H

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/templates/vector.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <atomic>
#include <mutex>
#include "../../data/resources/vivid_biome_data.h"

namespace godot {
    class ArrayMesh;
    class StaticBody3D;
    class Material;
    class ShaderMaterial;
    class VividTerrainManager;
    class VividSparseVoxelChunk;
}

namespace godot {

// PROFESSIONAL NOTE: VoxelRenderMode — hybrid rendering strategy.
// Placed here because vivid_terrain_chunk.h is included by all subsystem headers.
enum VoxelRenderMode {
    HEIGHTMAP_ONLY = 0,
    DEPTH_AWARE = 1,
    FULL_VOXEL = 2
};

// Which mesher turns the density grid into triangles. Orthogonal to VoxelRenderMode:
// the render mode decides how much of the grid is meshed, this decides how.
// Runtime-switchable via VividTerrainManager::voxel_mesh_algorithm; snapshotted into the
// worker task POD at dispatch so a worker never reads live manager state.
enum VoxelMeshAlgorithm {
    MESH_ALGO_MARCHING_CUBES = 0, // lookup-table MC + smooth normals + vertex weld
    MESH_ALGO_SURFACE_NETS = 1    // one vertex per crossed cell, gradient normals, no weld
};


class VividTerrainChunk : public Node3D {
    GDCLASS(VividTerrainChunk, Node3D)

private:
    Vector2i chunk_coords;
    int chunk_size = 32;
    float world_offset_x = 0.0f;
    float world_offset_z = 0.0f;
    
    PackedFloat32Array height_data_cache;
    
    Ref<VividBiomeData> biome_data;
    StaticBody3D *static_body = nullptr; 
    
    int lod_level = 0;
    int lod_stride = 1;
    
    int chunk_spectrum = 0;
    
    Ref<Material> terrain_material_cache;
    
    VividTerrainManager *terrain_manager = nullptr;
    
    void set_instance_shader_parameters();
    void setup_biome_texture_array(const Ref<ShaderMaterial> &shader_material);

    // PROFESSIONAL NOTE: Compute edge heights from current height_data_cache
    void compute_edge_heights_from_data();
    void _build_from_heights(); // edge sync + publish + heightmap mesh; every heightmap source

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividTerrainChunk();
    ~VividTerrainChunk();

    MeshInstance3D *mesh_instance = nullptr;
    bool hide_heightmap_mesh = false;  // Editor diagnostic: hide heightmap mesh when voxel mesh is ready

    bool has_collision = false;
    std::atomic<bool> is_generating{false};  // PROFESSIONAL NOTE: atomic для thread-safety
    bool collision_queued = false;
    bool in_collision_queue = false;
    bool voxel_collision_active = false;  // P0-round2: tracks whether voxel collision body exists
    
    std::atomic<bool> abort_generation{false};
    
    enum GenerationState {
        PENDING,
        GENERATING,
        DATA_READY,
        MESH_BUILT
    };
    std::atomic<GenerationState> generation_state{PENDING};
    
    // Высоты на границах (для синхронизации с соседями)
    struct EdgeHeights {
        PackedFloat32Array right_edge;  // x = chunk_size (для правого соседа)
        PackedFloat32Array front_edge; // z = chunk_size (для переднего соседа)
        bool valid = false;
    };
    
    // PROFESSIONAL NOTE: Static utility for edge synchronization — eliminates code duplication
    static void sync_chunk_edges(PackedFloat32Array &data, int full_res,
                                  const Vector2i &coords,
                                  const HashMap<Vector2i, EdgeHeights> &edge_cache);

    struct GenerationResult {
        ObjectID id;
        Ref<ArrayMesh> mesh;
    };
    
    void _on_collision_ready();

    void generate_chunk_optimized();
    void create_collision();
    void remove_collision();
    bool has_collision_node() const { return static_body != nullptr; }
    // P0-round2: Check if voxel collision (StaticBody3D on VividSparseVoxelChunk) exists
    bool has_voxel_collision() const { return voxel_collision_active; }
    void set_voxel_collision_active(bool p_active) { voxel_collision_active = p_active; }
    void debug_heights_summary();
    
    void _finalize_chunk_generation(Ref<ArrayMesh> p_mesh);
    
    // HM-WORKER: main-thread landing point for a heightmap computed by VividVoxelJobs.
    void apply_generated_heightmap(const PackedFloat32Array &p_heights);
    // Bumped by every heightmap request; a result carrying an older epoch is stale. Main thread.
    uint32_t heightmap_epoch = 0;
    
    // PROFESSIONAL NOTE: Build mesh from height_data_cache (works for any LOD)
    // EDIT-HM: when the sparse layer holds terrain edits, the mesh uses the carved heights
    // (VividVoxelEdits::carve_height) — far chunks that render no voxels still show craters.
    // p_requeue_voxelize=false when called from the voxel result path (would loop).
    void build_mesh_from_cache(bool p_requeue_voxelize = true);
    // Rebuilds the heightmap mesh if the sparse layer's edits changed since it was built.
    // Main thread. Called when the voxel pass leaves the heightmap as the visible surface.
    void refresh_carved_heightmap();
    // Editor only: (re)reads this chunk's saved player edits, creating the layer that holds them.
    void sync_saved_edits(bool p_rebuild);
    uint32_t heightmap_edit_revision = 0; // edits revision the heightmap mesh was carved with

    void set_chunk_coords(const Vector2i &p_coords);
    Vector2i get_chunk_coords() const { return chunk_coords; }
    
    void set_biome_data(const Ref<VividBiomeData> &p_data);
    void set_chunk_size(int p_size);
    int get_chunk_size() const { return chunk_size; }
    
    // PROFESSIONAL NOTE: Full cleanup on exit tree — clear density_grid and mesh
    void cleanup_resources();
    
    void set_lod_level(int p_level) { lod_level = p_level; }
    int get_lod_level() const { return lod_level; }
    
    void set_lod_stride(int p_stride) { lod_stride = p_stride; }
    int get_lod_stride() const;

    void set_material_override(const Ref<Material> p_material);
    
    void set_terrain_manager(VividTerrainManager *mgr) { terrain_manager = mgr; }
    
    // PROFESSIONAL NOTE: height_data_cache используется напрямую вместо cached_heightmap
    void set_cached_heightmap(const PackedFloat32Array &data) { height_data_cache = data; }
    PackedFloat32Array get_cached_heightmap() const { return height_data_cache; }
    
    // FIX #19: edge_heights теперь приватный — не дублирует edge_height_cache менеджера
    // Вычисляется через compute_edge_heights_from_data() и копируется в менеджер
    EdgeHeights edge_heights;
    
    // ===== VOXEL SUPPORT =====
    // PROFESSIONAL NOTE: Hybrid heightmap-first + lazy voxel upgrade
    bool is_voxelized = false;
    VividSparseVoxelChunk* sparse_voxel_chunk = nullptr;
    // P0-LIFE: Tracks in-flight worker tasks that use sparse_voxel_chunk.
    // cleanup_resources() must NOT queue_free sparse_voxel_chunk while > 0.
    std::atomic<int> worker_task_count{0};
    
    // PROFESSIONAL NOTE: Get or create sparse voxel layer (lazy creation)
    VividSparseVoxelChunk* get_or_create_sparse_voxel_chunk();
    
    // PROFESSIONAL NOTE: Check if chunk has been voxelized
    bool get_is_voxelized() const { return is_voxelized; }

    // Editor diagnostic: hide heightmap mesh when voxel mesh is active
    void set_hide_heightmap_mesh(bool p_hide) {
        hide_heightmap_mesh = p_hide;
        if (mesh_instance) {
            mesh_instance->set_visible(!p_hide);
        }
    }
    bool get_hide_heightmap_mesh() const { return hide_heightmap_mesh; }
};

}

#endif