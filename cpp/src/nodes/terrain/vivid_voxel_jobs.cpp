#include "vivid_voxel_jobs.h"
#include "vivid_terrain_manager.h"
#include "vivid_terrain_chunk.h"
#include "vivid_sparse_voxel_chunk.h"
#include "vivid_terrain_generator.h"
#include "../../data/resources/vivid_biome_data.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <memory>
#include <vector>

using namespace godot;

// RAII release for VividVoxelJobs::workers_in_flight. The meshing tasks have a dozen early
// return paths each; a guard is the only way to keep the count honest across all of them, and
// that count is what makes the shutdown barrier a real barrier rather than a hope.
namespace {
struct VividWorkerFlightGuard {
    VividTerrainManager *mgr;
    explicit VividWorkerFlightGuard(VividTerrainManager *p_mgr) : mgr(p_mgr) {}
    ~VividWorkerFlightGuard() { if (mgr) mgr->jobs.workers_in_flight.fetch_sub(1); }
};
} // namespace

// One call from the facade each frame. Dispatch first so this frame's work is already on the
// pool, then finalize whatever came back — the order the pipeline has always run in.
void VividVoxelJobs::process_frame() {
    { VIVID_PROF_SCOPE(VOX_DISPATCH); process_voxelization_queue(); }
    { VIVID_PROF_SCOPE(LOD_DISPATCH); process_lod_upgrade_queue(); }
    { VIVID_PROF_SCOPE(VOX_FINALIZE); process_voxelization_results(); }
    { VIVID_PROF_SCOPE(LOD_FINALIZE); process_lod_upgrade_results(); }
    { VIVID_PROF_SCOPE(HM_APPLY); process_heightmap_results(); }
}

void VividVoxelJobs::forget_chunk(const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(dedup_mutex);
    is_queued_for_voxelize.erase(coords);
    is_queued_for_upgrade.erase(coords);
}

void VividVoxelJobs::defer_sparse_free(uint64_t p_chunk_id, uint64_t p_sparse_id) {
    DeferredSparseFree entry;
    entry.chunk_id = p_chunk_id;
    entry.sparse_id = p_sparse_id;
    entry.frames_pending = 0;
    pending_sparse_free.push_back(entry);
}

void VividVoxelJobs::clear_queues() {
    { std::lock_guard<std::mutex> lock(voxelization_queue_mutex); voxelization_queue.clear(); }
    { std::lock_guard<std::mutex> lock(lod_upgrade_queue_mutex);  lod_upgrade_queue.clear(); }
}

// A claim is taken at dispatch and released by the MAIN thread in the result handlers. Once the
// facade stops pumping, any result still queued would leave its chunk permanently claimed, and a
// claimed chunk parks its sparse layer in pending_sparse_free forever. Release them explicitly.
int VividVoxelJobs::release_pending_claims() {
    int released = 0;
    {
        std::lock_guard<std::mutex> lock(voxelization_result_queue_mutex);
        for (const VoxelizationResult &r : voxelization_result_queue) {
            if (VividTerrainChunk *c = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(r.chunk_id))) {
                c->worker_task_count.fetch_sub(1);
                released++;
            }
        }
        voxelization_result_queue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(lod_upgrade_result_queue_mutex);
        for (const LodUpgradeResult &r : lod_upgrade_result_queue) {
            if (VividTerrainChunk *c = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(r.chunk_id))) {
                c->worker_task_count.fetch_sub(1);
                released++;
            }
        }
        lod_upgrade_result_queue.clear();
    }
    pending_sparse_free.clear(); // the scene tree owns those nodes
    return released;
}


void VividVoxelJobs::queue_voxelize(const Vector2i &coords, bool p_force) {
    // PROFESSIONAL NOTE: Respect manager->enable_voxelization flag.
    if (!manager->enable_voxelization) return;

    // LOD-THRASH FIX (2026-08-11): skip if this chunk is already voxelized at the LOD its
    // distance currently wants AND its render mode still matches. Without this, every
    // heightmap rebuild / passive scan re-queued a full voxelization that restarted the
    // chunk at the coarsest LOD and re-climbed — the visible "distant chunks keep popping
    // from low to high". A converged chunk now does nothing here.
    if (!p_force && manager->active_chunks.has(coords)) {
        VividTerrainChunk *chunk = manager->active_chunks[coords];
        if (chunk && chunk->is_voxelized && chunk->sparse_voxel_chunk) {
            int target_lod = manager->_compute_target_voxel_lod(coords);
            int target_mode = (int)manager->_compute_render_mode_for_chunk(coords);
            if (chunk->sparse_voxel_chunk->get_current_voxel_lod() == target_lod &&
                chunk->sparse_voxel_chunk->get_voxel_render_mode() == target_mode) {
                return; // already at desired detail — nothing to do
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(dedup_mutex);
        if (is_queued_for_voxelize.has(coords) && is_queued_for_voxelize[coords]) {
            return;
        }
        is_queued_for_voxelize[coords] = true;
    }

    {
        std::lock_guard<std::mutex> lock(voxelization_queue_mutex);
        voxelization_queue.push_back(coords);
    }
}

void VividVoxelJobs::process_voxelization_queue() {
    if (!manager->use_voxel_mode || manager->is_editor_mode) {
        static bool logged_once = false;
        if (!logged_once) {
            VIVID_LOG("[VOX_DIAG] process_voxelization_queue SKIPPED: manager->use_voxel_mode=", manager->use_voxel_mode, " manager->is_editor_mode=", manager->is_editor_mode);
            logged_once = true;
        }
        return;
    }

    // PROFESSIONAL NOTE (distance-priority dispatch):
    // FIFO ordering meant distant chunks were dispatched before nearby ones.
    // Now we drain the queue into a local vector, sort by distance to player
    // (closest first), validate, then dispatch closest-first within budget.
    // This ensures voxels for the player's immediate vicinity are always first.

    // Step 1: Drain queue under lock into a std::vector for sorting
    std::vector<Vector2i> local_queue;
    {
        std::lock_guard<std::mutex> lock(voxelization_queue_mutex);
        local_queue.reserve(voxelization_queue.size());
        while (!voxelization_queue.is_empty()) {
            local_queue.push_back(voxelization_queue.front()->get());
            voxelization_queue.pop_front();
        }
    }

    if (local_queue.empty()) return;

    // Step 2: Validate and compute distance for each entry
    struct VoxCandidate {
        Vector2i coords;
        float distance;
        VividTerrainChunk *chunk;
    };
    std::vector<VoxCandidate> candidates;
    candidates.reserve(local_queue.size());

    Vector3 player_pos = manager->get_player_position();

    for (const Vector2i &coords : local_queue) {
        VividTerrainChunk *chunk = nullptr;
        if (manager->active_chunks.has(coords)) {
            chunk = manager->active_chunks[coords];
        }

        if (!chunk || chunk->is_queued_for_deletion() || !chunk->is_inside_tree()) {
            // Stale entry — clean up dedup and discard
            {
                std::lock_guard<std::mutex> lock(dedup_mutex);
                is_queued_for_voxelize.erase(coords);
            }
            continue;
        }

        // Compute distance to player for priority sorting
        float chunk_center_x = (float)coords.x * manager->chunk_size + manager->chunk_size * 0.5f;
        float chunk_center_z = (float)coords.y * manager->chunk_size + manager->chunk_size * 0.5f;
        float dx = player_pos.x - chunk_center_x;
        float dz = player_pos.z - chunk_center_z;
        float dist = dx * dx + dz * dz; // Squared distance for sort

        candidates.push_back({coords, dist, chunk});
    }

    // Step 3: Sort by distance (closest first)
    std::sort(candidates.begin(), candidates.end(),
        [](const VoxCandidate &a, const VoxCandidate &b) {
            return a.distance < b.distance;
        });

    // Step 4: Dispatch closest-first within budget
    int dispatched = 0;
    int idx = 0;
    // RACE-EXCL (2026-08-20): chunks whose claim (CAS 0->1) failed because a meshing worker
    // is already in flight. Requeued for a later frame — never dispatched as a second
    // concurrent worker onto the same sparse_voxel_chunk.
    std::vector<Vector2i> busy_requeue;
    for (; idx < (int)candidates.size(); idx++) {
        if (dispatched >= MAX_VOXELIZE_PER_FRAME) break;

        VividTerrainChunk *chunk = candidates[idx].chunk;
        const Vector2i coords = candidates[idx].coords;

        // RACE-EXCL: worker_task_count is a ONE-WORKER-PER-CHUNK claim (voxelize XOR
        // lod-upgrade), not merely a lifetime counter. CAS 0->1 claims the chunk; if it
        // already carries a meshing worker the claim fails and we requeue. This is what
        // prevents a voxelize task and a lod-upgrade task from racing the same
        // sparse_voxel_chunk (height_data_cache / world_offset.y) — the RC-5 crash class.
        // The dedup flag (is_queued_for_voxelize) stays set, so manager->queue_voxelize_chunk does
        // not re-add this coords while it waits.
        int expected = 0;
        if (!chunk->worker_task_count.compare_exchange_strong(expected, 1)) {
            busy_requeue.push_back(coords);
            continue;
        }

        // Claim held. coords has left the queue, so drop the dedup flag now (see the header
        // note on is_queued_for_voxelize: a brush during this worker must be able to requeue).
        {
            std::lock_guard<std::mutex> lock(dedup_mutex);
            is_queued_for_voxelize.erase(coords);
        }

        PackedFloat32Array height_data;
        {
            std::lock_guard<std::mutex> lock(manager->chunk_data_mutex);
            height_data = chunk->get_cached_heightmap();
        }
        const int full_res = manager->chunk_size + 1;
        if (height_data.size() != full_res * full_res) {
            // Heightmap not ready. Dropped, as before: the chunk is re-queued when its
            // heightmap lands. P0-LIFE-2: no worker was spawned, so release the claim here.
            chunk->worker_task_count.fetch_sub(1);
            continue;
        }

        const int render_mode = (int)manager->_compute_render_mode_for_chunk(coords);

        // WORKER-ID: resolve and configure the sparse layer HERE, on the main thread, while the
        // claim guarantees no worker is touching it. The worker gets only its ObjectID.
        VividSparseVoxelChunk *voxel_chunk = chunk->get_or_create_sparse_voxel_chunk();
        voxel_chunk->set_chunk_coords(coords);
        voxel_chunk->set_chunk_size(manager->chunk_size);
        voxel_chunk->set_heightmap_data(height_data);
        voxel_chunk->set_voxel_render_mode(render_mode);

        std::unique_ptr<VoxelizationTaskData, void(*)(VoxelizationTaskData*)> task_data(
            memnew(VoxelizationTaskData),
            [](VoxelizationTaskData* p) { memdelete(p); }
        );
        task_data->manager_id = manager->get_instance_id();
        task_data->chunk_id = chunk->get_instance_id();
        task_data->voxel_chunk_id = voxel_chunk->get_instance_id();
        task_data->coords = coords;
        task_data->render_mode = render_mode;
        // Mesh directly at the distance-appropriate LOD (no coarse->fine climb).
        task_data->target_lod = manager->_compute_target_voxel_lod(coords);
        task_data->mesh_algorithm = manager->voxel_mesh_algorithm;
        task_data->sharpness = manager->surface_nets_sharpness;

        VIVID_LOG_HOT("[VOX-DISPATCH] Chunk ", coords, " dist²=", candidates[idx].distance,
            " lod=", task_data->target_lod, " mode=", render_mode,
            " edit_rev=", (int64_t)voxel_chunk->get_edit_revision());

        // Claim already taken (CAS 0->1 above). Released by process_voxelization_results,
        // or by any early-invalid path in _voxelize_chunk_task (fetch_sub back to 0).
        // Counted here, on the main thread, so the shutdown barrier can never race a dispatch.
        workers_in_flight.fetch_add(1);
        WorkerThreadPool::get_singleton()->add_native_task(
            _voxelize_chunk_task,
            task_data.release(),
            true
        );

        dispatched++;
    }

    // Step 5: Requeue everything not dispatched this frame — the budget-exceeded tail
    // [idx, size) plus the busy (CAS-failed) chunks. No coords is lost.
    if (idx < (int)candidates.size() || !busy_requeue.empty()) {
        std::lock_guard<std::mutex> lock(voxelization_queue_mutex);
        for (int i = idx; i < (int)candidates.size(); i++) {
            voxelization_queue.push_back(candidates[i].coords);
        }
        for (const Vector2i &c : busy_requeue) {
            voxelization_queue.push_back(c);
        }
    }
}

void VividVoxelJobs::wait_for_workers(uint32_t p_timeout_ms, bool p_background) {
    const auto busy = [&] { return workers_in_flight.load() + (p_background ? background_in_flight.load() : 0); };
    if (busy() == 0) return;

    const uint64_t deadline = Time::get_singleton()->get_ticks_msec() + (uint64_t)p_timeout_ms;
    while (busy() > 0) {
        if (Time::get_singleton()->get_ticks_msec() > deadline) {
            VIVID_ERR("[SHUTDOWN] Timed out waiting for ", busy(),
                " terrain worker(s); proceeding — a use-after-free is possible.");
            return;
        }
        OS::get_singleton()->delay_usec(200);
    }
}

void VividVoxelJobs::_voxelize_chunk_task(void *p_userdata) {
    VoxelizationTaskData *task_data = static_cast<VoxelizationTaskData*>(p_userdata);

    // PROFESSIONAL NOTE (Phase 1 thread-safety fix):
    // This function runs on WorkerThreadPool. NO UtilityFunctions::print/printerr allowed!
    // All Godot API calls (except ObjectDB::get_instance) are forbidden.
    // Errors are silently ignored - the main thread will handle missing results.

    // PROFESSIONAL NOTE (P1 worker-safety): ObjectDB::get_instance is the only
    // Godot API allowed from worker threads. is_inside_tree / is_queued_for_deletion
    // are NOT safe to call — they read internal state that may be concurrently modified.
    VividTerrainManager *manager = Object::cast_to<VividTerrainManager>(
        ObjectDB::get_instance(task_data->manager_id)
    );
    if (!manager) {
        // P0-LIFE-2: Manager vanished — no result will reach process_voxelization_results.
        // Balance the dispatch fetch_add if the owning chunk still lives.
        // workers_in_flight is NOT decremented here: there is no manager left to decrement on,
        // and this path is only reachable after the shutdown barrier already drained.
        VividTerrainChunk *owner = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(task_data->chunk_id)
        );
        if (owner) { owner->worker_task_count.fetch_sub(1); }
        memdelete(task_data);
        return;
    }

    // Releases workers_in_flight on EVERY exit below. The barrier in ~VividTerrainManager
    // waits on this, so a missed decrement stalls shutdown instead of crashing it.
    VividWorkerFlightGuard flight_guard(manager);

    VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(
        ObjectDB::get_instance(task_data->chunk_id)
    );
    if (!chunk) {
        // P0-LIFE-2: Chunk vanished — its counter died with it, but balance defensively
        // in case ObjectDB returns null transiently while the chunk still lives.
        memdelete(task_data);
        return;
    }

    // WORKER-ID: the sparse layer was resolved and configured on the main thread at dispatch;
    // here it is only re-validated through ObjectDB. No VividTerrainChunk field is read.
    VividSparseVoxelChunk *voxel_chunk = Object::cast_to<VividSparseVoxelChunk>(
        ObjectDB::get_instance(task_data->voxel_chunk_id)
    );
    if (!voxel_chunk) {
        // P0-LIFE-2: Sparse chunk vanished — no result will reach process_voxelization_results.
        // The owning chunk is alive (validated above), so balance the dispatch counter here.
        chunk->worker_task_count.fetch_sub(1);
        memdelete(task_data);
        return;
    }

    VoxelizationResult result;
    result.chunk_id = task_data->chunk_id;
    result.voxel_chunk_id = task_data->voxel_chunk_id;
    result.render_mode = task_data->render_mode;
    result.has_mesh = false;

    // Generate mesh data (CPU-only, documented as worker-safe) directly at the target LOD.
    voxel_chunk->generate_voxel_mesh_data(
        task_data->target_lod,
        task_data->render_mode,
        task_data->mesh_algorithm,
        task_data->sharpness,
        result.vertices,
        result.normals,
        result.colors,
        result.cut,
        result.indices,
        result.has_mesh,
        result.edit_revision
    );

    // Push result to queue for main thread processing. The dedup flag was already cleared at
    // dispatch, and the queue no longer holds these coords unless a producer re-added them on
    // purpose — so nothing is erased here (it used to erase both, which would now delete a
    // brush's legitimate re-queue).
    {
        std::lock_guard<std::mutex> lock(manager->jobs.voxelization_result_queue_mutex);
        manager->jobs.voxelization_result_queue.push_back(result);
    }

    memdelete(task_data);
}

void VividVoxelJobs::process_voxelization_results() {
    // FRAME-SHARE: one after another; what stays in the queue keeps its claim.
    for (bool first = true;; first = false) {
        VoxelizationResult result;
        {
            std::lock_guard<std::mutex> lock(voxelization_result_queue_mutex);
            if (voxelization_result_queue.is_empty()) break;
            if (first ? !manager->take_turn(results_waited) : !manager->share_left()) break;
            result = voxelization_result_queue.front()->get();
            voxelization_result_queue.pop_front();
        }
        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(result.chunk_id)
        );

        // P0-LIFE-2: Always balance the dispatch fetch_add on EVERY result path —
        // including invalid ObjectID / queued-for-deletion / aborted. If the chunk is
        // dead, its counter died with it and decrement is neither possible nor needed.
        if (chunk) {
            chunk->worker_task_count.fetch_sub(1);
        }

        if (!chunk || chunk->is_queued_for_deletion() || !chunk->is_inside_tree()) {
            continue;
        }
        if (chunk->abort_generation.load()) {
            continue;
        }

        VividSparseVoxelChunk *voxel_chunk = Object::cast_to<VividSparseVoxelChunk>(
            ObjectDB::get_instance(result.voxel_chunk_id)
        );
        // A result may wait a few frames (FRAME-SHARE): the chunk may stand elsewhere by now, with another layer.
        if (!voxel_chunk || voxel_chunk->is_queued_for_deletion() || chunk->sparse_voxel_chunk != voxel_chunk) {
            continue;
        }

        if (result.has_mesh) {
            voxel_chunk->finalize_voxel_mesh(
                result.vertices,
                result.normals,
                result.colors,
                result.cut,
                result.indices,
                result.edit_revision
            );
            VIVID_LOG_HOT("[VOX-MESH] Applied voxel mesh for chunk ", chunk->get_chunk_coords(),
                " verts=", result.vertices.size(), " indices=", result.indices.size(),
                " mode=", result.render_mode);

            // Deformation timing belongs to the manager, which owns the brush and started the
            // clock. The job system only reports that this chunk's remesh has landed.
            manager->report_remesh_applied(chunk->get_chunk_coords(),
                                           result.indices.size() / 3, result.render_mode);
        } else {
            voxel_chunk->finalize_voxel_mesh(
                PackedVector3Array(),
                PackedVector3Array(),
                PackedColorArray(),
                PackedVector2Array(),
                PackedInt32Array(),
                result.edit_revision
            );
            VIVID_LOG_HOT("[VOX-MESH] NO MESH generated for chunk ", chunk->get_chunk_coords());
            // EDIT-HM: the heightmap is the visible surface — carve it with the chunk's edits.
            chunk->refresh_carved_heightmap();
        }

        chunk->is_voxelized = true;
    }
}

void VividVoxelJobs::queue_lod_upgrade(const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(lod_upgrade_queue_mutex);

    for (const Vector2i &queued : lod_upgrade_queue) {
        if (queued == coords) return;
    }

    lod_upgrade_queue.push_back(coords);
}

void VividVoxelJobs::process_lod_upgrade_queue() {
    if (!manager->use_voxel_mode || manager->is_editor_mode) return;

    int upgraded = 0;
    while (upgraded < MAX_LOD_UPGRADE_PER_FRAME) {
        Vector2i coords;
        bool has_item = false;

        {
            std::lock_guard<std::mutex> lock(lod_upgrade_queue_mutex);
            if (lod_upgrade_queue.is_empty()) break;
            coords = lod_upgrade_queue.front()->get();
            lod_upgrade_queue.pop_front();
            has_item = true;
        }

        if (!has_item) break;

        VividTerrainChunk *chunk = nullptr;
        if (manager->active_chunks.has(coords)) {
            chunk = manager->active_chunks[coords];
        }
        if (!chunk) { upgraded++; continue; }

        VividSparseVoxelChunk *voxel_chunk = chunk->sparse_voxel_chunk;
        if (!voxel_chunk) { upgraded++; continue; }

        if (!chunk->is_voxelized) { upgraded++; continue; }

        // SYMMETRIC LOD STEP (2026-08-11): move exactly ONE level from the CURRENT voxel LOD
        // toward the distance target — refine (approaching) or coarsen (receding). No reset to
        // the coarsest LOD, no "only ever refine". If already converged, do nothing.
        int cur_lod = voxel_chunk->get_current_voxel_lod();
        int distance_target = manager->_compute_target_voxel_lod(coords);
        if (cur_lod == distance_target) { upgraded++; continue; }

        int target_lod = (distance_target < cur_lod) ? (cur_lod - 1) : (cur_lod + 1);
        if (target_lod < VividSparseVoxelChunk::MAX_VOXEL_LOD) {
            target_lod = VividSparseVoxelChunk::MAX_VOXEL_LOD;
        }
        if (target_lod > VividSparseVoxelChunk::INITIAL_VOXEL_LOD) {
            target_lod = VividSparseVoxelChunk::INITIAL_VOXEL_LOD;
        }
        int render_mode_int = manager->_compute_render_mode_for_chunk(coords);

        std::unique_ptr<LodUpgradeTaskData, void(*)(LodUpgradeTaskData*)> task_data(
            memnew(LodUpgradeTaskData),
            [](LodUpgradeTaskData* p) { memdelete(p); }
        );
        task_data->manager_id = manager->get_instance_id();
        task_data->chunk_id = chunk->get_instance_id();
        task_data->voxel_chunk_id = voxel_chunk->get_instance_id();
        task_data->coords = coords;
        task_data->render_mode = render_mode_int;
        task_data->target_lod = target_lod;
        task_data->mesh_algorithm = manager->voxel_mesh_algorithm;
        task_data->sharpness = manager->surface_nets_sharpness;
        task_data->needs_upgrade = true;

        // RACE-EXCL (2026-08-20): claim the chunk (one meshing worker per chunk). If a
        // voxelize or lod-upgrade worker is already in flight, requeue coords and retry
        // next frame — never dispatch a concurrent second worker onto the same
        // sparse_voxel_chunk (RC-5). task_data (unique_ptr) auto-frees on continue.
        int expected = 0;
        if (!chunk->worker_task_count.compare_exchange_strong(expected, 1)) {
            std::lock_guard<std::mutex> lock(lod_upgrade_queue_mutex);
            lod_upgrade_queue.push_back(coords);  // round-robin: back of queue, retry later
            upgraded++;                            // consume budget → no same-frame spin
            continue;
        }

        // Claim taken (CAS 0->1 above). Released by process_lod_upgrade_results, or by any
        // early-invalid path in _lod_upgrade_task (fetch_sub back to 0).
        workers_in_flight.fetch_add(1);
        WorkerThreadPool::get_singleton()->add_native_task(
            _lod_upgrade_task,
            task_data.release(),
            true
        );

        upgraded++;
    }
}

void VividVoxelJobs::_lod_upgrade_task(void *p_userdata) {
    // PROFESSIONAL NOTE (P0-3 + P1 worker-safety):
    // Worker thread — NO Godot Object API calls allowed (except ObjectDB validation).
    // All data needed (render_mode, target_lod) is pre-computed as POD on main thread.
    // Heavy mesh generation (generate_voxel_mesh_data) runs here on the worker thread.
    // Main thread only finalizes via process_lod_upgrade_results.
    LodUpgradeTaskData *task_data = static_cast<LodUpgradeTaskData*>(p_userdata);

    // ObjectDB validation only — no is_inside_tree/is_queued_for_deletion.
    VividTerrainManager *manager = Object::cast_to<VividTerrainManager>(
        ObjectDB::get_instance(task_data->manager_id)
    );
    if (!manager) {
        // P0-LIFE-2: Manager vanished — no result will reach process_lod_upgrade_results.
        // Balance the dispatch counter if the owning chunk still lives. See the note in
        // _voxelize_chunk_task on why workers_in_flight is not touched on this path.
        VividTerrainChunk *owner = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(task_data->chunk_id)
        );
        if (owner) { owner->worker_task_count.fetch_sub(1); }
        memdelete(task_data);
        return;
    }

    VividWorkerFlightGuard flight_guard(manager);

    VividSparseVoxelChunk *voxel_chunk = Object::cast_to<VividSparseVoxelChunk>(
        ObjectDB::get_instance(task_data->voxel_chunk_id)
    );
    if (!voxel_chunk) {
        // P0-LIFE-2: Worker aborted before producing a result — no result will reach
        // process_lod_upgrade_results. Balance the dispatch counter if the owner lives.
        VividTerrainChunk *owner = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(task_data->chunk_id)
        );
        if (owner) { owner->worker_task_count.fetch_sub(1); }
        memdelete(task_data);
        return;
    }

    if (!task_data->needs_upgrade) {
        // P0-LIFE-2: Same abort-without-result path — balance the dispatch counter.
        VividTerrainChunk *owner = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(task_data->chunk_id)
        );
        if (owner) { owner->worker_task_count.fetch_sub(1); }
        memdelete(task_data);
        return;
    }

    // ===== HEAVY WORK ON WORKER THREAD =====
    // generate_voxel_mesh_data is strictly CPU-only (no Godot API).
    PackedVector3Array vertices;
    PackedVector3Array normals;
    PackedColorArray colors;
    PackedVector2Array cut;
    PackedInt32Array indices;
    bool has_mesh = false;
    uint32_t edit_revision = 0;

    voxel_chunk->generate_voxel_mesh_data(
        task_data->target_lod, task_data->render_mode,
        task_data->mesh_algorithm, task_data->sharpness,
        vertices, normals, colors, cut, indices,
        has_mesh, edit_revision
    );

    // ===== PUSH RESULT TO MAIN THREAD =====
    LodUpgradeResult result;
    result.chunk_id = task_data->chunk_id;
    result.voxel_chunk_id = task_data->voxel_chunk_id;
    result.target_lod = task_data->target_lod;
    result.render_mode = task_data->render_mode;
    result.vertices = vertices;
    result.normals = normals;
    result.colors = colors;
    result.cut = cut;
    result.indices = indices;
    result.has_mesh = has_mesh;
    result.edit_revision = edit_revision;

    {
        std::lock_guard<std::mutex> lock(manager->jobs.lod_upgrade_result_queue_mutex);
        manager->jobs.lod_upgrade_result_queue.push_back(result);
    }

    memdelete(task_data);
}

void VividVoxelJobs::process_lod_upgrade_results() {
    int finalized = 0;
    while (finalized < MAX_LOD_UPGRADE_PER_FRAME) {
        LodUpgradeResult result;
        {
            std::lock_guard<std::mutex> lock(lod_upgrade_result_queue_mutex);
            if (lod_upgrade_result_queue.is_empty()) break;
            result = lod_upgrade_result_queue.front()->get();
            lod_upgrade_result_queue.pop_front();
        }

        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(result.chunk_id)
        );
        // P0-LIFE-2: Always balance the dispatch fetch_add on EVERY result path —
        // including invalid ObjectID / queued-for-deletion / aborted.
        if (chunk) {
            chunk->worker_task_count.fetch_sub(1);
        }
        if (!chunk || chunk->is_queued_for_deletion() || !chunk->is_inside_tree()) {
            continue;
        }
        if (chunk->abort_generation.load()) {
            continue;
        }

        VividSparseVoxelChunk *voxel_chunk = Object::cast_to<VividSparseVoxelChunk>(
            ObjectDB::get_instance(result.voxel_chunk_id)
        );
        if (!voxel_chunk || voxel_chunk->is_queued_for_deletion()) {
            continue;
        }

        // PROFESSIONAL NOTE (P1): Worker already generated the mesh data.
        // Main thread only finalizes — assign mesh + set up collision.
        // Empty result → clear the voxel mesh and let the parent heightmap mesh show through
        // (handled centrally by finalize_voxel_mesh). We do NOT build a duplicate heightmap
        // mesh on the sparse layer here — that produced two overlapping surfaces (z-fighting).
        if (result.has_mesh) {
            voxel_chunk->finalize_voxel_mesh(result.vertices, result.normals, result.colors, result.cut, result.indices,
                                             result.edit_revision);
        } else {
            voxel_chunk->finalize_voxel_mesh(
                PackedVector3Array(), PackedVector3Array(), PackedColorArray(), PackedVector2Array(), PackedInt32Array(),
                result.edit_revision);
        }

        finalized++;
    }
}

// ========================================================================
// HEIGHTMAP (HM-WORKER) — see the header for why this is not a chunk method any more.
// ========================================================================
namespace {
struct HeightmapTaskData {
    ObjectID manager_id;
    ObjectID chunk_id;
    uint32_t epoch = 0;
    Vector2i coords;
    int chunk_size = 0;
    // Owned reference: keeps the biome alive for the task. The manager holds another, so the
    // last release never happens on the worker.
    Ref<VividBiomeData> biome;
};
} // namespace

void VividVoxelJobs::queue_heightmap(VividTerrainChunk *p_chunk) {
    if (!p_chunk || !manager || !manager->biome_data.is_valid()) return;

    HeightmapTaskData *task = memnew(HeightmapTaskData);
    task->manager_id = manager->get_instance_id();
    task->chunk_id = p_chunk->get_instance_id();
    task->epoch = ++p_chunk->heightmap_epoch;
    task->coords = p_chunk->get_chunk_coords();
    task->chunk_size = p_chunk->get_chunk_size();
    task->biome = manager->biome_data;

    // Counted on the main thread at dispatch, released by the worker on every exit.
    workers_in_flight.fetch_add(1);
    WorkerThreadPool::get_singleton()->add_native_task(
        [](void *p_userdata) {
            HeightmapTaskData *t = static_cast<HeightmapTaskData *>(p_userdata);
            VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
            if (!mgr) { memdelete(t); return; } // only after the barrier drained; see _voxelize_chunk_task
            VividWorkerFlightGuard flight_guard(mgr);

            const int full_res = t->chunk_size + 1;
            HeightmapResult r;
            r.chunk_id = t->chunk_id;
            r.epoch = t->epoch;
            r.coords = t->coords;
            r.heights.resize(full_res * full_res);
            VividTerrainGenerator::fill_raw_heightmap(t->coords, t->chunk_size, t->biome.ptr(),
                                                      r.heights.ptrw());
            {
                std::lock_guard<std::mutex> lock(mgr->jobs.heightmap_result_queue_mutex);
                mgr->jobs.heightmap_result_queue.push_back(r);
            }
            memdelete(t);
        },
        task, true);
}

void VividVoxelJobs::process_heightmap_results() {
    const uint64_t t0 = vivid_prof::now_usec();
    bool applied_one = false;
    while (true) {
        if (applied_one && vivid_prof::now_usec() - t0 >= HEIGHTMAP_APPLY_BUDGET_USEC) break;
        HeightmapResult r;
        {
            std::lock_guard<std::mutex> lock(heightmap_result_queue_mutex);
            if (heightmap_result_queue.is_empty()) break;
            r = heightmap_result_queue.front()->get();
            heightmap_result_queue.pop_front();
        }

        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(r.chunk_id));
        // Stale if the chunk died, left the tree, was evicted (state reset to PENDING, abort
        // set), was recycled to other coords, or a newer request superseded this one.
        if (!chunk || chunk->is_queued_for_deletion() || !chunk->is_inside_tree() ||
            chunk->abort_generation.load() ||
            chunk->generation_state.load() != VividTerrainChunk::GENERATING ||
            chunk->heightmap_epoch != r.epoch || chunk->get_chunk_coords() != r.coords) {
            continue;
        }

        // Same serial tail as a pregenerated chunk: edge sync, memory cache, save job. The
        // chunk then builds exactly as if the heightmap had come from the cache.
        manager->generator._pregen_store_chunk(r.coords, chunk->get_chunk_size(), r.heights);
        chunk->apply_generated_heightmap(r.heights);
        applied_one = true;
    }
}

void VividVoxelJobs::process_pending_sparse_free() {
    // Each entry once a frame: what still waits goes to the back of this very queue, and its claim is
    // released on this thread, by the result handlers. A loop until empty never ended.
    for (int left = pending_sparse_free.size(); left > 0; left--) {
        DeferredSparseFree entry = pending_sparse_free.front()->get();
        pending_sparse_free.pop_front();
        entry.frames_pending++;

        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(
            ObjectDB::get_instance(entry.chunk_id)
        );

        // P0-LIFE-2: Free only when safe — chunk gone (ObjectDB invalid) or workers fully drained.
        // NO force-free on timeout: a nonzero worker_task_count means a worker may still be
        // mid-execution on the sparse chunk; force-free would be a use-after-free (signal 11).
        if (!chunk || chunk->worker_task_count.load() == 0) {
            VividSparseVoxelChunk *sparse = Object::cast_to<VividSparseVoxelChunk>(
                ObjectDB::get_instance(entry.sparse_id)
            );
            if (sparse) {
                sparse->queue_free();
            }
        } else {
            // Workers still in flight — keep waiting. Warn (once per ~60 frames) so a stuck
            // counter stays visible in logs without spamming every frame.
            if (entry.frames_pending > 30 && (entry.frames_pending % 60 == 1)) {
                VIVID_LOG_HOT("[P0-LIFE-2] WARN: sparse free deferred for chunk ", entry.chunk_id,
                    " frames_pending=", entry.frames_pending,
                    " in_flight=", chunk->worker_task_count.load(),
                    " — keeping waiting (no force-free).");
            }
            // Re-enqueue for next frame
            pending_sparse_free.push_back(entry);
        }
    }
}