#ifndef VIVID_COLLISION_MANAGER_H
#define VIVID_COLLISION_MANAGER_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>

#include "vivid_sparse_voxel_chunk.h"

#include <cstdint>
#include <unordered_map>

namespace godot {

class VividTerrainChunk;

// PROFESSIONAL NOTE: VividCollisionManager — owns throttled collision
// create/destroy logic. Main-thread only; no Godot API calls from workers.
// Lock hierarchy: no internal mutexes; reads active_chunks via context (main thread).

class VividTerrainManager;
class VividCollisionManager {
public:
    VividCollisionManager();

    // ===== FULL_VOXEL COLLIDERS (COL-QUEUE, 2026-12-20) =====
    // Mesh finalize queues the collider here instead of call_deferred: several chunks landing
    // in one frame used to build back to back (5-7 ms frames at chunk borders). Now one pending
    // job per sparse chunk (a newer mesh replaces the older job), built in priority order
    // within VOXEL_COLLIDER_BUDGET_USEC per frame:
    //   urgent  — a brush hit (dirty bricks) or the chunk under the player with no collider of
    //             any kind: always built this frame, budget or not (no walking through fresh
    //             craters, no falling through a fresh chunk);
    //   others  — nearest first, until the budget is spent (at least one per frame).
    // A job is planned once, then its brick shapes are built a few per frame (Jolt builds a
    // shape's mesh tree once, on a throwaway body), then committed in one cheap swap; a FULL
    // rebuild (~3 ms in one go) is thus spread over frames. Until commit the chunk keeps its
    // previous collider (or its heightmap one).
    void queue_voxel_collider(VividSparseVoxelChunk *p_sparse, const PackedVector3Array &p_vertices,
                              const PackedInt32Array &p_indices, uint32_t p_edit_revision);
    void cancel_voxel_collider(VividSparseVoxelChunk *p_sparse);
    void process_voxel_colliders(const Vector3 &p_player_pos, VividTerrainManager *p_manager);
    void clear_voxel_colliders();
    int pending_voxel_colliders() const { return (int)voxel_jobs.size(); }
    static const uint64_t VOXEL_COLLIDER_BUDGET_USEC = 1500;
    int colliders_waited = 0;

    // P0-COL: When false, manager skips heightmap collision creation.
    bool heightmap_collisions_enabled = true;
    void set_heightmap_collisions_enabled(bool p_enabled) { heightmap_collisions_enabled = p_enabled; }

    void update_collisions(
        const Vector3 &player_pos,
        const Vector2i &player_chunk,
        const HashMap<Vector2i, VividTerrainChunk*> &active_chunks,
        int collision_radius_chunks,
        int hysteresis_chunks,
        int chunk_size
    );

    // Immediate collision setup for a newly spawned chunk
    void setup_chunk_collision(VividTerrainChunk *chunk, int lod_level);

    // Immediate collision teardown for a despawning chunk
    void teardown_chunk_collision(VividTerrainChunk *chunk);

private:
    // P0-round2: Raised throughput — was 1/8, now 6/2 for faster collision coverage
    static const int MAX_COLLISION_PER_FRAME = 6;
    static const int COLLISION_FRAME_INTERVAL = 2;
    int collision_frame_counter = 0;

    struct VoxelColliderJob {
        PackedVector3Array vertices;
        PackedInt32Array indices;
        uint32_t revision = 0;
        bool planned = false;
        bool newer = false;  // the mesh here is newer than the plan being built
        uint64_t asked = 0;  // usec
        VividSparseVoxelChunk::ColliderPlan plan;
    };
    static void free_plan_shapes(VoxelColliderJob &p_job);
    // Builds one brick shape and forces Jolt to build its mesh tree now (throwaway body in the
    // space), so the later commit only rebuilds the compound.
    static RID build_shape(const std::vector<Vector3> &p_tris, const RID &p_space);
    std::unordered_map<uint64_t, VoxelColliderJob> voxel_jobs; // key: sparse chunk ObjectID
};

} // namespace godot

#endif // VIVID_COLLISION_MANAGER_H