#include "vivid_world_lifecycle.h"
#include "vivid_terrain_manager.h"
#include "vivid_terrain_chunk.h"
#include "../../core/vivid_log.h"
#include "../../data/resources/vivid_biome_data.h"

#include <mutex>

using namespace godot;

void VividWorldLifecycle::clear_all_chunks() {
    VIVID_LOG("[SEED] clear_all_chunks() — removing all VividTerrainChunk children");

    manager->streamer.clear_all();

    VIVID_LOG("[SEED] clear_all_chunks() — done");
}

void VividWorldLifecycle::reset_for_new_seed(int64_t new_seed) {
    int64_t old_seed = manager->_current_seed;
    VIVID_LOG("[SEED] _reset_terrain_for_new_seed(", new_seed, ") — old_seed=", old_seed);

    if (manager->save_system && old_seed >= 0 && old_seed != new_seed) {
        manager->save_system->clear_caches_for_seed(old_seed);
        VIVID_LOG("[SEED] Cleared caches for old manager->seed ", old_seed);
    }

    clear_all_chunks();

    {
        std::lock_guard<std::mutex> elock(manager->edge_cache_mutex); // before the heightmap one: lock order
        std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
        manager->heightmap_cache.clear();
        manager->edge_height_cache.clear();
        VIVID_LOG("[SEED] manager->heightmap_cache + manager->edge_height_cache cleared");
    }

    if (manager->biome_data.is_valid()) {
        manager->biome_data->set_master_seed(static_cast<int>(new_seed));
        VIVID_LOG("[SEED] manager->biome_data->set_master_seed(", new_seed, ")");
    }

    manager->_current_seed = new_seed;

    if (manager->save_system) {
        manager->save_system->set_current_world_seed(new_seed);
    }

    manager->generator.world_pregenerated = false;
    manager->generator.world_loaded_from_disk = false;
    manager->generator.generation_scheduled = false;
    manager->generator._force_full_regeneration = true;
    manager->last_player_chunk = Vector2i(999999, 999999);

    manager->generator.pregen_queue.clear();
    manager->generator.pregen_processed = 0;
    manager->generator.pregen_total = 0;

    // PROFESSIONAL NOTE: enable_voxelization controls ONLY the voxel pipeline.
    // Terrain regeneration (heightmap) must always run on manager->seed change.

    if (manager->is_editor_mode) {
        VIVID_LOG("[SEED] Editor mode — calling regenerate_all_visible_chunks()");
        regenerate_all_visible_chunks();
    } else {
        Vector3 start_pos = manager->get_player_position();
        if (start_pos == Vector3()) {
            start_pos = Vector3(0, 20, 0);
        }
        VIVID_LOG("[SEED] Runtime — calling manager->pregenerate_world() directly");
        manager->pregenerate_world(start_pos);
    }

    manager->notify_property_list_changed();

    VIVID_LOG("[SEED] _reset_terrain_for_new_seed(", new_seed, ") — DONE");
}

void VividWorldLifecycle::reconfigure_all_chunks() {
    VIVID_LOG("[RECONFIG] reconfigure_all_chunks() — manager->chunk_size=", manager->chunk_size, " manager->voxel_grid_resolution=", manager->voxel_grid_resolution);

    {
        std::lock_guard<std::mutex> elock(manager->edge_cache_mutex); // before the heightmap one: lock order
        std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
        manager->heightmap_cache.clear();
        manager->edge_height_cache.clear();
    }

    clear_all_chunks();

    manager->generator.world_pregenerated = false;
    manager->generator.world_loaded_from_disk = false;
    manager->last_player_chunk = Vector2i(999999, 999999);

    if (manager->is_editor_mode) {
        manager->call_deferred("force_editor_refresh");
    } else {
        Vector3 pos = manager->get_player_position();
        if (pos == Vector3()) {
            pos = Vector3(0, 20, 0);
        }
        manager->pregenerate_world(pos);
    }

    manager->notify_property_list_changed();
}

// ========================================================================
// EDITOR HELPERS
// ========================================================================

void VividWorldLifecycle::regenerate_all_visible_chunks() {
    if (!manager->is_editor_mode) return;

    VIVID_LOG("[REGEN] regenerate_all_visible_chunks() — forcing full re-spawn");

    {
        std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
        if (!manager->heightmap_cache.is_empty()) {
            VIVID_LOG("[REGEN] WARNING: manager->heightmap_cache not empty after clear! Forcing clear again.");
            manager->heightmap_cache.clear();
        }
    }

    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
            chunk->remove_collision();
            if (chunk->is_inside_tree()) {
                manager->remove_child(chunk);
            }
            chunk->queue_free();
        }
    }
    manager->active_chunks.clear();

    int radius = manager->hysteresis_chunks;
    Vector3 editor_pos(0, 0, 0);
    int total_needed = (radius * 2 + 1) * (radius * 2 + 1);

    VIVID_LOG("[REGEN] Generating ", total_needed, " chunks for radius ", radius);

    for (int x = -radius; x <= radius; x++) {
        for (int z = -radius; z <= radius; z++) {
            Vector2i coords(x, z);
            manager->generator._pregen_process_chunk(coords, manager->chunk_size, manager->seed);
            manager->streamer.spawn_chunk(x, z, editor_pos, manager->chunk_size, manager->seed, manager->is_editor_mode, manager->use_voxel_mode ? 1 : 0);
        }
    }

    VIVID_LOG("[REGEN] regenerate_all_visible_chunks() — DONE. Active: ", manager->active_chunks.size());

    manager->notify_property_list_changed();
    manager->emit_signal("property_list_changed");
}

void VividWorldLifecycle::force_editor_refresh() {
    if (!manager->is_editor_mode) return;

    bool force_regen = manager->generator._force_full_regeneration;
    if (force_regen) {
        manager->generator._force_full_regeneration = false;
        VIVID_LOG("[EDITOR] FORCE FULL REGENERATION after manager->seed change — generating all chunks");
    } else {
        VIVID_LOG("[EDITOR] World locked at (0,0,0). Spawning static grid...");
    }

    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : manager->active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
            {
                std::lock_guard<std::mutex> lock(manager->generation_queue_mutex);
                manager->generation_queue.erase(chunk);
            }
            chunk->remove_collision();
            chunk->generation_state.store(VividTerrainChunk::PENDING);
            chunk->hide();
            manager->streamer.return_chunk_to_pool(chunk);
            if (chunk->is_inside_tree()) {
                manager->remove_child(chunk);
            }
        }
    }
    manager->active_chunks.clear();

    manager->last_player_chunk = Vector2i(999999, 999999);

    {
        std::lock_guard<std::mutex> elock(manager->edge_cache_mutex);
        manager->edge_height_cache.clear();
    }

    int expected_size = (manager->chunk_size + 1) * (manager->chunk_size + 1);
    int radius = manager->hysteresis_chunks;
    Vector3 editor_pos(0, 0, 0);
    int spawned = 0;
    int cache_fallbacks = 0;
    int generated_fresh = 0;

    for (int x = -radius; x <= radius; ++x) {
        for (int z = -radius; z <= radius; ++z) {
            Vector2i coords(x, z);
            if (!manager->active_chunks.has(coords)) {
                bool cache_valid = false;
                {
                    std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
                    cache_valid = manager->heightmap_cache.has(coords) && manager->heightmap_cache[coords].size() == expected_size;
                }

                if (force_regen && !cache_valid) {
                    manager->generator._pregen_process_chunk(coords, manager->chunk_size, manager->seed);
                    generated_fresh++;
                } else if (!cache_valid && manager->heightmap_cache.has(coords)) {
                    cache_fallbacks++;
                }

                manager->streamer.spawn_chunk(x, z, editor_pos, manager->chunk_size, manager->seed, manager->is_editor_mode, manager->use_voxel_mode ? 1 : 0);
                spawned++;
            }
        }
    }

    manager->notify_property_list_changed();
    manager->emit_signal("property_list_changed");

    if (force_regen) {
        VIVID_LOG("[EDITOR] FORCE REGENERATION complete: ", spawned, " chunks spawned (", generated_fresh, " generated fresh)");
    } else {
        VIVID_LOG("[EDITOR] Forced spawn of ", spawned, " chunks (cache fallbacks: ", cache_fallbacks, ")");
    }
}

void VividWorldLifecycle::spawn_all_cached_chunks() {
    manager->streamer.spawn_all_cached_chunks(manager->heightmap_cache, manager->chunk_size, manager->seed, manager->is_editor_mode);

    if (manager->streamer.has_spawn_queue()) {
        manager->call_deferred("_spawn_batch");
    }
}

void VividWorldLifecycle::spawn_batch() {
    manager->streamer.spawn_batch(manager->chunk_size, manager->seed, manager->is_editor_mode);

    if (manager->streamer.has_spawn_queue()) {
        manager->call_deferred("_spawn_batch");
    } else {
        VIVID_LOG("[EDITOR] spawn_all_cached_chunks COMPLETED — total active chunks: ", manager->active_chunks.size());
    }
}
