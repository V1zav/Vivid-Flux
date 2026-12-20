#include "vivid_chunk_streamer.h"
#include "vivid_terrain_chunk.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>

using namespace godot;

VividChunkStreamer::VividChunkStreamer() {}

void VividChunkStreamer::init(VividTerrainManager *p_manager) {
    manager = p_manager;
}

// PROFESSIONAL NOTE (P0 fix): Single source of truth for active chunks is
// VividTerrainManager::manager->active_chunks. A second HashMap on the streamer caused
// process_voxelization_queue / collision_mgr / regenerate to see an empty map
// while spawn/despawn wrote only to the streamer's private copy — voxels never
// dispatched (ENQUEUED yes, Dispatching never).
HashMap<Vector2i, VividTerrainChunk*>& VividChunkStreamer::get_active_chunks() {
    return manager->active_chunks;
}

const HashMap<Vector2i, VividTerrainChunk*>& VividChunkStreamer::get_active_chunks() const {
    return manager->active_chunks;
}

int VividChunkStreamer::get_active_count() const {
    return manager ? manager->active_chunks.size() : 0;
}

VividTerrainChunk* VividChunkStreamer::get_unused_chunk() {
    if (unused_chunks.is_empty()) return nullptr;
    VividTerrainChunk *chunk = unused_chunks.front()->get();
    unused_chunks.pop_front();
    return chunk;
}

void VividChunkStreamer::return_chunk_to_pool(VividTerrainChunk *chunk) {
    if (chunk) {
        chunk->abort_generation.store(true);
        chunk->is_generating.store(false);
        chunk->remove_collision();
        chunk->generation_state.store(VividTerrainChunk::PENDING);

        // P0: Clean up voxel collision on sparse voxel child to prevent
        // stale collision persisting across pool recycling (ghost chunks).
        if (chunk->sparse_voxel_chunk && chunk->sparse_voxel_chunk->is_inside_tree()) {
            chunk->sparse_voxel_chunk->_cleanup_voxel_collision();
        }

        // P0: Clear voxelization dedup flags so respawned chunk can be re-queued.
        manager->jobs.forget_chunk(chunk->get_chunk_coords()); // dedup flags belong to the job system

        chunk->hide();

        if (unused_chunks.size() >= MAX_UNUSED_CHUNKS) {
            VividTerrainChunk *oldest = unused_chunks.front()->get();
            unused_chunks.pop_front();
            if (oldest) {
                // Clean up oldest's voxel collision before freeing
                if (oldest->sparse_voxel_chunk && oldest->sparse_voxel_chunk->is_inside_tree()) {
                    oldest->sparse_voxel_chunk->_cleanup_voxel_collision();
                }
                oldest->queue_free();
            }
        }

        unused_chunks.push_back(chunk);
    }
}

bool VividChunkStreamer::is_chunk_visible(int chunk_x, int chunk_z,
                                           int player_chunk_x, int player_chunk_z,
                                           bool is_editor_mode, int hysteresis_chunks,
                                           int render_distance) {
    int dx = abs(chunk_x - player_chunk_x);
    int dz = abs(chunk_z - player_chunk_z);
    int despawn_radius = is_editor_mode ? (hysteresis_chunks + 2) : (render_distance + 1);
    return (dx <= despawn_radius && dz <= despawn_radius);
}

void VividChunkStreamer::update_chunks(
    const Vector3 &player_position,
    bool is_editor_mode,
    int render_distance,
    int hysteresis_chunks,
    int chunk_size)
{
    if (!manager) return;

    Vector2i player_chunk = manager->world_to_chunk_coords(player_position.x, player_position.z);
    int chunks_created_this_frame = 0;
    const int MAX_SPAWN_PER_FRAME = 5;
    int effective_radius = is_editor_mode ? hysteresis_chunks : render_distance;

    for (int z = -effective_radius; z <= effective_radius; z++) {
        for (int x = -effective_radius; x <= effective_radius; x++) {
            Vector2i coords(player_chunk.x + x, player_chunk.y + z);
            if (!manager->active_chunks.has(coords)) {
                if (chunks_created_this_frame < MAX_SPAWN_PER_FRAME) {
                    spawn_chunk(coords.x, coords.y, player_position,
                                chunk_size, manager->get_seed(),
                                is_editor_mode, manager->get_use_voxel_mode() ? 1 : 0);
                    chunks_created_this_frame++;
                }
            } else {
                VividTerrainChunk *chunk = manager->active_chunks[coords];
                if (chunk) {
                    float chunk_min_x = coords.x * chunk_size;
                    float chunk_min_z = coords.y * chunk_size;
                    float chunk_max_x = chunk_min_x + chunk_size;
                    float chunk_max_z = chunk_min_z + chunk_size;
                    float closest_x = player_position.x < chunk_min_x ? chunk_min_x : (player_position.x > chunk_max_x ? chunk_max_x : player_position.x);
                    float closest_z = player_position.z < chunk_min_z ? chunk_min_z : (player_position.z > chunk_max_z ? chunk_max_z : player_position.z);
                    float distance = player_position.distance_to(Vector3(closest_x, player_position.y, closest_z));
                    int current_lod = manager->calculate_lod_level(distance);
                    if (chunk->get_lod_level() != current_lod) {
                        int old_lod = chunk->get_lod_level();
                        chunk->set_lod_level(current_lod);
                        VIVID_LOG_HOT("[LOD] Chunk ", coords, " ", old_lod, " -> ", current_lod, " dist=", distance);
                        if (!chunk->is_generating.load()) {
                            chunk->is_generating.store(true);
                            manager->generation_queue.push_back(chunk);
                        }
                    }
                }
            }
        }
    }

    List<Vector2i> chunks_to_remove;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
        if (!is_chunk_visible(pair.key.x, pair.key.y, player_chunk.x, player_chunk.y,
                              is_editor_mode, hysteresis_chunks, render_distance)) {
            chunks_to_remove.push_back(pair.key);
        }
    }
    for (const Vector2i &coords : chunks_to_remove) {
        despawn_chunk(coords.x, coords.y, chunk_size);
    }
}

void VividChunkStreamer::update_streaming(
    const Vector2i &current_chunk,
    bool is_editor_mode,
    int render_distance,
    int hysteresis_chunks,
    int chunk_size,
    int seed,
    int voxel_mode,
    int collision_radius_chunks)
{
    if (!manager) return;

    // PROFESSIONAL NOTE: update_streaming handles heightmap streaming, eviction, and voxelization dispatch.
    // enable_voxelization now ONLY gates the voxel pipeline (Step 4 and spawn_chunk voxelization),
    // NOT the heightmap streaming itself.

    int radius = is_editor_mode ? hysteresis_chunks : render_distance;

    // SLOW-STREAM diagnostic: per-step wall time, logged only when the whole pass is slow.
    const uint64_t t_begin = vivid_prof::now_usec();

    // Step 1: IDENTIFY required coords
    HashMap<Vector2i, bool> required_coords;
    for (int dz = -radius; dz <= radius; dz++) {
        for (int dx = -radius; dx <= radius; dx++) {
            required_coords[Vector2i(current_chunk.x + dx, current_chunk.y + dz)] = true;
        }
    }

    // Step 2: EVICTION
    List<Vector2i> chunks_to_evict;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
        if (!required_coords.has(pair.key)) {
            chunks_to_evict.push_back(pair.key);
        }
    }

    // No save here. A heightmap is immutable once produced (terrain edits live in the sparse
    // layer's VividVoxelEdits), and every heightmap_cache entry is either read from disk or was
    // queued for saving when it was generated (_pregen_store_chunk). Eviction used to re-write
    // the file of every chunk leaving range: synchronous main-thread I/O, up to 4 files a frame,
    // for bytes already on disk (the 3-5 ms "persist" spikes in [PERF]).
    for (const Vector2i &coords : chunks_to_evict) {
        // A brush timestamp for a chunk leaving range would be "measured" when it streams back
        // in, seconds later — a bogus DEFORM-PERF latency.
        manager->forget_deform(coords);
        if (manager->active_chunks.has(coords)) {
            VividTerrainChunk *chunk = manager->active_chunks[coords];
            if (chunk) {
                chunk->abort_generation.store(true);
                chunk->is_generating.store(false);
                chunk->remove_collision();
                chunk->generation_state.store(VividTerrainChunk::PENDING);
                if (chunk->is_inside_tree()) {
                    manager->remove_child(chunk);
                }
                return_chunk_to_pool(chunk);
            }
            manager->active_chunks.erase(coords);
        }
    }

    if (!chunks_to_evict.is_empty()) {
        VIVID_LOG_HOT("[STREAMING] Evicted ", chunks_to_evict.size(), " chunks");
    }

    const uint64_t t_evicted = vivid_prof::now_usec();

    // Step 3: ACQUISITION
    // spawn_chunk resolves the heightmap itself: memory cache first, then disk, then
    // generation. This loop used to read the file from disk BEFORE that, for every new chunk —
    // a redundant synchronous read (~0.4 ms each) even when the heightmap was already cached.
    int spawned = 0;

    // Loop-invariant: the player cannot move while this pass spawns chunks.
    Vector3 acquisition_player_pos = manager->get_player_position();

    for (int dz = -radius; dz <= radius; dz++) {
        for (int dx = -radius; dx <= radius; dx++) {
            Vector2i coords(current_chunk.x + dx, current_chunk.y + dz);
            if (manager->active_chunks.has(coords)) continue;

            spawn_chunk(coords.x, coords.y, acquisition_player_pos, chunk_size, seed,
                        is_editor_mode, voxel_mode);
            spawned++;
        }
    }

    VIVID_LOG_HOT("[STREAMING] Acquisition complete: ", spawned, " chunks");

    const uint64_t t_acquired = vivid_prof::now_usec();

    // Step 4: VOXELIZATION WITH HYBRID MODE
    // PROFESSIONAL NOTE: enable_voxelization now ONLY gates this step.
    // We use a larger prefetch radius (radius + 2) to ensure voxels are ready before the player arrives.
    if (voxel_mode && !is_editor_mode && manager->enable_voxelization) {
        int voxels_queued = 0;
        int voxel_prefetch_radius = radius + 4; // Start voxelization 4 chunks earlier
        for (int dz = -voxel_prefetch_radius; dz <= voxel_prefetch_radius; dz++) {
            for (int dx = -voxel_prefetch_radius; dx <= voxel_prefetch_radius; dx++) {
                Vector2i coords(current_chunk.x + dx, current_chunk.y + dz);
                if (manager->active_chunks.has(coords)) {
                    VoxelRenderMode mode = manager->_compute_render_mode_for_chunk(coords);
                    if (mode != HEIGHTMAP_ONLY) {
                        manager->queue_voxelize_chunk(coords);
                        voxels_queued++;
                    }
                }
            }
        }
        VIVID_LOG_HOT("[VOX-QUEUE] update_streaming queued ", voxels_queued, " chunks for voxelization (prefetch radius: ", voxel_prefetch_radius, ")");
    }

    const uint64_t t_voxq = vivid_prof::now_usec();

    // Step 5: DYNAMIC LOD REFRESH
    Vector3 player_pos = manager->get_player_position();
    if (player_pos != Vector3()) {
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
            VividTerrainChunk *chunk = pair.value;
            if (!chunk || !chunk->is_inside_tree()) continue;

            float chunk_min_x = pair.key.x * chunk_size;
            float chunk_min_z = pair.key.y * chunk_size;
            float closest_x = player_pos.x < chunk_min_x ? chunk_min_x : (player_pos.x > chunk_min_x + chunk_size ? chunk_min_x + chunk_size : player_pos.x);
            float closest_z = player_pos.z < chunk_min_z ? chunk_min_z : (player_pos.z > chunk_min_z + chunk_size ? chunk_min_z + chunk_size : player_pos.z);
            float distance = player_pos.distance_to(Vector3(closest_x, player_pos.y, closest_z));

            int new_lod = manager->calculate_lod_level(distance);
            int old_lod = chunk->get_lod_level();

            if (new_lod != old_lod) {
                chunk->set_lod_level(new_lod);
                VIVID_LOG_HOT("[LOD] Chunk ", pair.key, " ", old_lod, " -> ", new_lod, " dist=", distance);

                if (!chunk->is_generating.load()) {
                    chunk->is_generating.store(true);
                    manager->generation_queue.push_back(chunk);
                }
            }
        }
    }

    const uint64_t t_lod = vivid_prof::now_usec();

    // Step 6: IMMEDIATE COLLISION
    // PROFESSIONAL NOTE: Respect generate_heightmap_collisions flag.
    if (manager->generate_heightmap_collisions && player_pos != Vector3()) {
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
            VividTerrainChunk *chunk = pair.value;
            if (!chunk || !chunk->is_inside_tree()) continue;
            if (chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;
            manager->collision_mgr.setup_chunk_collision(chunk, chunk->get_lod_level());
        }
    }

    const uint64_t t_end = vivid_prof::now_usec();
    if (t_end - t_begin > 5000) {
        VIVID_LOG("[SLOW-STREAM] ", (t_end - t_begin) / 1000.0, " ms: evict ", chunks_to_evict.size(), " ",
                  (t_evicted - t_begin) / 1000.0, " | acquire ", spawned, " ", (t_acquired - t_evicted) / 1000.0,
                  " | voxq ", (t_voxq - t_acquired) / 1000.0,
                  " | lod ", (t_lod - t_voxq) / 1000.0, " | col ", (t_end - t_lod) / 1000.0);
    }

    // Step 7: GROUND DETECTION
    if (player_pos != Vector3()) {
        Vector2i player_chunk = manager->world_to_chunk_coords(player_pos.x, player_pos.z);
        if (manager->active_chunks.has(player_chunk)) {
            VividTerrainChunk *chunk = manager->active_chunks[player_chunk];
            // Either collision path counts. This only tested the heightmap StaticBody3D, so
            // with generate_heightmap_collisions off it fired on every chunk crossing even
            // though the player was standing on a perfectly good FULL_VOXEL collider — log
            // noise that hides real gaps.
            if (chunk && !chunk->has_collision_node() && !chunk->has_voxel_collision()) {
                VIVID_LOG("[WARNING] Player on unbaked chunk (", player_chunk.x, ", ", player_chunk.y, ")!");
            }
        }
    }
}

VividTerrainChunk* VividChunkStreamer::spawn_chunk(
    int x, int z, const Vector3 &player_pos,
    int chunk_size, int seed,
    bool is_editor_mode, int voxel_mode)
{
    if (!manager) return nullptr;

    VividTerrainChunk *chunk = get_unused_chunk();
    if (!chunk) chunk = memnew(VividTerrainChunk);
    chunk->set_chunk_size(chunk_size);
    chunk->set_biome_data(manager->biome_data);
    chunk->set_chunk_coords(Vector2i(x, z));
    chunk->set_terrain_manager(manager);

    float chunk_min_x = x * chunk_size;
    float chunk_min_z = z * chunk_size;
    float chunk_max_x = chunk_min_x + chunk_size;
    float chunk_max_z = chunk_min_z + chunk_size;
    float closest_x = player_pos.x < chunk_min_x ? chunk_min_x : (player_pos.x > chunk_max_x ? chunk_max_x : player_pos.x);
    float closest_z = player_pos.z < chunk_min_z ? chunk_min_z : (player_pos.z > chunk_max_z ? chunk_max_z : player_pos.z);
    float dist = player_pos.distance_to(Vector3(closest_x, player_pos.y, closest_z));
    int lod = manager->calculate_lod_level(dist);
    chunk->set_lod_level(lod);
    if (manager->terrain_material.is_valid()) chunk->set_material_override(manager->terrain_material);

    Vector2i coords(x, z);
    int expected_size = (chunk_size + 1) * (chunk_size + 1);
    bool data_loaded = false;
    String data_source = "NONE";

    {
        std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
        bool has_cache = manager->heightmap_cache.has(coords);
        bool valid_cache = has_cache && manager->heightmap_cache[coords].size() == expected_size;

        if (valid_cache) {
            chunk->set_cached_heightmap(manager->heightmap_cache[coords]);
            data_loaded = true;
            data_source = "MEMORY_CACHE";

            manager->heightmap_cache_lru.erase(coords);
            manager->heightmap_cache_lru.push_back(coords);
        }
    }

    if (!data_loaded && manager->save_system) {
        PackedFloat32Array disk_data;
        if (manager->save_system->load_chunk(seed, coords, disk_data) && disk_data.size() == expected_size) {
            chunk->set_cached_heightmap(disk_data);
            std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
            manager->heightmap_cache[coords] = disk_data;
            manager->heightmap_cache_lru.push_back(coords);
            data_loaded = true;
            data_source = "DISK";
        }
    }

    if (!data_loaded) {
        data_source = "GENERATION";
    }

    chunk->abort_generation.store(false);
    chunk->is_generating.store(false);
    chunk->show();
    // Recycled chunks may carry a stale hide flag from a previous voxel life. Start with the
    // heightmap mesh visible; the sparse voxel layer hides it once it has its own surface
    // (see VividSparseVoxelChunk::finalize_voxel_mesh).
    chunk->set_hide_heightmap_mesh(false);
    manager->add_child(chunk);
    manager->active_chunks[Vector2i(x, z)] = chunk;
    chunk->set_position(Vector3(static_cast<float>(x) * chunk_size, 0.0f, static_cast<float>(z) * chunk_size));
    VIVID_LOG_HOT("[CHUNK] Spawning (", x, ", ", z, "). Source: [", data_source, "] LOD=", lod, " dist=", dist);
    chunk->generate_chunk_optimized();

    if (voxel_mode && !is_editor_mode) {
        manager->queue_voxelize_chunk(coords);
    }

    return chunk;
}

void VividChunkStreamer::despawn_chunk(int x, int z, int chunk_size) {
    Vector2i coords(x, z);
    if (manager->active_chunks.has(coords)) {
        VividTerrainChunk *chunk = manager->active_chunks[coords];
        if (chunk) {
            VIVID_LOG_HOT("[DESPAWN] Chunk at ", coords);
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
            {
                std::lock_guard<std::mutex> lock(manager->generation_queue_mutex);
                manager->generation_queue.erase(chunk);
            }
            chunk->remove_collision();
            chunk->generation_state.store(VividTerrainChunk::PENDING);
            chunk->hide();
            return_chunk_to_pool(chunk);
            manager->remove_child(chunk);
        }
        // P0: Clear voxelization dedup flags on despawn so respawned chunks
        // at the same coords can be re-queued for voxelization.
        manager->jobs.forget_chunk(coords); // dedup flags belong to the job system
        {
            std::lock_guard<std::mutex> elock(manager->edge_cache_mutex);
            manager->edge_height_cache.erase(coords);
        }
        manager->active_chunks.erase(coords);
    }
}

void VividChunkStreamer::detach_pool_from_manager() {
    for (VividTerrainChunk *chunk : unused_chunks) {
        if (!chunk) continue;
        chunk->abort_generation.store(true);
        if (chunk->sparse_voxel_chunk) chunk->sparse_voxel_chunk->set_terrain_manager(nullptr);
        chunk->set_terrain_manager(nullptr);
    }
}

void VividChunkStreamer::clear_all() {
    {
        std::lock_guard<std::mutex> lock(manager->generation_queue_mutex);
        manager->generation_queue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(manager->jobs.heightmap_result_queue_mutex);
        manager->jobs.heightmap_result_queue.clear();
    }

    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
        }
    }

    TypedArray<Node> children = manager->get_children();
    int removed = 0;
    for (int i = 0; i < children.size(); i++) {
        Node *child = Object::cast_to<Node>(children[i]);
        if (child && child->is_class("VividTerrainChunk")) {
            VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(child);
            if (chunk) {
                chunk->abort_generation.store(true);
                chunk->is_generating.store(false);
                chunk->remove_collision();
            }
            child->queue_free();
            removed++;
        }
    }

    manager->active_chunks.clear();
    unused_chunks.clear();
    spawn_queue.clear();

    VIVID_LOG("[SEED] clear_all() — removed ", removed, " chunks, manager->active_chunks cleared");
}

void VividChunkStreamer::spawn_all_cached_chunks(
    const HashMap<Vector2i, PackedFloat32Array> &heightmap_cache,
    int chunk_size, int seed, bool is_editor_mode)
{
    spawn_queue.clear();
    int expected_size = (chunk_size + 1) * (chunk_size + 1);
    {
        for (const KeyValue<Vector2i, PackedFloat32Array> &pair : heightmap_cache) {
            if (pair.value.size() == expected_size) {
                spawn_queue.push_back(pair.key);
            }
        }
    }
    VIVID_LOG("[EDITOR] spawn_all_cached_chunks() — queue filled with ", spawn_queue.size(), " chunks");
}

void VividChunkStreamer::spawn_batch(int chunk_size, int seed, bool is_editor_mode) {
    if (spawn_queue.is_empty()) {
        VIVID_LOG("[EDITOR] spawn_all_cached_chunks DONE — all chunks spawned");
        return;
    }

    Vector3 current_pos = manager->get_player_position();
    if (current_pos == Vector3()) {
        current_pos = manager->get_global_position();
    }

    int spawned_this_batch = 0;
    while (!spawn_queue.is_empty() && spawned_this_batch < CHUNKS_PER_BATCH) {
        Vector2i coords = spawn_queue.front()->get();
        spawn_queue.pop_front();

        if (!manager->active_chunks.has(coords)) {
            spawn_chunk(coords.x, coords.y, current_pos, chunk_size, seed, is_editor_mode, manager->get_use_voxel_mode() ? 1 : 0);
            spawned_this_batch++;
        }
    }

    VIVID_LOG("[EDITOR] _spawn_batch() — spawned ", spawned_this_batch, " chunks, ", spawn_queue.size(), " remaining");
}