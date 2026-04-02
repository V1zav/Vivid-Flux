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

namespace godot {
    class ArrayMesh;
    class StaticBody3D;
    class Material;
    class ShaderMaterial;
    class VividBiomeData;
    class VividTerrainManager;
    class VividSparseVoxelChunk;
}

namespace godot {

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

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividTerrainChunk();
    ~VividTerrainChunk();

    MeshInstance3D *mesh_instance = nullptr;

    bool has_collision = false; 
    std::atomic<bool> is_generating{false};  // PROFESSIONAL NOTE: atomic для thread-safety
    bool collision_queued = false;
    bool in_collision_queue = false;
    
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
    
    struct ChunkGenerationData {
        ObjectID chunk_id;
        PackedVector3Array vertices;
        PackedVector3Array normals;
        PackedVector2Array uvs;
        PackedInt32Array indices;
        PackedFloat32Array height_data;
        EdgeHeights edge_heights;
        int lod_level;
        bool valid;
        
        ChunkGenerationData() : valid(false) {}
    };

    // PROFESSIONAL NOTE: Static utility for edge synchronization — eliminates code duplication
    static void sync_chunk_edges(PackedFloat32Array &data, int full_res,
                                  const Vector2i &coords,
                                  const HashMap<Vector2i, EdgeHeights> &edge_cache);

    void apply_generated_data(const ChunkGenerationData &data);

    struct GenerationResult {
        ObjectID id;
        Ref<ArrayMesh> mesh;
    };
    
    bool load_from_cache();
    void save_to_cache();
    
    void _on_collision_ready();

    void generate_chunk_optimized();
    void create_collision();
    void remove_collision();
    bool has_collision_node() const { return static_body != nullptr; }
    void debug_heights_summary();
    void _log_mesh_ready(int surface_count);
    
    void _finalize_chunk_generation(Ref<ArrayMesh> p_mesh);
    
    Ref<ArrayMesh> create_chunk_mesh_optimized();
    
    void generate_chunk_data();
    void finalize_chunk_mesh(const ChunkGenerationData &data);
    
    // PROFESSIONAL NOTE: Build mesh from height_data_cache (works for any LOD)
    void build_mesh_from_cache();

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
    
    // PROFESSIONAL NOTE: Get or create sparse voxel layer (lazy creation)
    VividSparseVoxelChunk* get_or_create_sparse_voxel_chunk();
    
    // PROFESSIONAL NOTE: Upgrade this chunk from heightmap to voxel (seamless replacement)
    void upgrade_to_voxel();
    
    // PROFESSIONAL NOTE: Check if chunk has been voxelized
    bool get_is_voxelized() const { return is_voxelized; }
};

}

#endif