#ifndef VIVID_VOXEL_JOBS_H
#define VIVID_VOXEL_JOBS_H

// VividVoxelJobs — the terrain's worker pipeline: two producers, two queues, two result
// queues, the claim-gate, and the shutdown drain.
//
// WHY IT IS ITS OWN CLASS. This was the last monolithic block inside VividTerrainManager, and
// the one every previous decomposition pass deliberately left alone: it carries the
// concurrency invariants (claim-gate CAS 0->1, balanced worker_task_count on EVERY exit path,
// the P0-LIFE deferred-free rule) whose failure mode is a signal 11 minutes into a session
// rather than a compile error. It is separated now that those invariants are settled and the
// teardown path has been proven, and it is moved WHOLESALE — the bodies are unchanged, only
// their owner and their access to manager state are.
//
// WHAT IT OWNS: the queues, their mutexes, the dedup maps, the task/result POD structs, the
// in-flight counter, and the per-frame budgets. Nothing else in the codebase may hold a second
// copy of any of these; VividTerrainManager keeps the chunk map and the caches, and this reads
// them through `manager`.
//
// THREADING CONTRACT (unchanged, and non-negotiable):
//   * Inside a worker task: POD and ObjectID only. No Node API, no Object* deref beyond the
//     ObjectDB validation, no scene-tree calls.
//   * A chunk is claimed with compare_exchange_strong(0 -> 1) at BOTH dispatch sites before any
//     task is spawned. A chunk carries a voxelize task XOR a lod-upgrade task, never both.
//   * Every terminal path releases the claim exactly once. Early-invalid paths inside the
//     worker release it themselves; the success path releases it in the result handler.
//   * workers_in_flight is incremented on the MAIN thread at dispatch and decremented by the
//     worker via RAII on every exit, which is what makes the shutdown barrier a real barrier.
//
// SCALING: budgets and radii are per-frame counts, and every world-space decision (render mode,
// target LOD, distances) is delegated to the manager, which derives them from chunk_size and
// the inspector distances. Nothing here hard-codes a world size.

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/list.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace godot {

class VividTerrainManager;
class VividTerrainChunk;

class VividVoxelJobs {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }

    // ===== VOXELIZATION QUEUE (main-thread dispatch + worker tasks) =====
    List<Vector2i> voxelization_queue;
    std::mutex voxelization_queue_mutex;
    // Dedup: true <=> coords is waiting in voxelization_queue (including a busy requeue). It is
    // cleared at DISPATCH, not when the worker finishes: a brush that lands while the worker is
    // running must be able to queue the chunk again, or that hit is never meshed (the worker
    // already snapshotted the edits). The claim-gate then parks the new entry in busy_requeue
    // until the running result has been applied.
    HashMap<Vector2i, bool> is_queued_for_voxelize;
    HashMap<Vector2i, bool> is_queued_for_upgrade;
    std::mutex dedup_mutex;

    struct VoxelizationTaskData {
        ObjectID manager_id;
        ObjectID chunk_id;
        // WORKER-ID: the sparse layer is resolved and configured (coords, size, heights, render
        // mode) on the main thread at dispatch. The worker only re-resolves this ID through
        // ObjectDB; it never reads a field of the VividTerrainChunk node.
        ObjectID voxel_chunk_id;
        Vector2i coords;
        int render_mode = 0;
        // Distance-driven target LOD computed on the main thread at dispatch time.
        // The chunk is meshed directly at this LOD (no low->high climb from INITIAL).
        int target_lod = 0;
        // Meshing feature flag, snapshotted at dispatch — a worker must never read live
        // manager state (VoxelMeshAlgorithm + Surface Nets sharpness).
        int mesh_algorithm = 0;
        float sharpness = 0.6f;
    };
    static void _voxelize_chunk_task(void* p_userdata);

    static const int MAX_VOXELIZE_PER_FRAME = 4;
    static const int MAX_MESH_FINALIZE_PER_FRAME = 1;
    static const int MAX_LOD_UPGRADE_PER_FRAME = 1;

    void process_voxelization_queue();
    // p_force skips the "already converged at this LOD and render mode" early-out. A deformed
    // chunk passes that test — its LOD and mode are unchanged, only its density is — so without
    // the override an edit would silently never be re-meshed.
    void queue_voxelize(const Vector2i& coords, bool p_force = false);

    // ===== LOD UPGRADE =====
    // LOD upgrade
    List<Vector2i> lod_upgrade_queue;
    std::mutex lod_upgrade_queue_mutex;
    void process_lod_upgrade_queue();
    void queue_lod_upgrade(const Vector2i &coords);

    struct LodUpgradeTaskData {
        ObjectID manager_id;
        ObjectID chunk_id;
        ObjectID voxel_chunk_id;
        Vector2i coords;
        // P1: POD snapshots computed on main thread — worker must NOT call
        // _compute_render_mode_for_chunk, needs_lod_upgrade, etc.
        int render_mode = 0;
        int target_lod = 3;
        bool needs_upgrade = true;
        int mesh_algorithm = 0;
        float sharpness = 0.6f;
    };
    static void _lod_upgrade_task(void *p_userdata);

    // Command queues (worker → main)
    struct VoxelizationResult {
        ObjectID chunk_id;
        ObjectID voxel_chunk_id;
        int render_mode = 0;
        PackedVector3Array vertices;
        PackedVector3Array normals;
        PackedColorArray colors;
        PackedVector2Array cut;
        PackedInt32Array indices;
        bool has_mesh;
        uint32_t edit_revision = 0; // EDIT-REV stamp of the edits this mesh was built from
    };
    List<VoxelizationResult> voxelization_result_queue;
    std::mutex voxelization_result_queue_mutex;
    int results_waited = 0; // FRAME-SHARE
    void process_voxelization_results();

    struct LodUpgradeResult {
        ObjectID chunk_id;
        ObjectID voxel_chunk_id;
        int target_lod;
        int render_mode;
        PackedVector3Array vertices;
        PackedVector3Array normals;
        PackedColorArray colors;
        PackedVector2Array cut;
        PackedInt32Array indices;
        bool has_mesh;
        uint32_t edit_revision = 0; // EDIT-REV stamp of the edits this mesh was built from
    };
    List<LodUpgradeResult> lod_upgrade_result_queue;
    std::mutex lod_upgrade_result_queue_mutex;
    void process_lod_upgrade_results();

    // ===== HEIGHTMAP (chunks outside the pregenerated area) =====
    // HM-WORKER (2026-12-20). A chunk with no heightmap in memory or on disk gets its raw
    // heightmap computed on the pool (VividTerrainGenerator::fill_raw_heightmap, the same pure
    // function the parallel pregen uses). The task gets a POD payload and never touches the
    // chunk; the main thread applies the result. Replaces VividTerrainChunk::generate_chunk_data,
    // which ran on a worker with a raw `this` — no claim, not counted in workers_in_flight — and
    // read/wrote chunk fields while the main thread could evict, recycle or free the chunk
    // (intermittent signal 11 at quit when the player stood near the pregen edge).
    //
    // Not a claim: a chunk without heights cannot be voxelized (dispatch checks the height
    // size), so it never overlaps a meshing worker. Counted in workers_in_flight like every
    // other terrain task, so the shutdown barrier covers it.
    // Stale results (chunk evicted, recycled to other coords, or re-requested) are dropped by
    // the epoch/coords/state check in process_heightmap_results.
    struct HeightmapResult {
        ObjectID chunk_id;
        uint32_t epoch = 0;
        Vector2i coords;
        PackedFloat32Array heights;
    };
    List<HeightmapResult> heightmap_result_queue;
    std::mutex heightmap_result_queue_mutex;
    // Main thread. Takes the chunk's GENERATING state as already set by the caller.
    void queue_heightmap(VividTerrainChunk *p_chunk);
    // Main thread. Applies results until HEIGHTMAP_APPLY_BUDGET_USEC is spent (at least one).
    void process_heightmap_results();
    static const uint64_t HEIGHTMAP_APPLY_BUDGET_USEC = 2000;

    // SHUTDOWN BARRIER (2026-09-08): true count of meshing tasks that exist but have not
    // finished running. Distinct from VividTerrainChunk::worker_task_count, which is a CLAIM:
    // on the success path the claim is released later, on the main thread, by
    // process_*_results — so a chunk whose worker has already finished still reads 1, and
    // waiting on it at shutdown would always time out.
    //
    // Incremented on the MAIN THREAD at dispatch (never inside the worker), decremented on
    // every worker exit path. Because dispatch and ~VividTerrainManager both run on the main
    // thread, there is no window where a task exists but is not counted — which is what makes
    // the destructor's wait a real barrier rather than a hope.
    std::atomic<int> workers_in_flight{0};
    // Workers that own a copy of all they read (debris, far land, minimap). Only the teardown of the
    // manager waits for them: a chunk that leaves the world must not (EVICT-WAIT).
    std::atomic<int> background_in_flight{0};
    // Blocks (bounded) until workers_in_flight reaches 0. Called from the destructor before
    // any chunk, sparse layer or queue a worker may still be holding is torn down.
    void wait_for_workers(uint32_t p_timeout_ms = 3000, bool p_background = false);

    // P0-LIFE: Deferred sparse_voxel_chunk free — chunks whose cleanup_resources
    // was deferred because worker_task_count > 0. Drained each frame.
    struct DeferredSparseFree {
        ObjectID chunk_id;        // VividTerrainChunk that owns the sparse_voxel_chunk
        ObjectID sparse_id;       // VividSparseVoxelChunk to queue_free
        int frames_pending = 0;
    };
    List<DeferredSparseFree> pending_sparse_free;
    void process_pending_sparse_free();

    // ===== PER-FRAME PUMP =====
    // One call from the facade, in the established order: dispatch first so this frame's work
    // is already queued on the pool, then finalize whatever the pool returned.
    void process_frame();

    // ===== LIFETIME HELPERS USED FROM OUTSIDE =====
    // Streamer eviction: drop a coord's dedup flags so a later re-spawn can queue it again.
    void forget_chunk(const Vector2i &coords);
    // P0-LIFE: a chunk that still holds a claim cannot free its sparse layer; park it here.
    void defer_sparse_free(uint64_t p_chunk_id, uint64_t p_sparse_id);

    // ===== SHUTDOWN =====
    // Clear the producers, then release every claim still held by a queued result. Both are
    // needed: the result handlers stop running once the manager stops processing, so a queued
    // result would leave its chunk claimed forever, and a claimed chunk parks a sparse layer in
    // pending_sparse_free that nothing will ever drain.
    void clear_queues();
    int release_pending_claims();

private:
    VividTerrainManager *manager = nullptr;
};

} // namespace godot

#endif // VIVID_VOXEL_JOBS_H
