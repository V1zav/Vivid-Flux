#ifndef VIVID_SPARSE_VOXEL_CHUNK_H
#define VIVID_SPARSE_VOXEL_CHUNK_H

// PROFESSIONAL NOTE: VividSparseVoxelChunk — sparse voxel layer on top of heightmap
// Hybrid system: fast heightmap generation + dynamic sparse voxels for caves/overhangs
// Thread-safe, uses WorkerThreadPool for background processing

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/variant/rid.hpp>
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
#include "vivid_voxel_edits.h"

namespace godot {
    class VividBiomeData;
    class VividTerrainManager;
    struct VividVoxelModification;
    // Only ever held as pointers here; the definitions are included in the .cpp.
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
    
    // Player deformations for this chunk: a sparse signed-distance override applied over the
    // analytic density field. Owns its own mutex.
    //
    // Replaces `std::unordered_map<uint32_t, uint8_t> voxel_data`, which stored a material byte
    // per carved sample. That store was also unreachable in practice — its only writer was
    // set_voxel(), and nothing in the project called it — so swapping it cannot change existing
    // behaviour. See vivid_voxel_edits.h for why signed distances rather than a binary mask.
    VividVoxelEdits edits;

    // ===== PERSISTENT BRICK COLLISION =====
    // The body and its per-brick shapes SURVIVE a remesh. Rebuilding them wholesale is what
    // kept the stutter alive after the collision was already split into bricks: splitting the
    // BVH into N small trees does not help if all N are still rebuilt on every edit. Keeping
    // the nodes lets a deformation touch only the shapes whose brick actually changed.
    //
    // COL-SERVER (2026-12-20): one PhysicsServer3D static body per chunk and one concave shape
    // per brick, held as RIDs — no StaticBody3D / CollisionShape3D nodes. The nodes cost ~90%
    // of a rebuild (creation + tree insertion; set_faces itself was 0.2 of 3.3 ms) and, with
    // Debug -> Visible Collision Shapes on, Godot built a debug mesh per shape node (x6).
    // Debug visualisation of these colliders is therefore not drawn by the editor.
    // Body shape indices are dense: shape_keys[i] is the brick of body shape i; removal swaps
    // the last shape into the hole.
    RID collision_body;
    std::unordered_map<int64_t, RID> brick_shapes;
    std::vector<int64_t> shape_keys;
    // Bricks a brush has written that the collider does not reflect yet, each mapped to the
    // edit revision that last dirtied it. Main-thread only: brushes are applied from gameplay
    // and consumed in _setup_voxel_collision, both on the main thread, so this needs no lock
    // (unlike `edits`, which a worker reads).
    //
    // EDIT-REV: a collider rebuild from a mesh stamped with revision R retires only the entries
    // with revision <= R. It used to be a plain set cleared by ANY result, so a mesh snapshotted
    // before a brush landed would wipe that brush's dirty bricks and the mesh that did contain
    // the cut found nothing to rebuild incrementally.
    std::unordered_map<int64_t, uint32_t> dirty_bricks;

    // Edit revision last written to (or read from) disk. edits.revision() != this means the
    // chunk has cuts that would be lost on unload.
    uint32_t persisted_edit_revision = 0;

    // Edit revision the live collider was last built from. In FULL_VOXEL (the only mode with a
    // voxel collider) the mesh is always step 1, so a remesh with no dirty bricks and the same
    // revision is geometrically identical and the collider is kept as is. Streaming / LOD
    // results used to rebuild every brick of the chunk anyway — the single biggest main-thread
    // cost in a play session (287 full rebuilds, avg 25 ms, in 133 s).
    uint32_t mesh_edit_revision = 0; // edits the applied mesh was built from
    uint32_t collider_edit_revision = 0;
    
    // PROFESSIONAL NOTE: Heightmap cache (from parent class compatibility)
    PackedFloat32Array height_data_cache;
    
    // PROFESSIONAL NOTE: Mesh instance for voxel geometry
    MeshInstance3D *mesh_instance = nullptr;

    // MATERIAL FIX (2026-08-12): the terrain material is assigned in
    // get_or_create_sparse_voxel_chunk() BEFORE the deferred add_child, i.e. before
    // NOTIFICATION_ENTER_TREE creates mesh_instance — so set_material_override() was a no-op
    // and the voxel mesh rendered with Godot's default material (looked wrong vs the heightmap
    // mesh). We now cache the material and (re)apply it whenever mesh_instance becomes valid.
    Ref<Material> material_override_cache;
    
    // PROFESSIONAL NOTE: Generation state
    std::atomic<bool> is_generating{false};
    std::atomic<bool> abort_generation{false};
    
    // PROFESSIONAL NOTE: LOD support
    int lod_level = 0;
    
    // PROFESSIONAL NOTE (pre-alpha-0.16): Hybrid render mode
    // Determines how this chunk is rendered based on distance to player
    int voxel_render_mode = 0; // 0=HEIGHTMAP_ONLY, 1=DEPTH_AWARE, 2=FULL_VOXEL
    float distance_to_player = 0.0f; // Cached distance for render mode selection
    
    // PROFESSIONAL NOTE: Tracks the LOD of the currently displayed voxel mesh.
    // ATOMIC (2026-08-11): written by CPU-only mesh gen that may run on a worker thread
    // (generate_voxel_mesh_data) and read on the main thread (LOD maintenance / dedup guard).
    // Atomic load/store prevents torn reads that previously corrupted LOD decisions.
    std::atomic<int> current_voxel_lod{3};   // 0 = finest (step=1), INITIAL_VOXEL_LOD = coarsest
    std::atomic<bool> is_low_lod_mesh{true};
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Lazy sparse voxel data
    // Only create the full sparse voxel structure when actually needed (in voxelize task)
    // For initial low-LOD, we use a simplified path without full sparse structure
    bool has_sparse_data = false;
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Deduplication flags
    // Prevents the same chunk from being queued for voxelize/upgrade multiple times
    bool is_queued_for_voxelize_flag = false;
    bool is_queued_for_upgrade_flag = false;
    
    // PROFESSIONAL NOTE: World offset for this chunk
    Vector3 world_offset;

    // ===== BASE-CACHE (2026-12-20) =====
    // The density grid BEFORE edits from the last Surface Nets sample. Sampling the noise is
    // ~75% of a remesh (measured: 5.4 ms sample vs 1.9 ms mesh vs ~0 ms apply edits), and a
    // brush changes only the edits — so a re-mesh at the same grid placement copies this and
    // re-applies the edits instead of re-sampling. Keyed by everything the sample depends on;
    // a deeper excavation floor (taller grid) or new heights simply miss and re-sample.
    // Ownership: touched only inside generate_voxel_mesh_data, i.e. by the one worker holding
    // this chunk's claim (claim-gate); cleared in cleanup_voxel_data, which EXIT_TREE runs only
    // after waiting out a claimed worker. ~230 KB per voxel chunk.
    struct BaseDensityCache {
        std::vector<float> density;
        int size_xz = 0, size_y = 0, halo = 0, step = 0;
        Vector3 world_origin;
        float scale_xz = 1.0f;
        uint64_t height_hash = 0;
        const void *biome = nullptr;
    } base_cache;

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    // PROFESSIONAL NOTE (P1.3): Public LOD constants — VividTerrainManager worker
    // tasks reference these when dispatching voxelization/LOD-upgrade jobs.
    static const int INITIAL_VOXEL_LOD = 3; // step=8, ~5x5x5 cubes — instant
    static const int MAX_VOXEL_LOD = 0;     // step=1, full quality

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
    
    
    // PROFESSIONAL NOTE: Cleanup resources on destruction
    void cleanup_voxel_data();
    
    // ===== DEFORMATION =====
    // Hard CSG brushes. Coordinates are WORLD space — a brush that straddles a chunk border is
    // applied to each chunk it touches, and each stores only its own lattice points.
    // Returns the world voxel AABB written, so the caller can mark the bricks it dirtied.
    VividEditBounds carve_sphere(const Vector3 &p_center, float p_radius, double p_time = 0.0);
    VividEditBounds carve_box(const Vector3 &p_center, const Vector3 &p_half_extents,
                              const Basis &p_basis = Basis(), double p_time = 0.0);
    VividEditBounds carve_cone(const Vector3 &p_apex, float p_slope, float p_height, double p_time = 0.0);
    // ISLANDS: solid samples that broke off (VividDebris).
    void remove_runs(const std::vector<VividVoxelEdits::Run> &p_runs);
    // EDIT-LAYER: ground put down or pressed in.
    void add_layers(const std::vector<VividVoxelEdits::Layer> &p_layers, double p_time);
    bool has_edits() const { return !edits.is_empty(); }
    // The edit revision the player sees and stands on: mesh, and collider where there is one.
    uint32_t applied_edit_revision() const;
    uint32_t get_edit_revision() const { return edits.revision(); }

    // ===== EDIT PERSISTENCE (EDIT-PERSIST, main thread) =====
    // True when the edit store changed since it was last saved or loaded.
    bool has_unsaved_edits() const { return edits.revision() != persisted_edit_revision; }
    // Writes the edits through terrain_manager->persistence if they changed since the last
    // save/load. Called on EXIT_TREE (before cleanup clears the store), and by the manager
    // before a seed switch or shutdown detaches the chunks. No-op without a manager.
    void persist_edits();
    // Loads this chunk's saved edits, if any. Called once, right after creation.
    void restore_edits();
    // Editor: takes the file as it is now, a missing one meaning no edits.
    void reload_edits();

    // CROSS-CHUNK FLOOR. Lowers the depth this chunk's density slab must reach, WITHOUT
    // carving anything. The manager calls it on every chunk a brush is coupled to, which is a
    // strictly wider set than the chunks the brush wrote a lattice point into -- see the GRID
    // FLOOR note in vivid_voxel_edits.h for the hole that opens when two neighbours disagree.
    void require_floor_y(float p_world_y) { edits.require_floor_y(p_world_y); }

    // Worst-case world distance a chunk's density grid reaches BEYOND its own X/Z footprint.
    // Surface Nets samples a halo of 2*step cells on each side (the MICRO-GAP FIX inside
    // generate_voxel_mesh_data), so two chunks are COUPLED -- they share the samples their seam
    // is built from -- exactly when their footprints come within this distance of each other.
    // This is the radius a brush has to be broadcast over, and it is far wider than the two
    // world units the brush code used to assume.
    //
    // Taken at the COARSEST lod rather than a chunk's live one on purpose: a chunk that is fine
    // today gets re-meshed coarse when the player walks away, and it would then read halo cells
    // whose edits it was never given.
    static float max_grid_halo_world(int p_chunk_size);

private:
    // The lattice AABB this chunk can ever sample: its own X/Z footprint widened by the halo.
    // Brushes are clipped to it so a chunk stores only the edits it can read back.
    VividEditBounds _sampled_region() const;

public:

    // Brick key shared by the brush and the collision bucketing. They MUST agree, or a brush
    // would mark one brick dirty and the bucketer would rebuild a different one.
    // X/Z are chunk-local (mesh space), Y is world — matching how the mesher emits vertices.
    static int64_t brick_key(int64_t bx, int64_t by, int64_t bz) {
        return ((bx + 0x40000) << 40) | ((by + 0x40000) << 20) | (bz + 0x40000);
    }
    
    // PROFESSIONAL NOTE (pre-alpha-0.16): Render mode accessors
    void set_voxel_render_mode(int p_mode) { voxel_render_mode = p_mode; }
    int get_voxel_render_mode() const { return voxel_render_mode; }
    void set_distance_to_player(float p_dist) { distance_to_player = p_dist; }
    float get_distance_to_player() const { return distance_to_player; }
    
    // PROFESSIONAL NOTE: Check if this chunk needs LOD upgrade
    bool needs_lod_upgrade() const { return current_voxel_lod > MAX_VOXEL_LOD && is_low_lod_mesh; }
    int get_current_voxel_lod() const { return current_voxel_lod; }
    
    // PROFESSIONAL NOTE: Finalize mesh in main thread
    // p_edit_revision: the stamp generate_voxel_mesh_data returned for this mesh.
    void finalize_voxel_mesh(const PackedVector3Array &vertices,
                            const PackedVector3Array &normals,
                            const PackedColorArray &colors,
                            const PackedVector2Array &cut,
                            const PackedInt32Array &indices,
                            uint32_t p_edit_revision);
    
    // ===== P0.4: CPU-ONLY MESH GENERATION (worker thread safe) =====
    // PROFESSIONAL NOTE: This is the CPU-only version of generate_voxel_mesh_at_lod().
    // It does NOT call any Godot API (no UtilityFunctions::print, no Time::get_singleton,
    // no call_deferred, no mesh_instance->set_mesh). It only produces mesh data.
    // Worker thread calls this, pushes result to VoxelizationResult queue,
    // main thread calls finalize_voxel_mesh() with the result.
    //
    // Parameters:
    //   target_lod — LOD level to generate at
    //   render_mode — VoxelRenderMode (computed in main thread, passed in)
    //   mesh_algorithm — VoxelMeshAlgorithm (snapshotted in main thread, passed in)
    //   sharpness — Surface Nets feature snap, 0..1. Ignored by the Marching-Cubes path.
    //   out_vertices, out_normals, out_colors, out_indices — output mesh data
    //   out_has_mesh — true if mesh was generated, false if empty
    //   out_edit_revision — edits.revision() read BEFORE any edit was sampled (EDIT-REV)
    void generate_voxel_mesh_data(
        int target_lod,
        int render_mode,
        int mesh_algorithm,
        float sharpness,
        PackedVector3Array &out_vertices,
        PackedVector3Array &out_normals,
        PackedColorArray &out_colors,
        PackedVector2Array &out_cut, // (1, time) where a cut made the surface, else (0, 0)
        PackedInt32Array &out_indices,
        bool &out_has_mesh,
        uint32_t &out_edit_revision
    );
    
    // PROFESSIONAL NOTE: Get world position from local coords
    Vector3 get_world_position(int local_x, int local_y, int local_z) const;
    
    // ===== STATE =====
    bool is_generating_voxels() const { return is_generating.load(); }
    bool should_abort() const { return abort_generation.load(); }
    // Set from the shutdown barrier so a running mesh task bails at its next check instead of
    // being waited out in full.
    void request_abort() { abort_generation.store(true); }
    
    // ===== MATERIAL =====
    void set_material_override(const Ref<Material> p_material);
    
    // ===== COLLISION (main thread only) =====
    // Driven by VividCollisionManager::process_voxel_colliders (COL-QUEUE): plan -> shapes
    // built over several frames by the manager -> commit. See the .cpp section header.
    struct ColliderPlan {
        uint32_t revision = 0;
        bool full = false;
        int face_count = 0;
        uint64_t build_usec = 0;   // shape build time, accumulated by the manager across frames
        std::vector<std::pair<int64_t, std::vector<Vector3>>> bricks; // to (re)build
        std::vector<int64_t> removals;                                // to drop
        std::vector<RID> built;   // prebuilt shapes, parallel to `bricks`; owned until commit
    };
    // false = nothing to do (unchanged / not FULL_VOXEL / not in tree).
    bool plan_collider(const PackedVector3Array &p_vertices, const PackedInt32Array &p_indices,
                       uint32_t p_edit_revision, ColliderPlan &r_plan);
    // Swaps the prebuilt shapes in. false = plan void (caller frees plan.built).
    bool commit_collider(ColliderPlan &p_plan);
    bool has_dirty_bricks() const { return !dirty_bricks.empty(); }
    bool has_collider() const { return collision_body.is_valid(); }
    // Read-only view of this chunk's terrain edits (EDIT-HM: the heightmap mesh carves with it).
    const VividVoxelEdits &get_edits() const { return edits; }
private:
    // Converts a brush's world-voxel AABB into brick keys and records them as dirty at the
    // store's current revision.
    void _mark_dirty_bricks(const VividEditBounds &p_bounds);
    // Drops dirty entries that a collider built from a revision-p_revision mesh now covers.
    void _retire_dirty_bricks(uint32_t p_revision);
    // Brick size in world units, derived from chunk_size — no magic number at the call sites.
    float _brick_world_size() const;
    // COL-SERVER helpers.
    void _ensure_collision_body();
    void _remove_brick_shape(int64_t p_key);
    void _free_collision();
public:
    void _cleanup_voxel_collision();
    
};

}

#endif // VIVID_SPARSE_VOXEL_CHUNK_H