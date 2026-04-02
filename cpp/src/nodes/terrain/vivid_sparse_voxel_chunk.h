#ifndef VIVID_SPARSE_VOXEL_CHUNK_H
#define VIVID_SPARSE_VOXEL_CHUNK_H

// PROFESSIONAL NOTE: VividSparseVoxelChunk — sparse voxel layer on top of heightmap
// Hybrid system: fast heightmap generation + dynamic sparse voxels for caves/overhangs
// Thread-safe, uses WorkerThreadPool for background processing

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/variant/vector3i.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <atomic>
#include <mutex>
#include <vector>
#include <unordered_map>

namespace godot {
    class VividBiomeData;
    class VividTerrainManager;
    struct VividVoxelModification;
}

namespace godot {

// PROFESSIONAL NOTE: Material IDs for sparse voxels
enum VoxelMaterial {
    VOXEL_AIR = 0,
    VOXEL_STONE = 1,
    VOXEL_DIRT = 2,
    VOXEL_GRASS = 3,
    VOXEL_CRYSTAL = 4,
    VOXEL_ETHER = 5
};

// PROFESSIONAL NOTE: Custom hash for Vector3i (needed for unordered_map)
struct Vector3iHash {
    size_t operator()(const Vector3i& v) const {
        // Simple hash combining x, y, z
        size_t h1 = std::hash<int>()(v.x);
        size_t h2 = std::hash<int>()(v.y);
        size_t h3 = std::hash<int>()(v.z);
        return h1 ^ (h2 << 1) ^ (h3 << 2);
    }
};

class VividSparseVoxelChunk : public Node3D {
    GDCLASS(VividSparseVoxelChunk, Node3D)

private:
    // PROFESSIONAL NOTE: Chunk parameters
    Vector2i chunk_coords;
    int chunk_size = 32;
    int full_res = 33; // chunk_size + 1
    
    // PROFESSIONAL NOTE: Biome reference
    Ref<VividBiomeData> biome_data;
    VividTerrainManager *terrain_manager = nullptr;
    
    // PROFESSIONAL NOTE: Sparse voxel storage
    // Key: local coordinates within chunk (x + y*full_res + z*full_res*full_res)
    // Value: material_id (0 = air, 1 = stone, etc.)
    std::unordered_map<uint32_t, uint8_t> voxel_data;
    mutable std::mutex voxel_data_mutex;
    
    // PROFESSIONAL NOTE: Heightmap cache (from parent class compatibility)
    PackedFloat32Array height_data_cache;
    
    // PROFESSIONAL NOTE: Mesh instance for voxel geometry
    MeshInstance3D *mesh_instance = nullptr;
    
    // PROFESSIONAL NOTE: Generation state
    std::atomic<bool> is_generating{false};
    std::atomic<bool> abort_generation{false};
    
    // PROFESSIONAL NOTE: LOD support
    int lod_level = 0;
    
    // PROFESSIONAL NOTE (pre-alpha-0.15): Progressive Voxel Refinement
    // Tracks the LOD of the currently displayed voxel mesh.
    // Initially generates at low LOD (fast), then upgrades to full quality.
    int current_voxel_lod = 3; // Start at lowest LOD (will be upgraded)
    bool is_low_lod_mesh = true;
    
    static const int INITIAL_VOXEL_LOD = 3; // step=8, ~5x5x5 cubes — instant
    static const int MAX_VOXEL_LOD = 0;     // step=1, full quality
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Lazy sparse voxel data
    // Only create the full sparse voxel structure when actually needed (in voxelize task)
    // For initial low-LOD, we use a simplified path without full sparse structure
    bool has_sparse_data = false;
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Deduplication flags
    // Prevents the same chunk from being queued for voxelize/upgrade multiple times
    bool is_queued_for_voxelize_flag = false;
    bool is_queued_for_upgrade_flag = false;
    
    // PROFESSIONAL NOTE: Edge data for seamless chunk boundaries
    struct EdgeVoxelData {
        std::vector<uint8_t> right_edge;  // x = chunk_size
        std::vector<uint8_t> front_edge;  // z = chunk_size
        std::vector<uint8_t> top_edge;    // y = chunk_size
        bool valid = false;
    };
    EdgeVoxelData edge_voxel_data;
    
    // PROFESSIONAL NOTE: World offset for this chunk
    Vector3 world_offset;

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividSparseVoxelChunk();
    ~VividSparseVoxelChunk();
    
    // ===== SETUP =====
    void set_chunk_coords(const Vector2i &p_coords);
    Vector2i get_chunk_coords() const { return chunk_coords; }
    
    void set_chunk_size(int p_size);
    int get_chunk_size() const { return chunk_size; }
    
    void set_biome_data(const Ref<VividBiomeData> &p_data);
    void set_terrain_manager(VividTerrainManager *p_mgr) { terrain_manager = p_mgr; }
    
    void set_lod_level(int p_level);
    int get_lod_level() const { return lod_level; }
    
    // ===== HEIGHTMAP COMPATIBILITY =====
    // PROFESSIONAL NOTE: Set heightmap data from legacy system
    void set_heightmap_data(const PackedFloat32Array &p_data);
    PackedFloat32Array get_heightmap_data() const { return height_data_cache; }
    
    // ===== SPARSE VOXEL GENERATION =====
    // PROFESSIONAL NOTE: Generate sparse voxels below heightmap surface
    // This is the main hybrid generation method
    void generate_sparse_voxels_from_heightmap();
    
    // PROFESSIONAL NOTE: Background generation via WorkerThreadPool
    void generate_sparse_voxels_background();
    
    // PROFESSIONAL NOTE: Cleanup resources on destruction
    void cleanup_voxel_data();
    
    // ===== VOXEL DATA ACCESS =====
    // PROFESSIONAL NOTE: Thread-safe voxel access
    uint8_t get_voxel(int local_x, int local_y, int local_z) const;
    void set_voxel(int local_x, int local_y, int local_z, uint8_t material);
    
    // PROFESSIONAL NOTE: Check if voxel exists at position
    bool has_voxel(int local_x, int local_y, int local_z) const;
    
    // PROFESSIONAL NOTE: Get/set voxels using Vector3i
    uint8_t get_voxel_at(const Vector3i &local_pos) const;
    void set_voxel_at(const Vector3i &local_pos, uint8_t material);
    
    // ===== MODIFICATION SYSTEM =====
    // PROFESSIONAL NOTE: Apply player modifications to sparse voxels
    void apply_modification(const VividVoxelModification &mod);
    
    // ===== MESH GENERATION =====
    // PROFESSIONAL NOTE: Generate mesh from sparse voxels using Marching Cubes
    void generate_voxel_mesh();
    
    // PROFESSIONAL NOTE (pre-alpha-0.15): Progressive Voxel Refinement
    // Generate mesh at specific LOD level. Low LODs skip welding/normals for speed.
    void generate_voxel_mesh_at_lod(int target_lod);
    
    // PROFESSIONAL NOTE: Check if this chunk needs LOD upgrade
    bool needs_lod_upgrade() const { return current_voxel_lod > MAX_VOXEL_LOD && is_low_lod_mesh; }
    int get_current_voxel_lod() const { return current_voxel_lod; }
    
    // PROFESSIONAL NOTE: Finalize mesh in main thread
    void finalize_voxel_mesh(const PackedVector3Array &vertices,
                            const PackedVector3Array &normals,
                            const PackedVector2Array &uvs,
                            const PackedInt32Array &indices);
    
    // PROFESSIONAL NOTE: Deferred LOD upgrade (main thread)
    void _upgrade_voxel_lod();
    
    // ===== EDGE SYNCHRONIZATION =====
    // PROFESSIONAL NOTE: Compute edge data for seamless boundaries
    void compute_edge_voxel_data();
    
    // PROFESSIONAL NOTE: Get edge data for neighbor synchronization
    EdgeVoxelData get_edge_voxel_data() const { return edge_voxel_data; }
    
    // PROFESSIONAL NOTE: Set edge data from neighbor
    void set_edge_voxel_data_from_neighbor(const EdgeVoxelData &edge_data);
    
    // ===== UTILITY =====
    // PROFESSIONAL NOTE: Convert 3D local coords to hash key
    uint32_t coords_to_key(int x, int y, int z) const;
    
    // PROFESSIONAL NOTE: Convert hash key to 3D local coords
    Vector3i key_to_coords(uint32_t key) const;
    
    // PROFESSIONAL NOTE: Get world position from local coords
    Vector3 get_world_position(int local_x, int local_y, int local_z) const;
    
    // ===== STATE =====
    bool is_generating_voxels() const { return is_generating.load(); }
    bool should_abort() const { return abort_generation.load(); }
    
    // ===== MATERIAL =====
    void set_material_override(const Ref<Material> p_material);
    
    // ===== COLLISION (deferred, main-thread only) =====
    // PROFESSIONAL NOTE (pre-alpha-0.15): These are called via call_deferred
    // from finalize_voxel_mesh() which may run on a background thread.
    // get_children() and add_child() are NOT thread-safe — must be main thread.
    void _setup_voxel_collision(Ref<ArrayMesh> p_mesh);
    void _cleanup_voxel_collision();
    
    // ===== DEBUG =====
    int get_voxel_count() const;
    void print_voxel_stats() const;
};

}

#endif // VIVID_SPARSE_VOXEL_CHUNK_H