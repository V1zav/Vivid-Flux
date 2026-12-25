#include "vivid_terrain_manager.h"
#include "vivid_terrain_chunk.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/templates/list.hpp>
#include <mutex>
#include <atomic>
#include <climits>
#include <cmath>
#include <algorithm>
#include <map>
#include <memory>
#include <vector>
#include "../../data/resources/vivid_biome_data.h"

using namespace godot;

// ========================================================================
// PROFESSIONAL NOTE (regression fix + feature flags):
//
// ROOT CAUSE OF VOXELIZATION STOPPAGE:
//   VividTerrainGenerator had its own `generation_queue` and
//   `background_generation_queue` members (dual copies). Chunks pushed data
//   to the facade's queues via `terrain_manager->background_generation_queue`,
//   but `process_background_queue()` read from `generator.background_generation_queue`
//   which was always empty.
//
// FIX:
//   Removed dual queues from VividTerrainGenerator. Generator methods now
//   receive the facade's queues by reference. Caller holds the mutex.
//
// NEW TOGGLES:
//   enable_voxelization (default true):
//     When false, no generation/voxelization work is enqueued.
//     Existing heightmap meshes remain visible. Queues are cleared on toggle-off.
//     All generation entry points (start_generation, pregenerate_world, _ready,
//     seed change) respect this flag.
//
//   generate_heightmap_collisions (default true):
//     When false, no StaticBody3D/CollisionShape3D is created for heightmap chunks.
//     MeshInstance3D stays visible. Supports runtime toggle.
//     When toggled off at runtime, existing collisions are removed.
//     When toggled on at runtime, collisions are lazily created on next update.
//
// ========================================================================

// ========================================================================
// CONSTRUCTOR / DESTRUCTOR
// ========================================================================

VividTerrainManager::VividTerrainManager() {
    save_system = memnew(VividWorldSaveSystem);
    save_system->set_name("WorldSaveSystem");
    VIVID_LOG("[TERRAIN] Constructor → save_system created (not in tree yet)");

    update_timer = memnew(Timer);
    update_timer->set_wait_time(0.1);
    update_timer->set_one_shot(false);
    add_child(update_timer);
    update_timer->connect("timeout", callable_mp(this, &VividTerrainManager::_on_update_timer_timeout));
    last_player_chunk = Vector2i(999999, 999999);

    // Init subsystems
    streamer.init(this);
    generator.init(this);
    jobs.init(this);
    lifecycle.init(this);
    far_terrain.init(this);
    fissures.init(this);
    debris.init(this);
    rewind.init(this);
    persistence.init(save_system);
}

VividTerrainManager::~VividTerrainManager() {
    // One ordered teardown, and it is idempotent (CAS on shutting_down), so this is a no-op
    // whenever WM_CLOSE_REQUEST, EXIT_TREE or PREDELETE already ran it — which is always the case.
    //
    // The destructor deliberately touches NO chunk. It used to iterate active_chunks and call
    // into every chunk here; by the time a destructor runs, the scene tree has already given
    // those chunks EXIT_TREE and destroyed them, so each of those calls was a use-after-free.
    // begin_shutdown() now disconnects both sides while everything is still alive.
    begin_shutdown();
}

// ========================================================================
// LIFECYCLE
// ========================================================================

void VividTerrainManager::_ready() {
    add_to_group("terrain_manager"); // how gameplay nodes find it
    VIVID_LOG("[TERRAIN] _ready() called");

    is_editor_mode = Engine::get_singleton()->is_editor_hint();
    if (!is_editor_mode) {
        _load_world_clock();
        water = memnew(VividWater);
        water->set_name("Water");
        water->init(this);
        water->load_held();
        add_child(water);
    }
    if (ground_materials.is_empty() && !is_editor_mode) {
        for (const char *path : { "res://resources/ground/0_soil.tres", "res://resources/ground/1_rock.tres",
                                  "res://resources/ground/2_basalt.tres", "res://resources/ground/3_ice.tres",
                                  "res://resources/ground/4_crystal.tres", "res://resources/ground/5_dust.tres" }) {
            Ref<VividGroundMaterial> m = ResourceLoader::get_singleton()->load(path);
            if (m.is_null()) VIVID_ERR("[TERRAIN] missing ground material ", path);
            ground_materials.push_back(m);
        }
    }

    // PROFESSIONAL NOTE (voxelization fix): _process must be enabled here.
    // Previously set_process(true) was only called from generator.pregenerate_world(),
    // which is NOT invoked in runtime mode (start_generation only starts the timer).
    // Without this, process_voxelization_queue() never runs and voxels never appear.
    set_process(true);

#ifdef VIVID_VERBOSE
    // F1 profiler: per-frame render CPU/GPU time next to the terrain sections in [PERF].
    if (!is_editor_mode && get_viewport()) {
        vivid_prof::set_render_viewport(get_viewport()->get_viewport_rid());
    }
#endif

    if (!save_system->is_inside_tree()) {
        add_child(save_system);
        save_system->set_current_world_seed(static_cast<int64_t>(seed));
        VIVID_LOG("[TERRAIN] _ready → save_system added to tree, seed=", seed);
    }

    VIVID_LOG("[TERRAIN] _ready() finished. Waiting for seed/biome_data to be applied from Inspector...");
}

void VividTerrainManager::_notification(int p_what) {
    // TEARDOWN RACE (2026-09-08). The barrier in ~VividTerrainManager() was too late to help:
    // Node::_propagate_exit_tree() notifies CHILDREN FIRST, so every chunk and every sparse
    // voxel layer had already run cleanup_resources() / cleanup_voxel_data() — freeing the
    // height buffers and meshes that in-flight workers were still reading — before the manager
    // destructor ever ran. The log showed exactly that: a wall of cleanup_resources() lines,
    // then signal 11, and no [SHUTDOWN] line at all.
    //
    // WM_CLOSE_REQUEST arrives while the tree is still whole, which is the only moment a
    // barrier is worth anything. EXIT_TREE stays as a backstop for paths that never send it
    // (SceneTree::quit() from code, the editor's Stop button on some platforms) — by then the
    // per-chunk guards below have already done the waiting.
    //
    // PREDELETE is for a manager that never was in the tree (a scene instantiated and freed): it already
    // has chunks, and Godot frees them after this very notification, before the destructor.
    if (p_what == NOTIFICATION_WM_CLOSE_REQUEST || p_what == NOTIFICATION_EXIT_TREE || p_what == NOTIFICATION_PREDELETE) {
        begin_shutdown();
        return;
    }

    if (p_what == NOTIFICATION_POST_ENTER_TREE) {
        VIVID_LOG("[TERRAIN] NOTIFICATION_POST_ENTER_TREE — all Inspector properties applied");

        properties_fully_applied = true;

        _connect_biome_signals();

        // PROFESSIONAL NOTE: enable_voxelization controls ONLY the voxel pipeline.
        // Heightmap generation must always be scheduled when biome_data is valid.

        // PROFESSIONAL NOTE: Always schedule start_generation() when biome_data is valid.
        // Previously this only fired when generation_scheduled || _force_full_regeneration,
        // but those flags are false at startup when the Inspector seed matches the default (0),
        // causing start_generation() to never be called and the timer to never start.
        if (biome_data.is_valid()) {
            VIVID_LOG("[TERRAIN] Scheduling start_generation() — biome_data valid");
            call_deferred("start_generation");
        } else {
            VIVID_ERR("[TERRAIN] ERROR: biome_data is NULL → pregeneration skipped");
        }
    }
}

void VividTerrainManager::start_generation() {
    // PROFESSIONAL NOTE: enable_voxelization controls ONLY the voxel pipeline.
    // start_generation() drives heightmap streaming and must always run.

    if (is_editor_mode) {
        VIVID_LOG("[EDITOR] start_generation() called — pregenerating world");
        Vector3 start_pos = get_player_position();
        if (start_pos == Vector3()) {
            start_pos = get_global_position();
        }
        pregenerate_world(start_pos);
    } else {
        if (update_timer) update_timer->start();
    }
}

// ========================================================================
// PROFESSIONAL NOTE: _process is the main-thread orchestration point.
// Each frame, in order:
//   1. Persistence deferred jobs
//   2. Pregeneration queue
//   3. Generation queue (LOD changes)
//   4. Event-driven streaming check
//   5. Background mesh finalization
//   6. Voxel worker results + dispatch
//   7. Collision management
// All subsystem calls are sequential on main thread.
// ========================================================================
void VividTerrainManager::_process(double delta) {
    if (is_editor_mode) {
        process_deferred_jobs();
        // Heights of a world with no cache come from workers in the editor too; without this
        // the first launch showed an empty world until something regenerated it synchronously.
        jobs.process_heightmap_results();
        _editor_follow_save(delta);
        return;
    }

    if (!is_inside_tree()) return;
    share_since = vivid_prof::now_usec();

    // WORLD-CLOCK
    world_time += delta * (double)time_scale;
    clock_save_accum += delta;
    if (clock_save_accum >= CLOCK_SAVE_PERIOD) {
        VIVID_PROF_SCOPE(PERSIST);
        clock_save_accum = 0.0;
        _save_world_clock();
    }

    VIVID_PROF_FRAME();
    VIVID_PROF_SCOPE(TERRAIN);

    // While the world is pregenerating there is no gameplay frame budget to protect, and the
    // per-frame save cap was the throttle that stretched world generation over hundreds of
    // frames. Burst-drain it until the queue is done.
    const bool pregen_active = !generator.pregen_queue.is_empty();
    {
        VIVID_PROF_SCOPE(PERSIST);
        persistence.process_deferred_jobs(pregen_active);
        if (!is_editor_mode && Engine::get_singleton()->get_process_frames() % 20 == 0) persistence.save_some_edits(seed);
    }

    // PROFESSIONAL NOTE: enable_voxelization controls ONLY the voxel pipeline.
    // Heightmap generation, streaming, mesh creation and collisions must continue
    // to work normally when enable_voxelization is false.

    // Pregeneration queue
    if (!generator.pregen_queue.is_empty()) {
        VIVID_PROF_SCOPE(PREGEN);
        generator.process_pregen_queue();
    }

    // Generation queue (LOD changes) — pass facade's queue by reference
    {
        VIVID_PROF_SCOPE(GEN_QUEUE);
        std::lock_guard<std::mutex> lock(generation_queue_mutex);
        generator.process_generation_queue(2, generation_queue);
    }

    // Event-driven streaming
    Vector3 player_pos = get_player_position();
    if (player_pos != Vector3()) {
        Vector2i current_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);

        if (current_chunk != last_player_chunk) {
            last_player_chunk = current_chunk;
            VIVID_PROF_SCOPE(STREAMING);
            update_streaming(current_chunk);
            VIVID_LOG_HOT("[STREAMING] Player entered chunk ", current_chunk, " — triggering update_streaming()");
        }
    }

    // Passive LOD-maintenance scan (2026-08-11 rewrite): converge every active chunk to the
    // render mode + voxel LOD its CURRENT distance wants, moving at most one step per pass.
    //   - not voxelized yet, mode != HEIGHTMAP_ONLY   → queue_voxelize (dispatched at target LOD)
    //   - voxelized, applied render mode != target     → queue_voxelize (re-mesh to switch mode)
    //   - voxelized, applied voxel LOD != target       → enqueue a one-step LOD change
    // A chunk already at (target mode, target LOD) does nothing — no more low->high re-climb.
    static int passive_scan_counter = 0;
    passive_scan_counter++;
    if (enable_voxelization && use_voxel_mode && !is_editor_mode && passive_scan_counter % 15 == 0) {
        VIVID_PROF_SCOPE(LOD_SCAN);
        Vector3 ppos = get_player_position();
        if (ppos != Vector3()) {
            Vector2i pchunk = world_to_chunk_coords(ppos.x, ppos.z);
            for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
                VividTerrainChunk *ch = pair.value;
                if (!ch || ch->is_queued_for_deletion() || !ch->is_inside_tree()) continue;
                if (ch->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;

                int dx = std::abs(pair.key.x - pchunk.x);
                int dz = std::abs(pair.key.y - pchunk.y);
                if (dx > render_distance + 4 || dz > render_distance + 4) continue;

                int target_mode = (int)_compute_render_mode_for_chunk(pair.key);

                if (!ch->is_voxelized) {
                    // First voxelization only for chunks that actually get a voxel surface —
                    // or that have saved edits (EDIT-HM): the pass creates the sparse layer,
                    // which restores the edits, and the empty HEIGHTMAP_ONLY result re-carves
                    // the heightmap mesh, so a far crater survives a reload.
                    if (target_mode != (int)HEIGHTMAP_ONLY || persistence.has_voxel_edits(seed, pair.key)) {
                        queue_voxelize_chunk(pair.key);
                    }
                    continue;
                }

                VividSparseVoxelChunk *sv = ch->sparse_voxel_chunk;
                if (!sv) continue;

                // Render-mode change (e.g. DEPTH_AWARE <-> HEIGHTMAP_ONLY, or -> FULL_VOXEL):
                // re-mesh through the voxelization path (the dedup guard allows it since mode differs).
                if (sv->get_voxel_render_mode() != target_mode) {
                    queue_voxelize_chunk(pair.key);
                    continue;
                }

                // Same mode, voxel LOD differs from distance target → schedule a one-step change.
                if (target_mode != (int)HEIGHTMAP_ONLY &&
                    sv->get_current_voxel_lod() != _compute_target_voxel_lod(pair.key)) {
                    queue_lod_upgrade(pair.key);
                }
            }
        }
    }

    // Voxel worker pipeline: dispatch + finalize, in the job system's own order.
    jobs.process_frame();

    // P0-LIFE: Drain deferred sparse_voxel_chunk frees
    {
        VIVID_PROF_SCOPE(SPARSE_FREE);
        jobs.process_pending_sparse_free();
    }

    // Collision throttling
    {
        VIVID_PROF_SCOPE(HM_COLLISION);
        update_collisions();
    }
    // FULL_VOXEL colliders queued by mesh finalize, within their frame budget (COL-QUEUE).
    collision_mgr.process_voxel_colliders(get_player_position(), this);
    far_terrain.process(get_player_position());
    debris.process(delta);
    fissures.process(delta);
    rewind.process(delta);
}

void VividTerrainManager::_editor_follow_save(double delta) {
    editor_poll -= delta;
    if (editor_poll > 0.0 || !save_system) return;
    editor_poll = 2.0;
    const String clock = save_system->get_world_dir(seed) + String("world_clock.json");
    const uint64_t stamp = FileAccess::file_exists(clock) ? FileAccess::get_modified_time(clock) : 0;
    const bool first = editor_save_stamp == 0;
    if (stamp == editor_save_stamp) return;
    editor_save_stamp = stamp;
    if (first) return; // the chunks were just built from this very save
    persistence.forget_edits();
    for (const KeyValue<Vector2i, VividTerrainChunk *> &pair : active_chunks) {
        if (pair.value) pair.value->sync_saved_edits(true);
    }
}

void VividTerrainManager::set_ground_parameter(const StringName &p_name, const Variant &p_value) {
    // GROUND-PARAM: callers say it every frame, the material hears it only when it changed. A texture
    // set again, even the same one, makes the engine rebuild the material and everything drawn with it.
    const Ref<ShaderMaterial> near_material = terrain_material;
    for (const Ref<ShaderMaterial> &m : { near_material, far_terrain.get_material(), debris.get_material() })
        if (m.is_valid() && m->get_shader_parameter(p_name) != p_value) m->set_shader_parameter(p_name, p_value);
}

// ========================================================================
// ORCHESTRATION — thin wrappers delegating to subsystems
// ========================================================================

void VividTerrainManager::update_chunks(const Vector3 &player_position) {
    streamer.update_chunks(player_position, is_editor_mode, render_distance,
                           hysteresis_chunks, chunk_size);
}

void VividTerrainManager::update_streaming(const Vector2i &current_chunk) {
    if (verbose_logging) {
        VIVID_LOG_HOT("[STREAMING] Update triggered. Player Chunk: (", current_chunk.x, ", ", current_chunk.y,
            "). Active Chunks: ", active_chunks.size());
    }

    if (!is_editor_mode) persistence.read_ahead(seed, current_chunk, render_distance + 6); // EDITS-AHEAD
    streamer.update_streaming(current_chunk, is_editor_mode, render_distance,
                              hysteresis_chunks, chunk_size, seed,
                              use_voxel_mode ? 1 : 0, collision_radius_chunks);
}

void VividTerrainManager::update_collisions() {
    // P0-COL-2: The flag gates CREATION of heightmap colliders only.
    // Cleanup of existing heightmap colliders must still run while the flag is
    // OFF (fixes phantom heightmap colliders from MEMORY_CACHE restore / pregen).
    collision_mgr.heightmap_collisions_enabled = generate_heightmap_collisions;

    if (!generate_heightmap_collisions) {
        // P0-COL-2: No creation while flag is OFF, but still remove heightmap
        // colliders that exist (e.g. created before inspector property applied).
        // FULL_VOXEL voxel collision bodies on VividSparseVoxelChunk are untouched.
        int removed_count = 0;
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
            VividTerrainChunk *chunk = pair.value;
            if (chunk && chunk->is_inside_tree() && chunk->generation_state.load() == VividTerrainChunk::MESH_BUILT && chunk->has_collision_node()) {
                chunk->remove_collision();
                removed_count++;
            }
        }
        if (removed_count > 0) {
            VIVID_LOG_HOT("[COLLISION] heightmap collisions disabled — removed ", removed_count, " existing heightmap collider(s)");
        }
        return;
    }

    Vector3 player_pos = get_player_position();
    if (player_pos == Vector3()) return;

    Vector2i player_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);

    collision_mgr.update_collisions(player_pos, player_chunk, active_chunks,
                                    collision_radius_chunks, hysteresis_chunks, chunk_size);
}

void VividTerrainManager::pregenerate_world(const Vector3 &player_pos) {
    // PROFESSIONAL NOTE: Pregeneration generates heightmap data — it must NOT be
    // gated on enable_voxelization (which controls only the voxel pipeline).
    generator.pregenerate_world(player_pos, is_editor_mode, seed,
                                hysteresis_chunks, pregenerate_radius);
}

// ========================================================================
// HYBRID VOXEL MODE HELPERS
// ========================================================================

float VividTerrainManager::get_chunk_distance_to_player(const Vector2i& coords) const {
    Vector3 player_pos = get_player_position();
    if (player_pos == Vector3()) return 1000.0f;

    float chunk_center_x = (float)coords.x * chunk_size + chunk_size * 0.5f;
    float chunk_center_z = (float)coords.y * chunk_size + chunk_size * 0.5f;

    float dx = player_pos.x - chunk_center_x;
    float dz = player_pos.z - chunk_center_z;

    return std::sqrt(dx * dx + dz * dz);
}

VoxelRenderMode VividTerrainManager::_compute_render_mode_for_chunk(const Vector2i& coords) const {
    float dist = get_chunk_distance_to_player(coords);
    float chunk_dist = dist / (float)chunk_size;

    if (chunk_dist < full_voxel_distance) return FULL_VOXEL;
    if (chunk_dist < depth_aware_distance) return DEPTH_AWARE;
    return HEIGHTMAP_ONLY;
}

// PROFESSIONAL NOTE (LOD lifecycle, 2026-08-11): the target voxel LOD is a pure function
// of distance. FULL_VOXEL chunks are always finest (0). Inside the DEPTH_AWARE band the LOD
// steps one level coarser every `voxel_lod_distance` chunks. Chunks are meshed DIRECTLY at
// this target (no low->high climb), and LOD maintenance moves one step toward it in either
// direction — so a chunk already at its target does no work.
int VividTerrainManager::_compute_target_voxel_lod(const Vector2i& coords) const {
    float chunk_dist = get_chunk_distance_to_player(coords) / (float)chunk_size;
    // FULL_VOXEL ring: finest detail (step=1). It also carries collision.
    if (chunk_dist < full_voxel_distance) return VividSparseVoxelChunk::MAX_VOXEL_LOD; // 0
    // DEPTH_AWARE band: drop one LOD level every `voxel_lod_distance` chunks.
    //
    // SEAM FIX (2026-09-08): this used to start at LOD 1, one level coarser than the
    // FULL_VOXEL ring, so the very first DEPTH_AWARE chunk always meshed at step=2 against a
    // step=1 neighbour. Two chunks meshed at different steps sample different world positions
    // along their shared border, so their surfaces cannot line up — that is the crack that
    // survived the halo fix, and it sat exactly where the player stands (full_voxel_distance
    // is only a couple of chunks out). Marching Cubes has the same defect; it is a property of
    // mixed-resolution neighbours, not of the mesher.
    //
    // Now the band starts at LOD 0 and `voxel_lod_distance` alone decides where it coarsens:
    // set it wider than the visible radius for a seam-free band (more geometry), narrower to
    // trade geometry for a visible LOD boundary further out. DEPTH_AWARE still skips voxel
    // collision — that is the render MODE, independent of this step.
    float step = (voxel_lod_distance < 0.01f) ? 1.0f : voxel_lod_distance;
    int lod = (int)((chunk_dist - full_voxel_distance) / step);
    if (lod < 0) lod = 0;
    // Distance LOD stops at step 4 (LOD 2): step 8 loses small craters and most relief, and
    // skirts (LOD-SKIRT) hide cracks of up to ~2 steps.
    if (lod > MAX_DISTANCE_VOXEL_LOD) lod = MAX_DISTANCE_VOXEL_LOD;
    return lod;
}

// ========================================================================
// GENERATION DATA
// ========================================================================

PackedFloat32Array VividTerrainManager::generate_chunk_data(const Vector2i &coords) {
    return generator.generate_chunk_data(coords, chunk_size, biome_data);
}

// ========================================================================
// CHUNK COORDINATE HELPERS
// ========================================================================

Vector2i VividTerrainManager::world_to_chunk_coords(float world_x, float world_z) const {
    return Vector2i((int)floor(world_x / chunk_size), (int)floor(world_z / chunk_size));
}

Vector2i VividTerrainManager::_world_to_grid(const Vector3 &world_pos) {
    return world_to_chunk_coords(world_pos.x, world_pos.z);
}

VividTerrainChunk* VividTerrainManager::get_chunk_at(const Vector3 &world_pos) {
    Vector2i grid_coords = _world_to_grid(world_pos);
    if (active_chunks.has(grid_coords)) return active_chunks[grid_coords];
    return nullptr;
}

// ========================================================================
// CACHE EVICTION
// ========================================================================

void VividTerrainManager::_evict_old_cache_entries() {
    std::lock_guard<std::mutex> lock(heightmap_cache_mutex);

    if (heightmap_cache.size() <= MAX_CACHE_SIZE) return;

    int to_evict = heightmap_cache.size() - MAX_CACHE_SIZE;
    VIVID_LOG_HOT("[CACHE-EVICT] Cache size ", heightmap_cache.size(), " exceeds MAX ",
        MAX_CACHE_SIZE, " — evicting ", to_evict, " oldest entries");

    for (int i = 0; i < to_evict && !heightmap_cache_lru.is_empty(); i++) {
        Vector2i oldest = heightmap_cache_lru.front()->get();
        heightmap_cache_lru.pop_front();

        if (heightmap_cache.has(oldest)) {
            heightmap_cache.erase(oldest);

            std::lock_guard<std::mutex> elock(edge_cache_mutex);
            edge_height_cache.erase(oldest);
        }
    }

    VIVID_LOG_HOT("[CACHE-EVICT] Eviction complete — cache size now ", heightmap_cache.size());
}

// ========================================================================
// CLEAR / RESET / RECONFIGURE
// ========================================================================

// ========================================================================
// WORLD LIFECYCLE — delegates to VividWorldLifecycle
//
// The bodies moved to vivid_world_lifecycle.cpp; these wrappers stay because Godot resolves
// call_deferred("force_editor_refresh") and call_deferred("_spawn_batch") by NAME at runtime.
// Deleting them would compile cleanly and break the scene at runtime.
// ========================================================================

void VividTerrainManager::_clear_all_chunks() { lifecycle.clear_all_chunks(); }
void VividTerrainManager::_reset_terrain_for_new_seed(int64_t new_seed) { lifecycle.reset_for_new_seed(new_seed); }
void VividTerrainManager::reconfigure_all_chunks() { lifecycle.reconfigure_all_chunks(); }
void VividTerrainManager::regenerate_all_visible_chunks() { lifecycle.regenerate_all_visible_chunks(); }
void VividTerrainManager::force_editor_refresh() { lifecycle.force_editor_refresh(); }
void VividTerrainManager::spawn_all_cached_chunks() { lifecycle.spawn_all_cached_chunks(); }
void VividTerrainManager::_spawn_batch() { lifecycle.spawn_batch(); }

// ========================================================================
// BIOME SIGNALS
// ========================================================================

void VividTerrainManager::_connect_biome_signals() {
    if (biome_data.is_null()) return;

    Callable biome_changed_callable = callable_mp(this, &VividTerrainManager::_on_biome_data_changed);
    if (biome_data->is_connected("changed", biome_changed_callable)) {
        biome_data->disconnect("changed", biome_changed_callable);
    }
    biome_data->connect("changed", biome_changed_callable);

    Ref<FastNoiseLite> noise = biome_data->get_base_noise();
    if (noise.is_valid()) {
        Callable noise_changed_callable = callable_mp(this, &VividTerrainManager::_on_noise_changed);
        if (noise->is_connected("changed", noise_changed_callable)) {
            noise->disconnect("changed", noise_changed_callable);
        }
        noise->connect("changed", noise_changed_callable);
    }
}

void VividTerrainManager::_on_update_timer_timeout() {
    if (is_editor_mode) {
        return;
    }

    Vector3 player_pos = get_player_position();
    if (player_pos == Vector3()) return;
    Vector2i player_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);
    last_player_chunk = player_chunk;
    update_chunks(player_pos);
    notify_property_list_changed();
}

void VividTerrainManager::_on_biome_data_changed() {
    if (update_pending) return;
    update_pending = true;
    call_deferred("_do_deferred_update");
}

void VividTerrainManager::_on_noise_changed() { _on_biome_data_changed(); }

void VividTerrainManager::_do_deferred_update() {
    update_pending = false;
    if (!is_inside_tree()) return;

    if (biome_setup_in_progress) {
        VIVID_LOG("[BIOME] Deferred update skipped (setup in progress)");
        return;
    }

    if (save_system && biome_data.is_valid()) {
        if (save_system->validate_biome_compatibility(seed, biome_data)) {
            VIVID_LOG("[BIOME] Deferred update — biome_hash MATCHES saved → no invalidation needed");
            return;
        }

        VIVID_LOG("[BIOME] Biome hash CHANGED → deleting world folder (seed ", seed, ")");
        persistence.forget_edits(); // first: a write still running would bring the folder back
        save_system->delete_world_folder(seed);
        blows.clear();
        persistence.drop_save_jobs(seed); // heights of the old shape
    }
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        heightmap_cache.clear();
    }
    {
        std::lock_guard<std::mutex> elock(edge_cache_mutex);
        edge_height_cache.clear();
    }
    generator.world_pregenerated = false;
    generator.world_loaded_from_disk = false;

    Vector3 pos = get_player_position();
    if (pos == Vector3()) {
        pos = Vector3(0, 20, 0);
    }
    VIVID_LOG("[BIOME] Starting new pregeneration for seed ", seed);
    call_deferred("pregenerate_world", pos);

    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->generate_chunk_optimized();
        }
    }
}

// ========================================================================
// PROPERTY SETTERS
// ========================================================================

void VividTerrainManager::set_biome_data(const Ref<VividBiomeData> p_data) {
    if (biome_data == p_data) return;
    if (biome_data.is_valid()) {
        if (biome_data->is_connected("changed", callable_mp(this, &VividTerrainManager::_on_biome_data_changed)))
            biome_data->disconnect("changed", callable_mp(this, &VividTerrainManager::_on_biome_data_changed));
        Ref<FastNoiseLite> old_noise = biome_data->get_base_noise();
        if (old_noise.is_valid() && old_noise->is_connected("changed", callable_mp(this, &VividTerrainManager::_on_noise_changed)))
            old_noise->disconnect("changed", callable_mp(this, &VividTerrainManager::_on_noise_changed));
    }

    biome_setup_in_progress = true;

    biome_data = p_data;
    _connect_biome_signals();

    if (biome_data.is_valid()) {
        biome_data->apply_refraction_mode();
    }

    biome_setup_in_progress = false;

    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (pair.value) {
            pair.value->set_biome_data(biome_data);
            if (terrain_material.is_valid()) pair.value->set_material_override(terrain_material);
        }
    }
}

void VividTerrainManager::set_seed(int p_seed) {
    if (seed == p_seed) return;

    int64_t old_seed = static_cast<int64_t>(seed);
    int64_t new_seed = static_cast<int64_t>(p_seed);

    VIVID_LOG("[SEED] Switching seed (", old_seed, " → ", new_seed, ") — old world stays on disk forever");

    // Flush cuts under the OLD seed: the reset below tears the chunks down after `seed` has
    // already changed, and they would otherwise be written into the new world's folder.
    persist_all_voxel_edits();
    _save_world_clock();

    fissures.clear();
    rewind.clear();
    debris.clear(); // pieces of the old world
    seed = p_seed;
    _current_seed = new_seed;
    _load_world_clock();

    _reset_terrain_for_new_seed(new_seed);
}

void VividTerrainManager::_load_world_clock() {
    double t = 0.0;
    world_time = (save_system && save_system->load_world_clock(seed, t)) ? t : 0.0;
    clock_save_accum = 0.0;
    blows.clear();
    if (save_system) {
        const PackedByteArray file = save_system->load_blows(seed);
        if (blows.read(file.ptr(), (size_t)file.size()) && !is_editor_mode) save_system->save_blows(seed, blows.everything(), false);
    }
    if (water) water->load_held();
    VIVID_LOG("[CLOCK] world ", (int64_t)seed, " time ", world_time, " s");
}

void VividTerrainManager::_save_world_clock() {
    if (!save_system || is_editor_mode) return;
    save_system->save_world_clock(seed, world_time);
    if (water) water->save_held();
    const std::vector<uint8_t> changed = blows.take_changes();
    if (!changed.empty()) save_system->save_blows(seed, changed, true);
}

void VividTerrainManager::set_render_distance(int distance) {
    if (render_distance == distance) return;

    VIVID_LOG("[EDITOR] Property changed. render_distance: ", distance);
    render_distance = distance;

    _clear_all_chunks();
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        heightmap_cache.clear();
    }
    {
        std::lock_guard<std::mutex> elock(edge_cache_mutex);
        edge_height_cache.clear();
    }
    generator.world_pregenerated = false;
    generator.world_loaded_from_disk = false;
    last_player_chunk = Vector2i(999999, 999999);

    if (is_editor_mode) {
        call_deferred("start_generation");
    }
    notify_property_list_changed();
}

void VividTerrainManager::set_chunk_size(float size) {
    int new_size = (int)size;
    if (chunk_size == new_size) return;

    VIVID_LOG("[EDITOR] Property changed. chunk_size: ", new_size);
    chunk_size = new_size;
    voxel_grid_resolution = chunk_size + 1;

    reconfigure_all_chunks();
}

void VividTerrainManager::set_terrain_material(const Ref<Material> p_material) {
    terrain_material = p_material;
    if (!terrain_material.is_valid()) {
        Ref<StandardMaterial3D> fallback;
        fallback.instantiate();
        fallback->set_albedo(Color(0.0f, 1.0f, 0.0f));
        terrain_material = fallback;
    }
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (pair.value) pair.value->set_material_override(terrain_material);
    }
}

void VividTerrainManager::set_player_node_path(const NodePath &p_path) { player_node_path = p_path; }
NodePath VividTerrainManager::get_player_node_path() const { return player_node_path; }

void VividTerrainManager::set_collision_radius_chunks(int val) {
    collision_radius_chunks = val < 2 ? 2 : (val > 12 ? 12 : val);
    notify_property_list_changed();
}

void VividTerrainManager::set_hysteresis_chunks(int val) {
    int new_val = val < 3 ? 3 : (val > 15 ? 15 : val);
    if (hysteresis_chunks == new_val) return;

    VIVID_LOG("[EDITOR] Property changed. hysteresis_chunks: ", new_val);
    hysteresis_chunks = new_val;

    if (is_editor_mode) {
        call_deferred("force_editor_refresh");
    }
    notify_property_list_changed();
}

// ========================================================================
// ENABLE VOXELIZATION TOGGLE
// ========================================================================

void VividTerrainManager::set_enable_voxelization(bool p_enabled) {
    if (enable_voxelization == p_enabled) return;

    enable_voxelization = p_enabled;
    VIVID_LOG_HOT("[VOXEL] enable_voxelization set to: ", enable_voxelization ? "ENABLED" : "DISABLED");

    if (!enable_voxelization) {
        // Clear voxel-specific queues only — heightmap generation queues
        // must NOT be cleared (they serve the heightmap pipeline).
        jobs.clear_queues();
        VIVID_LOG_HOT("[VOXEL] Voxelization queues cleared (heightmap queues preserved)");
    } else {
        // Toggled back on at runtime — restart generation if appropriate
        if (!is_editor_mode && is_inside_tree() && biome_data.is_valid()) {
            VIVID_LOG_HOT("[VOXEL] Toggled on — restarting generation");
            Vector3 pos = get_player_position();
            if (pos == Vector3()) {
                pos = Vector3(0, 20, 0);
            }
            generator.world_pregenerated = false;
            generator.world_loaded_from_disk = false;
            generator.generation_scheduled = true;
            last_player_chunk = Vector2i(999999, 999999);
            if (update_timer) update_timer->start();
            pregenerate_world(pos);
        }
    }
}

// ========================================================================
// GENERATE HEIGHTMAP COLLISIONS TOGGLE
// ========================================================================

void VividTerrainManager::set_generate_heightmap_collisions(bool p_enabled) {
    // P0-COL-2: Do NOT early-return on unchanged value. When the flag is OFF from
    // scene load (value "unchanged"), this setter may still be the ONLY one-shot
    // cleanup opportunity for heightmap colliders that were created before the
    // inspector property was applied (MEMORY_CACHE restore / editor pregen).
    bool changed = (generate_heightmap_collisions != p_enabled);
    generate_heightmap_collisions = p_enabled;

    if (changed) {
        VIVID_LOG_HOT("[COLLISION] generate_heightmap_collisions set to: ",
                  generate_heightmap_collisions ? "ENABLED" : "DISABLED");
    }

    // P0-COL-2: Sync the collision manager flag ALWAYS (not only on change) so
    // the collision manager's create-gate is consistent with the live manager flag.
    collision_mgr.heightmap_collisions_enabled = p_enabled;

    if (!generate_heightmap_collisions) {
        // Runtime toggle-off: remove heightmap collisions only.
        // PROFESSIONAL NOTE: Voxel collisions (StaticBody3D on VividSparseVoxelChunk)
        // are managed independently and NOT removed when heightmap collisions toggle off.
        // Voxel collision creates its own bodies for FULL_VOXEL chunks.
        int removed_count = 0;
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
            VividTerrainChunk *chunk = pair.value;
            if (chunk && chunk->is_inside_tree() && chunk->has_collision_node()) {
                chunk->remove_collision();
                removed_count++;
            }
        }
        if (removed_count > 0) {
            VIVID_LOG_HOT("[COLLISION] Removed ", removed_count, " heightmap collision(s) (voxel collisions preserved)");
        }
    }
    // When toggled on, collisions will be lazily created by update_collisions()
    // on the next frame via collision_mgr.update_collisions().
}

// ========================================================================
// HYBRID DISTANCE CONTROLS
// ========================================================================
// PROFESSIONAL NOTE: these only change how far each render mode / voxel LOD reaches.
// No teardown needed — the next LOD-maintenance pass converges every active chunk to the
// new targets one step at a time (idempotent once converged).

void VividTerrainManager::set_full_voxel_distance(float v) {
    full_voxel_distance = v < 0.5f ? 0.5f : v;
    notify_property_list_changed();
}

void VividTerrainManager::set_depth_aware_distance(float v) {
    // Keep DEPTH_AWARE strictly outside the FULL_VOXEL ring.
    depth_aware_distance = v < full_voxel_distance + 0.5f ? full_voxel_distance + 0.5f : v;
    notify_property_list_changed();
}

void VividTerrainManager::set_voxel_lod_distance(float v) {
    voxel_lod_distance = v < 0.25f ? 0.25f : v;
    notify_property_list_changed();
}

void VividTerrainManager::set_voxel_mesh_algorithm(int v) {
    // Only affects chunks meshed after this point — existing meshes are left alone rather
    // than force-re-meshed, so flipping the flag can never stall a frame or race a worker
    // that already holds a claim on a chunk.
    voxel_mesh_algorithm = (v == (int)MESH_ALGO_SURFACE_NETS)
        ? (int)MESH_ALGO_SURFACE_NETS : (int)MESH_ALGO_MARCHING_CUBES;
    notify_property_list_changed();
}

void VividTerrainManager::set_verbose_logging(bool p_enabled) {
    verbose_logging = p_enabled;
    // Single owner of the switch: the macro reads this one global, so every subsystem —
    // streamer, generator, save system, sparse layer — follows the same toggle.
    vivid_log::g_verbose_terrain = p_enabled;
}

void VividTerrainManager::set_surface_nets_sharpness(float v) {
    surface_nets_sharpness = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    notify_property_list_changed();
}

// ========================================================================
// LOD CALCULATION
// ========================================================================

int VividTerrainManager::calculate_lod_level(float distance) {
    return generator.calculate_lod_level(distance, chunk_size, render_distance, lod_levels, lod_threshold);
}

// PERF (2026-09-06): resolving player_node_path walks the scene tree by NodePath on every
// call. The per-chunk helpers built on top of this — get_chunk_distance_to_player →
// _compute_render_mode_for_chunk / _compute_target_voxel_lod — are called once or twice PER
// CHUNK by the passive LOD scan, by queue_voxelize_chunk and by the streamer prefetch loop,
// so an uncached read costs hundreds of tree walks per pass. The player cannot move between
// two main-thread reads inside one frame, so the resolved position is memoized per process
// frame; the fallback chain below is unchanged. Main-thread only: every caller (_process,
// update_streaming, pregen, spawn_batch, the update timer) runs there, and worker tasks never
// touch the Node API. last_valid_player_position keeps its own meaning — last SUCCESSFUL
// resolve — and is deliberately not overwritten by the (0,20,0) fallback.
Vector3 VividTerrainManager::get_player_position() const {
    if (is_editor_mode) {
        return Vector3(0, 0, 0);
    }

    const uint64_t frame = Engine::get_singleton()->get_process_frames();
    if (player_position_frame == frame) {
        return frame_player_position;
    }

    Vector3 pos(0, 20, 0);
    bool resolved = false;

    if (Node3D *player = Object::cast_to<Node3D>(get_node_or_null(player_node_path))) {
        if (player->is_inside_tree()) {
            pos = player->get_global_position();
            resolved = true;
        }
    }

    if (!resolved) {
        if (Viewport *vp = get_viewport()) {
            if (Camera3D *cam = vp->get_camera_3d()) {
                if (cam->is_inside_tree()) {
                    pos = cam->get_global_position();
                    resolved = true;
                }
            }
        }
    }

    if (resolved) {
        last_valid_player_position = pos;
    } else if (last_valid_player_position != Vector3()) {
        pos = last_valid_player_position;
    }

    player_position_frame = frame;
    frame_player_position = pos;
    return pos;
}

int VividTerrainManager::get_lod_stride(int lod_level) {
    switch (lod_level) { case 0: return 1; case 1: return 2; default: return 1; }
}

// ========================================================================
// VOXEL MODE
// ========================================================================

void VividTerrainManager::set_use_voxel_mode(bool p_enabled) {
    if (use_voxel_mode == p_enabled) return;

    use_voxel_mode = p_enabled;
    VIVID_LOG_HOT("[VOXEL] Voxel mode set to: ", use_voxel_mode ? "ENABLED" : "DISABLED");

    // PROFESSIONAL NOTE: Respect enable_voxelization flag.
    if (use_voxel_mode && !is_editor_mode && enable_voxelization) {
        VIVID_LOG_HOT("[VOXEL] Queueing all active chunks for voxelization...");
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
            queue_voxelize_chunk(pair.key);
        }
    }
}


// ========================================================================
// TERRAFORMING — world-space CSG brushes
// ========================================================================

std::shared_ptr<VividVoxelEdits> VividTerrainManager::edits_of(const Vector2i &coords, bool p_create) {
    const std::shared_ptr<VividVoxelEdits> e = persistence.edits_of(seed, coords, p_create, chunk_size);
    if (e) {
        observe_edit_time(e->latest_time()); // EDIT-TIME monotonic guard
        if (!blows.knows(e->newest_cause())) { // saved after the journal was
            const Vector2i corner = coords * chunk_size;
            for (const VividVoxelEdits::Deed &d : e->done_after(-1e30)) blows.meet(d.cause, d.time, corner, corner + Vector2i(chunk_size - 1, chunk_size - 1));
        }
    }
    return e;
}

bool VividTerrainManager::_edit_chunk(const Vector2i &coords, float p_floor, const Edit &p_edit, bool p_seen) {
    VividTerrainChunk *chunk = active_chunks.has(coords) ? active_chunks[coords] : nullptr;
    // Creating the sparse layer is a main-thread scene-tree operation; this is the main thread.
    VividSparseVoxelChunk *sv = chunk ? chunk->get_or_create_sparse_voxel_chunk() : nullptr;
    const std::shared_ptr<VividVoxelEdits> edits = edits_of(coords, true);
    const uint32_t before = edits->revision();
    // Floor first, and unconditionally. A chunk at the edge of the coupling radius can
    // receive no lattice point of this brush at all once the carve is clipped to what
    // it can sample -- and it is precisely that chunk which would otherwise keep the
    // shallow slab and re-open the seam.
    if (p_floor < 1e8f) edits->require_floor_y(p_floor);
    const VividEditBounds wrote = p_edit(*edits, VividSparseVoxelChunk::sampled_region(coords, chunk_size));
    if (edits->revision() == before) return false;
    persistence.mark_edited(seed, coords);
    if (p_seen) far_terrain.edited(coords);
    if (water) water->edited(coords);
    if (!sv || !p_seen) return true; // the far shell shows it
    sv->mark_dirty_bricks(wrote);
    sv->asked_edit_revision = edits->revision();
    // Timestamp for the latency read-out. Overwrites any earlier pending entry, so
    // rapid repeat hits on one chunk measure the most recent brush, not the first.
    deform_pending_usec[coords] = Time::get_singleton()->get_ticks_usec();
    // Forced: the chunk is still at its target LOD and render mode, so the normal
    // convergence early-out would drop this.
    queue_voxelize_chunk(coords, true);
    return true;
}

int VividTerrainManager::_edit_chunks(const Vector2i &p_lo, const Vector2i &p_hi, float p_floor, const Edit &p_edit, bool p_seen) {
    // ===== COUPLING RADIUS =====
    // A chunk is affected by this brush when the brush's lattice AABB reaches into the region
    // that chunk SAMPLES: its own footprint widened by the halo, 2*step cells on each X/Z side.
    //
    // The previous rule padded the brush's CONTINUOUS extents by a flat two world units, which
    // is below the halo at every LOD and also ignores the rounding out to lattice points.
    // Worked example at chunk_size 64: a sphere of radius 4 centred at x = 70 writes lattice
    // x = 65..75, and chunk 0 -- which ENDS at x = 64 -- samples out to x = 66 even at the
    // finest LOD, so it reads two of those points and is coupled. Yet the old bound,
    // floor((70 - 4 - 2) / 64), selected chunk 1 alone. Chunk 0 kept a stale density at the
    // shared cells and, once the shaft went below its own relief, a SHALLOWER GRID FLOOR:
    // geometry on one side of the seam and no samples at all on the other. Modelled over a
    // 24-brush shaft beside that border the two floors ended up 4 world units apart -- a slot
    // that tall and one cell wide, running along the border at the bottom of the shaft. That
    // is what you fall through.
    const float halo = VividSparseVoxelChunk::max_grid_halo_world(chunk_size), cs = (float)chunk_size;
    int touched = 0;
    for (int cz = (int)std::floor(((float)p_lo.y - halo) / cs); cz <= (int)std::floor(((float)p_hi.y + halo) / cs); cz++) {
        for (int cx = (int)std::floor(((float)p_lo.x - halo) / cs); cx <= (int)std::floor(((float)p_hi.x + halo) / cs); cx++) {
            touched += _edit_chunk(Vector2i(cx, cz), p_floor, p_edit, p_seen);
        }
    }
    return touched;
}

void VividTerrainManager::_apply_brush(int p_shape, const Vector3 &p_center,
                                       const Vector3 &p_extents, const Basis &p_basis, VividBlow p_blow) {
    if (chunk_size <= 0) return;
    VIVID_PROF_SCOPE(BRUSH);

    // The lattice AABB this brush writes, resolved ONCE and shared by every chunk. Asking
    // VividVoxelEdits for it rather than re-deriving it here is what stops the coupling test
    // and the carve from ever disagreeing about how far a brush reaches -- for an ORIENTED box
    // that reach is not something you can read off the half-extents.
    const VividEditBounds brush = p_shape == BRUSH_BLADE ? VividVoxelEdits::blade_bounds(p_center, Vector2(p_extents.x, p_extents.z), p_basis) : (p_shape == BRUSH_BOX)
        ? VividVoxelEdits::box_bounds(p_center, p_extents, p_basis)
        : p_shape == BRUSH_WEDGE ? VividVoxelEdits::wedge_bounds(p_center, p_extents, p_basis)
        : VividVoxelEdits::sphere_bounds(p_center, p_extents.x);
    if (!brush.valid) return;
    const Vector2i from(brush.min_voxel.x, brush.min_voxel.z), upto(brush.max_voxel.x, brush.max_voxel.z);
    if (p_blow.cause == 0) p_blow.cause = blows.begin(world_time, from, upto);
    _note_blow(p_blow.cause, from, upto);

    // ===== CROSS-CHUNK FLOOR =====
    // One value, taken from the BRUSH and not from any chunk, so that every coupled chunk sizes
    // its density slab down to the same world-Y plane and the floor of a shaft stays one
    // continuous slab across the border. It is the brush's lattice bottom rather than its
    // deepest actually-carved sample: the two differ by at most the edit padding, and a floor
    // that is identical everywhere is worth more than one that is tight.
    const float required_floor = p_shape == BRUSH_BLADE ? 1e9f : (float)brush.min_voxel.y;

    // EDIT-TIME: every chunk's copy of one brush carries the same world-clock stamp.
    const int touched = _edit_chunks(Vector2i(brush.min_voxel.x, brush.min_voxel.z), Vector2i(brush.max_voxel.x, brush.max_voxel.z), required_floor,
        [&](VividVoxelEdits &r_edits, const VividEditBounds &p_region) {
            if (p_shape == BRUSH_BOX) return r_edits.carve_box(p_center, p_extents, p_basis, p_region, world_time, p_blow.cause);
            if (p_shape == BRUSH_WEDGE) return r_edits.carve_wedge(p_center, p_extents, p_basis, p_region, world_time, p_blow.cause);
            if (p_shape == BRUSH_BLADE) return r_edits.part(p_center, Vector2(p_extents.x, p_extents.z), p_basis, p_region, world_time, p_blow.cause);
            return r_edits.carve_sphere(p_center, p_extents.x, p_region, world_time, p_blow.cause);
        }, p_shape != BRUSH_BLADE);

    if (p_shape != BRUSH_WEDGE) debris.strike(p_shape, p_center, p_extents, p_basis, world_time, p_blow); // pieces already broken off
    if (touched > 0) {
        debris.request_check(Vector2i(brush.min_voxel.x, brush.min_voxel.z), Vector2i(brush.max_voxel.x, brush.max_voxel.z), p_blow);
    }
    VIVID_LOG_HOT("[DEFORM] brush shape=", p_shape, " at ", p_center, " touched ", touched, " chunk(s)");
}

void VividTerrainManager::deform_sphere(const Vector3 &p_world_center, float p_radius) {
    if (p_radius <= 0.0f) return;
    VividBlow blow;
    blow.at = p_world_center;
    blow.burst = 9000.0f * p_radius * p_radius * p_radius; // 3 m/s to ten tonnes at r = 1.5
    blow.reach = 1.2f * p_radius;
    _apply_brush(BRUSH_SPHERE, p_world_center, Vector3(p_radius, p_radius, p_radius), Basis(), blow);
}

void VividTerrainManager::remove_runs_from(const Vector2i &p_chunk, const std::vector<VividVoxelEdits::Run> &p_runs, float p_floor) {
    const Vector2i corner = p_chunk * chunk_size;
    uint32_t last = 0;
    for (const VividVoxelEdits::Run &r : p_runs) if (r.cause != last) _note_blow(last = r.cause, corner, corner + Vector2i(chunk_size - 1, chunk_size - 1));
    _edit_chunk(p_chunk, p_floor, [&](VividVoxelEdits &r_edits, const VividEditBounds &p_region) { return r_edits.remove_runs(p_runs, world_time, p_region); });
}

void VividTerrainManager::heap_up(const Vector3 &p_centre, const Vector2 &p_half, float p_top) {
    std::vector<VividVoxelEdits::Layer> layers;
    for (int z = (int)std::floor(p_centre.z - p_half.y); z <= (int)std::ceil(p_centre.z + p_half.y); z++)
        for (int x = (int)std::floor(p_centre.x - p_half.x); x <= (int)std::ceil(p_centre.x + p_half.x); x++) {
            const float ground = ground_height((float)x, (float)z);
            if (ground < p_top - 0.1f) layers.push_back({ x, z, ground - 1.0f, p_top, true });
        }
    add_terrain_layers(layers);
}

void VividTerrainManager::add_terrain_layers(std::vector<VividVoxelEdits::Layer> p_layers) {
    if (p_layers.empty()) return;
    Vector2i lo(INT_MAX, INT_MAX), hi(INT_MIN, INT_MIN);
    float lo_y = 1e9f;
    uint32_t own = 0;
    std::map<uint32_t, std::pair<Vector2i, Vector2i>> whose;
    for (VividVoxelEdits::Layer &l : p_layers) {
        if (l.cause == 0) l.cause = own ? own : own = blows.begin(world_time);
        const auto at = whose.try_emplace(l.cause, Vector2i(l.x, l.z), Vector2i(l.x, l.z)).first;
        at->second.first = at->second.first.min(Vector2i(l.x, l.z));
        at->second.second = at->second.second.max(Vector2i(l.x, l.z));
        lo = lo.min(Vector2i(l.x, l.z));
        hi = hi.max(Vector2i(l.x, l.z));
        if (!l.solid) lo_y = MIN(lo_y, std::floor(l.y0) - 1.0f);
    }
    for (const auto &w : whose) _note_blow(w.first, w.second.first, w.second.second);
    _edit_chunks(lo, hi, lo_y, [&](VividVoxelEdits &r_edits, const VividEditBounds &p_region) { return r_edits.add_layers(p_layers, world_time, p_region); });
}

int VividTerrainManager::count_seam_faults() const {
    int faults = 0;
    const int halo = 2; // what the finest grid reads past its border
    std::vector<std::pair<int, int>> a, b;
    for (const KeyValue<Vector2i, VividTerrainChunk *> &pair : active_chunks) {
        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(0, 1) }) {
            const std::shared_ptr<VividVoxelEdits> mine = persistence.loaded_edits_of(seed, pair.key), other = persistence.loaded_edits_of(seed, pair.key + step);
            if (!mine && !other) continue;
            int here = 0;
            Vector2i first;
            for (int along = 0; along <= chunk_size; along++) {
                for (int across = -halo; across <= halo; across++) {
                    const Vector2i at = pair.key * chunk_size + (step.x ? Vector2i(chunk_size + across, along) : Vector2i(along, chunk_size + across));
                    const int top = (int)std::floor(biome_data->calculate_height((float)at.x, (float)at.y));
                    a.assign(1, { -100000, top });
                    b = a;
                    if (mine) mine->cut_column(at.x, at.y, a);
                    if (other) other->cut_column(at.x, at.y, b);
                    if (a == b) continue;
                    if (here++ == 0) first = at;
                }
            }
            if (here > 0) VIVID_LOG("[SEAM] ", pair.key, " and ", pair.key + step, ": ", here, " column(s) differ, first ", first);
            faults += here;
        }
    }
    return faults;
}

float VividTerrainManager::ground_height(float p_x, float p_z) const {
    if (biome_data.is_null()) return 0.0f;
    const float h = biome_data->calculate_height(p_x, p_z);
    const std::shared_ptr<VividVoxelEdits> edits = persistence.loaded_edits_of(seed, world_to_chunk_coords(p_x, p_z));
    return edits ? edits->carve_height(p_x, p_z, h) : h;
}

bool VividTerrainManager::solid_at(const Vector3 &p_at) const {
    if (biome_data.is_null()) return false;
    const int x = (int)std::lround(p_at.x), y = (int)std::lround(p_at.y), z = (int)std::lround(p_at.z);
    const float h = biome_data->calculate_height((float)x, (float)z);
    float d = 0.0f;
    biome_data->fill_density_column(h, (float)x, (float)z, (float)y, 1.0f, 1, 1, &d);
    const std::shared_ptr<VividVoxelEdits> edits = persistence.loaded_edits_of(seed, world_to_chunk_coords(p_at.x, p_at.z));
    if (!edits) return d >= 0.0f;
    std::vector<std::pair<int, int>> run;
    if (d >= 0.0f) run.push_back({ y, y });
    edits->cut_column(x, z, run); // may put ground back
    return std::any_of(run.begin(), run.end(), [y](const auto &r) { return r.first <= y && y <= r.second; });
}

float VividTerrainManager::lift_out(const Vector3 &p_middle) const {
    const float x = std::floor(p_middle.x), z = std::floor(p_middle.z);
    const auto inside = [&](float y) { // all round: beside a wall one of the four is air
        for (int k = 0; k < 4; k++) if (!solid_at(Vector3(x + (float)(k & 1), y, z + (float)(k >> 1)))) return false;
        return true;
    };
    if (!inside(p_middle.y)) return 0.0f;
    float up = 1.0f;
    while (up < 200.0f && inside(p_middle.y + up)) up += 1.0f;
    return up + 0.5f;
}

bool VividTerrainManager::aim_ground(const Vector3 &p_from, const Vector3 &p_dir, float p_reach, Vector3 &r_point) const {
    float before = 0.0f;
    for (float t = 0.0f; t < p_reach; t += MAX(0.5f, t * 0.01f)) {
        const Vector3 p = p_from + p_dir * t;
        if (p.y > ground_height(p.x, p.z)) { before = t; continue; }
        float lo = before, hi = t;
        for (int i = 0; i < 8; i++) {
            const float mid = 0.5f * (lo + hi);
            const Vector3 q = p_from + p_dir * mid;
            (q.y > ground_height(q.x, q.z) ? lo : hi) = mid;
        }
        r_point = p_from + p_dir * hi;
        return t > 0.0f;
    }
    return false;
}

VividGroundSpec VividTerrainManager::ground_spec(int p_kind) const {
    VividGroundSpec s;
    if (p_kind < 0 || p_kind >= ground_materials.size()) return s;
    const Ref<VividGroundMaterial> m = ground_materials[p_kind];
    if (m.is_null()) return s;
    s.density = m->get_density();
    s.repose = m->get_repose_angle();
    s.friction = m->get_friction();
    s.bounce = m->get_bounce();
    s.gravity_scale = m->get_gravity_scale();
    s.softness = m->get_softness();
    s.merges = m->get_merges();
    s.shard_size = m->get_shard_size();
    s.strength = m->get_strength();
    return s;
}

Ref<VividGroundMaterial> VividTerrainManager::get_ground_material_at(const Vector3 &p_position) const {
    if (biome_data.is_null()) return Ref<VividGroundMaterial>();
    const int kind = biome_data->ground_kind_at(p_position.x, p_position.z,
                                                biome_data->calculate_height(p_position.x, p_position.z) - p_position.y);
    return kind < ground_materials.size() ? Ref<VividGroundMaterial>(ground_materials[kind]) : Ref<VividGroundMaterial>();
}

void VividTerrainManager::deform_box(const Vector3 &p_world_center, const Vector3 &p_half_extents,
                                     const Basis &p_basis) {
    if (p_half_extents.x <= 0.0f || p_half_extents.y <= 0.0f || p_half_extents.z <= 0.0f) return;
    _apply_brush(BRUSH_BOX, p_world_center, p_half_extents, p_basis);
}

void VividTerrainManager::deform_blade(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis, const Vector3 &p_momentum) {
    if (p_half.x <= 0.0f || p_half.y <= 0.0f) return;
    VividBlow blow;
    blow.at = p_center;
    blow.momentum = p_momentum;
    blow.half = p_half;
    blow.basis = p_basis.orthonormalized();
    _apply_brush(BRUSH_BLADE, p_center, Vector3(p_half.x, 0.0f, p_half.y), blow.basis, blow);
}

PackedFloat64Array VividTerrainManager::rewind_moments(const Vector3 &p_centre, float p_radius) {
    PackedFloat64Array out;
    for (const double t : rewind.moments(p_centre, p_radius)) out.push_back(t);
    return out;
}

Dictionary VividTerrainManager::past_stats() const {
    Dictionary d;
    const VividDebris::Past past = debris.past();
    d["blows"] = (int64_t)blows.size();
    d["pieces"] = past.lives;
    d["keys"] = past.keys;
    d["track_bytes"] = (int64_t)past.track_bytes;
    d["solid_bytes"] = (int64_t)past.solid_bytes; // of pieces that are no more
    return d;
}

void VividTerrainManager::part_ground(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis, uint32_t p_cause) {
    const VividEditBounds reach = VividVoxelEdits::blade_bounds(p_center, p_half, p_basis);
    if (!reach.valid) return;
    _note_blow(p_cause, Vector2i(reach.min_voxel.x, reach.min_voxel.z), Vector2i(reach.max_voxel.x, reach.max_voxel.z));
    _edit_chunks(Vector2i(reach.min_voxel.x, reach.min_voxel.z), Vector2i(reach.max_voxel.x, reach.max_voxel.z), (float)reach.min_voxel.y,
                 [&](VividVoxelEdits &r_edits, const VividEditBounds &p_region) { return r_edits.part(p_center, p_half, p_basis, p_region, world_time, p_cause); }, false);
}

void VividTerrainManager::queue_voxelize_chunk(const Vector2i &coords, bool p_force) {
    jobs.queue_voxelize(coords, p_force);
}

void VividTerrainManager::queue_lod_upgrade(const Vector2i &coords) {
    jobs.queue_lod_upgrade(coords);
}

void VividTerrainManager::wait_for_workers(uint32_t p_timeout_ms) {
    jobs.wait_for_workers(p_timeout_ms, true);
}

void VividTerrainManager::process_pending_sparse_free() {
    jobs.process_pending_sparse_free();
}

void VividTerrainManager::report_remesh_applied(const Vector2i &p_coords, int p_tri_count,
                                                int p_render_mode) {
    if (!deform_pending_usec.has(p_coords)) return;

    const uint64_t dt = Time::get_singleton()->get_ticks_usec() - deform_pending_usec[p_coords];
    VIVID_LOG_HOT("[DEFORM-PERF] chunk ", p_coords, " remesh latency ", (double)dt / 1000.0,
                  " ms (queue + worker, off main thread) tris=", p_tri_count);

    // Keep the entry alive for FULL_VOXEL chunks: their collider is rebuilt a frame later via
    // call_deferred, and report_collision_rebuild() consumes the entry then. Erasing here is
    // what made the collision timing never fire at all. Anything else has no collider to
    // rebuild, so the entry would leak.
    if (p_render_mode != (int)FULL_VOXEL) {
        VIVID_LOG_HOT("[DEFORM-PERF] chunk ", p_coords, " has no voxel collider (render mode ",
                      p_render_mode, " != FULL_VOXEL) — nothing to rebuild, nothing to time");
        deform_pending_usec.erase(p_coords);
    }
}

void VividTerrainManager::report_collision_rebuild(const Vector2i &p_coords, uint64_t p_bvh_usec,
                                                   int p_face_count) {
    // Only interesting for chunks a brush just touched; streaming remeshes rebuild collision
    // constantly and would drown the log.
    if (!deform_pending_usec.has(p_coords)) return;
    VIVID_LOG_HOT("[DEFORM-PERF] chunk ", p_coords,
              " collider shapes ", (double)p_bvh_usec / 1000.0, " ms main thread (spread over",
              " frames by COL-QUEUE) for ", p_face_count, " faces");
    deform_pending_usec.erase(p_coords);
}


// ========================================================================
// DEFERRED JOBS (persistence facade)
// ========================================================================

void VividTerrainManager::enqueue_save_job(const Vector2i &coords, const PackedFloat32Array &data) {
    persistence.enqueue_save_job(seed, coords, data);
}

void VividTerrainManager::enqueue_cleanup_job(const Vector2i &coords) {
    persistence.enqueue_cleanup_job(coords);
}

void VividTerrainManager::process_deferred_jobs() {
    persistence.process_deferred_jobs();
}

// ========================================================================
// PERSISTENCE FACADE (backward compat)
// ========================================================================









// ========================================================================
// VOXELIZATION QUEUE PROCESSING
// ========================================================================


// SHUTDOWN BARRIER. Without it, quitting while meshing tasks are running tears the chunks,
// their sparse layers and the result queues out from under those tasks — the signal 11 on
// exit. The claim-gate cannot cover this: it is released on the main thread by the result
// handlers, and at shutdown no further frames run, so nothing ever releases it.
//
// Bounded: a stuck counter must not hang the process on quit. In-flight meshing is tens of
// milliseconds, so the deadline is never reached in practice.
void VividTerrainManager::persist_all_voxel_edits() {
    persistence.save_all_edits(seed);
}

void VividTerrainManager::begin_shutdown() {
    bool expected = false;
    if (!shutting_down.compare_exchange_strong(expected, true)) return; // already done

    VIVID_LOG("[SHUTDOWN] Draining terrain workers before teardown...");

    set_process(false);
    if (update_timer) update_timer->stop();

    // Stop producing work.
    jobs.clear_queues();
    collision_mgr.clear_voxel_colliders();
    fissures.clear();
    rewind.clear();
    debris.clear();
    generator.pregen_queue.clear();

    // Tell whatever is running to bail at its next check.
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (VividTerrainChunk *chunk = pair.value) {
            chunk->abort_generation.store(true);
            if (chunk->sparse_voxel_chunk) chunk->sparse_voxel_chunk->request_abort();
        }
    }

    wait_for_workers();
    VIVID_LOG("[SHUTDOWN] Workers drained; safe to tear down.");

    // ---- 4. Release every outstanding claim. -------------------------------------------
    // A claim (worker_task_count) is taken at dispatch and released by the MAIN thread in
    // process_*_results. set_process(false) above means those handlers will never run again, so
    // any result still sitting in a queue would leave its chunk permanently claimed — and a
    // claimed chunk takes the deferred-free path in cleanup_resources(), pushing an entry into
    // pending_sparse_free that nothing will ever drain.
    const int released = jobs.release_pending_claims();

    // ---- 5. Mutually disconnect the manager and every chunk. ---------------------------
    // THIS is what was missing, and it is why the barrier alone never stopped the crash.
    // active_chunks is a map of RAW pointers that is never pruned when a chunk leaves the tree.
    // At shutdown the scene tree gives all 81 chunks EXIT_TREE, destroys them, and only then
    // runs ~VividTerrainManager — which used to iterate active_chunks and dereference every one
    // of those freed pointers. The worker barrier is irrelevant to that: the log shows workers
    // drained cleanly and the crash landing afterwards, past the last cleanup_resources().
    //
    // After this loop neither side holds a usable pointer to the other, so no destruction order
    // can dangle: chunks see terrain_manager == nullptr and skip every call back into it, and
    // the manager holds no chunk pointers at all.
    // EDIT-PERSIST: last moment the chunks can still reach the manager. On a window close this
    // runs before any chunk leaves the tree, so their own EXIT_TREE save would find no manager.
    persist_all_voxel_edits();
    _save_world_clock();
    if (save_system) save_system->finish_writes();

    int detached = 0;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (VividTerrainChunk *chunk = pair.value) {
            if (chunk->sparse_voxel_chunk) chunk->sparse_voxel_chunk->set_terrain_manager(nullptr);
            chunk->set_terrain_manager(nullptr);
            detached++;
        }
    }
    active_chunks.clear();
    streamer.detach_pool_from_manager(); // pooled chunks are out of the tree but still alive

    VIVID_LOG("[SHUTDOWN] Released ", released, " claim(s), detached ", detached,
              " chunk(s); manager and chunks are now disconnected.");
}



// ========================================================================
// VOXELIZATION RESULTS (main thread)
// ========================================================================


// ========================================================================
// LOD UPGRADE QUEUE + WORKER + RESULTS
// ========================================================================





// ========================================================================
// P0-LIFE-2: Deferred sparse_voxel_chunk free — drain pending list each frame
// ========================================================================


// ========================================================================
// BIND_METHODS
// ========================================================================

void VividTerrainManager::_bind_methods() {
    // FISSURE: a stretch of a crack has opened. For what the blow leaves in it: sparks, lava, wind.
    ADD_SIGNAL(MethodInfo("fissure_opened", PropertyInfo(Variant::VECTOR3, "at"), PropertyInfo(Variant::VECTOR3, "along"),
                          PropertyInfo(Variant::VECTOR3, "normal"), PropertyInfo(Variant::FLOAT, "width"), PropertyInfo(Variant::FLOAT, "depth")));
    ClassDB::bind_method(D_METHOD("pregenerate_world", "center_position"), &VividTerrainManager::pregenerate_world);
    ClassDB::bind_method(D_METHOD("spawn_all_cached_chunks"), &VividTerrainManager::spawn_all_cached_chunks);
    ClassDB::bind_method(D_METHOD("_spawn_batch"), &VividTerrainManager::_spawn_batch);

    ClassDB::bind_method(D_METHOD("_clear_all_chunks"), &VividTerrainManager::_clear_all_chunks);
    ClassDB::bind_method(D_METHOD("_reset_terrain_for_new_seed", "new_seed"), &VividTerrainManager::_reset_terrain_for_new_seed);

    ADD_GROUP("World", "");
    ClassDB::bind_method(D_METHOD("set_biome_data", "p_data"), &VividTerrainManager::set_biome_data);
    ClassDB::bind_method(D_METHOD("get_biome_data"), &VividTerrainManager::get_biome_data);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "biome_data", PROPERTY_HINT_RESOURCE_TYPE, "VividBiomeData"), "set_biome_data", "get_biome_data");

    ADD_GROUP("Streaming", "");
    ClassDB::bind_method(D_METHOD("set_render_distance", "distance"), &VividTerrainManager::set_render_distance);
    ClassDB::bind_method(D_METHOD("get_render_distance"), &VividTerrainManager::get_render_distance);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "render_distance", PROPERTY_HINT_RANGE, "1,20,1"), "set_render_distance", "get_render_distance");

    ClassDB::bind_method(D_METHOD("set_chunk_size", "size"), &VividTerrainManager::set_chunk_size);
    ClassDB::bind_method(D_METHOD("get_chunk_size"), &VividTerrainManager::get_chunk_size);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "chunk_size", PROPERTY_HINT_RANGE, "16,256,16"), "set_chunk_size", "get_chunk_size");

    ClassDB::bind_method(D_METHOD("get_voxel_grid_resolution"), &VividTerrainManager::get_voxel_grid_resolution);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "voxel_grid_resolution", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_READ_ONLY), "", "get_voxel_grid_resolution");

    ClassDB::bind_method(D_METHOD("set_use_voxel_mode", "enabled"), &VividTerrainManager::set_use_voxel_mode);
    ClassDB::bind_method(D_METHOD("get_use_voxel_mode"), &VividTerrainManager::get_use_voxel_mode);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "use_voxel_mode"), "set_use_voxel_mode", "get_use_voxel_mode");

    ClassDB::bind_method(D_METHOD("set_terrain_material", "p_material"), &VividTerrainManager::set_terrain_material);
    ClassDB::bind_method(D_METHOD("get_terrain_material"), &VividTerrainManager::get_terrain_material);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "terrain_material", PROPERTY_HINT_RESOURCE_TYPE, "Material"), "set_terrain_material", "get_terrain_material");

    ClassDB::bind_method(D_METHOD("get_world_time"), &VividTerrainManager::get_world_time);
    ClassDB::bind_method(D_METHOD("set_time_scale", "p_scale"), &VividTerrainManager::set_time_scale);
    ClassDB::bind_method(D_METHOD("get_time_scale"), &VividTerrainManager::get_time_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "time_scale", PROPERTY_HINT_RANGE, "0,4,0.01"), "set_time_scale", "get_time_scale");
    ClassDB::bind_method(D_METHOD("set_seed", "p_seed"), &VividTerrainManager::set_seed);
    ClassDB::bind_method(D_METHOD("get_seed"), &VividTerrainManager::get_seed);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "seed", PROPERTY_HINT_RANGE, "0,999999,1"), "set_seed", "get_seed");

    ClassDB::bind_method(D_METHOD("set_player_node_path", "p_path"), &VividTerrainManager::set_player_node_path);
    ClassDB::bind_method(D_METHOD("get_player_node_path"), &VividTerrainManager::get_player_node_path);
    ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "player_node_path"), "set_player_node_path", "get_player_node_path");

    ClassDB::bind_method(D_METHOD("set_collision_radius_chunks", "val"), &VividTerrainManager::set_collision_radius_chunks);
    ClassDB::bind_method(D_METHOD("get_collision_radius_chunks"), &VividTerrainManager::get_collision_radius_chunks);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_radius_chunks", PROPERTY_HINT_RANGE, "2,12,1"), "set_collision_radius_chunks", "get_collision_radius_chunks");

    ClassDB::bind_method(D_METHOD("set_hysteresis_chunks", "val"), &VividTerrainManager::set_hysteresis_chunks);
    ClassDB::bind_method(D_METHOD("get_hysteresis_chunks"), &VividTerrainManager::get_hysteresis_chunks);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "hysteresis_chunks", PROPERTY_HINT_RANGE, "3,15,1"), "set_hysteresis_chunks", "get_hysteresis_chunks");

    ADD_GROUP("LOD", "");
    ClassDB::bind_method(D_METHOD("set_lod_levels", "levels"), &VividTerrainManager::set_lod_levels);
    ClassDB::bind_method(D_METHOD("get_lod_levels"), &VividTerrainManager::get_lod_levels);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "lod_levels", PROPERTY_HINT_RANGE, "1,4,1"), "set_lod_levels", "get_lod_levels");

    ClassDB::bind_method(D_METHOD("set_lod_threshold", "threshold"), &VividTerrainManager::set_lod_threshold);
    ClassDB::bind_method(D_METHOD("get_lod_threshold"), &VividTerrainManager::get_lod_threshold);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lod_threshold", PROPERTY_HINT_RANGE, "0.1,1.0,0.1"), "set_lod_threshold", "get_lod_threshold");

    // New toggle properties
    ADD_GROUP("Voxel", "");
    ClassDB::bind_method(D_METHOD("set_enable_voxelization", "enabled"), &VividTerrainManager::set_enable_voxelization);
    ClassDB::bind_method(D_METHOD("get_enable_voxelization"), &VividTerrainManager::get_enable_voxelization);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enable_voxelization"), "set_enable_voxelization", "get_enable_voxelization");

    ADD_SUBGROUP("Collision", "");
    ClassDB::bind_method(D_METHOD("set_generate_heightmap_collisions", "enabled"), &VividTerrainManager::set_generate_heightmap_collisions);
    ClassDB::bind_method(D_METHOD("get_generate_heightmap_collisions"), &VividTerrainManager::get_generate_heightmap_collisions);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "generate_heightmap_collisions"), "set_generate_heightmap_collisions", "get_generate_heightmap_collisions");

    // Hybrid distance controls (in chunk units) — tune LOD / render-mode reach live in the editor.
    ADD_SUBGROUP("Distances", "");
    ClassDB::bind_method(D_METHOD("set_full_voxel_distance", "v"), &VividTerrainManager::set_full_voxel_distance);
    ClassDB::bind_method(D_METHOD("get_full_voxel_distance"), &VividTerrainManager::get_full_voxel_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "full_voxel_distance", PROPERTY_HINT_RANGE, "0.5,12.0,0.1"), "set_full_voxel_distance", "get_full_voxel_distance");

    ClassDB::bind_method(D_METHOD("set_depth_aware_distance", "v"), &VividTerrainManager::set_depth_aware_distance);
    ClassDB::bind_method(D_METHOD("get_depth_aware_distance"), &VividTerrainManager::get_depth_aware_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "depth_aware_distance", PROPERTY_HINT_RANGE, "1.0,32.0,0.1"), "set_depth_aware_distance", "get_depth_aware_distance");

    ClassDB::bind_method(D_METHOD("set_voxel_lod_distance", "v"), &VividTerrainManager::set_voxel_lod_distance);
    ClassDB::bind_method(D_METHOD("get_voxel_lod_distance"), &VividTerrainManager::get_voxel_lod_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "voxel_lod_distance", PROPERTY_HINT_RANGE, "0.25,8.0,0.05"), "set_voxel_lod_distance", "get_voxel_lod_distance");

    ADD_SUBGROUP("Meshing", "");
    ClassDB::bind_method(D_METHOD("solid_at", "position"), &VividTerrainManager::solid_at);
    ClassDB::bind_method(D_METHOD("count_seam_faults"), &VividTerrainManager::count_seam_faults);
    ClassDB::bind_method(D_METHOD("deform_blade", "center", "half", "basis", "momentum"), &VividTerrainManager::deform_blade, DEFVAL(Vector3()));
    ClassDB::bind_method(D_METHOD("deform_sphere", "world_center", "radius"), &VividTerrainManager::deform_sphere);
    ClassDB::bind_method(D_METHOD("rewind_to", "centre", "radius", "world_time"), &VividTerrainManager::rewind_to);
    ClassDB::bind_method(D_METHOD("rewind_moments", "centre", "radius"), &VividTerrainManager::rewind_moments);
    ClassDB::bind_method(D_METHOD("is_rewinding"), &VividTerrainManager::is_rewinding);
    ClassDB::bind_method(D_METHOD("past_stats"), &VividTerrainManager::past_stats);
    ClassDB::bind_method(D_METHOD("heap_up", "centre", "half", "top"), &VividTerrainManager::heap_up);
    ClassDB::bind_method(D_METHOD("deform_box", "world_center", "half_extents", "basis"), &VividTerrainManager::deform_box, DEFVAL(Basis()));
    ClassDB::bind_method(D_METHOD("ground_height", "x", "z"), &VividTerrainManager::ground_height);
    ClassDB::bind_method(D_METHOD("get_debris_count"), &VividTerrainManager::get_debris_count);
    ClassDB::bind_method(D_METHOD("get_ground_material_at", "position"), &VividTerrainManager::get_ground_material_at);
    ClassDB::bind_method(D_METHOD("set_ground_materials", "materials"), &VividTerrainManager::set_ground_materials);
    ClassDB::bind_method(D_METHOD("get_ground_materials"), &VividTerrainManager::get_ground_materials);
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "ground_materials", PROPERTY_HINT_ARRAY_TYPE, "VividGroundMaterial"), "set_ground_materials", "get_ground_materials");

    ClassDB::bind_method(D_METHOD("set_voxel_mesh_algorithm", "v"), &VividTerrainManager::set_voxel_mesh_algorithm);
    ClassDB::bind_method(D_METHOD("get_voxel_mesh_algorithm"), &VividTerrainManager::get_voxel_mesh_algorithm);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "voxel_mesh_algorithm", PROPERTY_HINT_ENUM, "Marching Cubes,Surface Nets"), "set_voxel_mesh_algorithm", "get_voxel_mesh_algorithm");

    ClassDB::bind_method(D_METHOD("set_verbose_logging", "enabled"), &VividTerrainManager::set_verbose_logging);
    ClassDB::bind_method(D_METHOD("get_verbose_logging"), &VividTerrainManager::get_verbose_logging);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "verbose_logging"), "set_verbose_logging", "get_verbose_logging");

    ClassDB::bind_method(D_METHOD("set_surface_nets_sharpness", "v"), &VividTerrainManager::set_surface_nets_sharpness);
    ClassDB::bind_method(D_METHOD("get_surface_nets_sharpness"), &VividTerrainManager::get_surface_nets_sharpness);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "surface_nets_sharpness", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_surface_nets_sharpness", "get_surface_nets_sharpness");

    ClassDB::bind_method(D_METHOD("_on_update_timer_timeout"), &VividTerrainManager::_on_update_timer_timeout);
    ClassDB::bind_method(D_METHOD("_on_biome_data_changed"), &VividTerrainManager::_on_biome_data_changed);
    ClassDB::bind_method(D_METHOD("_do_deferred_update"), &VividTerrainManager::_do_deferred_update);
    ClassDB::bind_method(D_METHOD("start_generation"), &VividTerrainManager::start_generation);
    ClassDB::bind_method(D_METHOD("_on_noise_changed"), &VividTerrainManager::_on_noise_changed);
    ClassDB::bind_method(D_METHOD("_connect_biome_signals"), &VividTerrainManager::_connect_biome_signals);
    ClassDB::bind_method(D_METHOD("get_player_position"), &VividTerrainManager::get_player_position);
    ClassDB::bind_method(D_METHOD("force_editor_refresh"), &VividTerrainManager::force_editor_refresh);
    ClassDB::bind_method(D_METHOD("update_streaming", "current_chunk"), &VividTerrainManager::update_streaming);
    ClassDB::bind_method(D_METHOD("generate_chunk_data", "coords"), &VividTerrainManager::generate_chunk_data);
    ClassDB::bind_method(D_METHOD("reconfigure_all_chunks"), &VividTerrainManager::reconfigure_all_chunks);

    ClassDB::bind_method(D_METHOD("queue_voxelize_chunk", "coords"), &VividTerrainManager::queue_voxelize_chunk);
}