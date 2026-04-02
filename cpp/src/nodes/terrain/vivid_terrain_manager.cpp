#include "vivid_terrain_manager.h"
#include "vivid_terrain_chunk.h"

#include <godot_cpp/classes/engine.hpp>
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
#include <cmath>
#include <algorithm>
#include <memory>
#include "../../data/resources/vivid_biome_data.h"

using namespace godot;

VividTerrainManager::VividTerrainManager() {
    save_system = memnew(VividWorldSaveSystem);
    save_system->set_name("WorldSaveSystem");
    UtilityFunctions::print("[TERRAIN] Constructor → save_system created (not in tree yet)");
    
    update_timer = memnew(Timer);
    update_timer->set_wait_time(0.1);
    update_timer->set_one_shot(false);
    add_child(update_timer);
    update_timer->connect("timeout", callable_mp(this, &VividTerrainManager::_on_update_timer_timeout));
    last_player_chunk = Vector2i(999999, 999999);
}

void VividTerrainManager::start_generation() {
    if (is_editor_mode) {
        UtilityFunctions::print("[EDITOR] start_generation() called — pregenerating world");
        Vector3 start_pos = get_player_position();
        if (start_pos == Vector3()) {
            start_pos = get_global_position();
        }
        pregenerate_world(start_pos);
    } else {
        if (update_timer) update_timer->start();
    }
}

VividTerrainManager::~VividTerrainManager() {
    // FIX #20: Отменяем pending voxelize tasks при уничтожении
    {
        std::lock_guard<std::mutex> lock(voxelization_queue_mutex);
        voxelization_queue.clear();
    }
    // FIX #9: Thread-safe atomic в деструкторе
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
        }
    }
    active_chunks.clear();
    for (List<VividTerrainChunk*>::Element *E = unused_chunks.front(); E; E = E->next()) {
        VividTerrainChunk *chunk = E->get();
        if (chunk) {
            chunk->queue_free();
        }
    }
    unused_chunks.clear();
}

// ========================================================================
// PROFESSIONAL NOTE: ЕДИНАЯ ФУНКЦИЯ ГЕНЕРАЦИИ ДАННЫХ ЧАНКА
// ========================================================================

PackedFloat32Array VividTerrainManager::generate_chunk_data(const Vector2i &coords) {
    int full_res = chunk_size + 1;
    PackedFloat32Array data;
    data.resize(full_res * full_res);
    
    if (!biome_data.is_valid()) {
        data.fill(0.0f);
        return data;
    }
    
    float wox = (float)coords.x * chunk_size;
    float woz = (float)coords.y * chunk_size;
    
    // Генерация высот для всего грида
    for (int gz = 0; gz < full_res; gz++) {
        for (int gx = 0; gx < full_res; gx++) {
            data.set(gz * full_res + gx, biome_data->calculate_height(gx + wox, gz + woz));
        }
    }
    
    // FIX #7: Используем статическую функцию sync_chunk_edges
    {
        std::lock_guard<std::mutex> lock(edge_cache_mutex);
        VividTerrainChunk::sync_chunk_edges(data, full_res, coords, edge_height_cache);
    }
    
    // Сохраняем правый и передний край для будущих соседей
    VividTerrainChunk::EdgeHeights edges;
    edges.right_edge.resize(full_res);
    edges.front_edge.resize(full_res);
    int full_res_m1 = full_res - 1;
    for (int z = 0; z < full_res; z++) {
        edges.right_edge.set(z, data[z * full_res + full_res_m1]);
    }
    for (int x = 0; x < full_res; x++) {
        edges.front_edge.set(x, data[full_res_m1 * full_res + x]);
    }
    edges.valid = true;
    
    {
        std::lock_guard<std::mutex> lock(edge_cache_mutex);
        edge_height_cache[coords] = edges;
    }
    
    return data;
}

void VividTerrainManager::_process(double delta) {
    if (is_editor_mode) {
        process_deferred_jobs();
        return;
    }
    
    if (!is_inside_tree()) return;
    
    process_deferred_jobs();
    
    // Обработка очереди предгенерации
    if (!pregen_queue.is_empty()) {
        int processed_this_frame = 0;
        while (!pregen_queue.is_empty() && processed_this_frame < CHUNKS_PER_FRAME) {
            Vector2i coords = pregen_queue.front()->get();
            pregen_queue.pop_front();
            _pregen_process_chunk(coords);
            pregen_processed++;
            processed_this_frame++;
        }
        
        if (pregen_queue.is_empty()) {
            UtilityFunctions::print("[PREGEN] Queued pregeneration finished. Processed: ", pregen_processed, " chunks");
            if (save_system && biome_data.is_valid()) {
                save_system->save_world_metadata(seed, biome_data, pregenerate_radius, heightmap_cache);
                save_system->save_biome_params(seed, biome_data);
            }
            world_pregenerated = true;
            set_process(false);
        }
    }
    
    // process_generation_queue
    {
        const int MAX_PROCESS = 2;
        for (int i = 0; i < MAX_PROCESS && !generation_queue.is_empty(); ++i) {
            std::lock_guard<std::mutex> lock(generation_queue_mutex);
            VividTerrainChunk *chunk = generation_queue.front()->get();
            generation_queue.pop_front();
            
            if (ObjectDB::get_instance(chunk->get_instance_id())) {
                chunk->generate_chunk_optimized();
            }
        }
    }
    
    // Событийный стриминг
    Vector3 player_pos = get_player_position();
    if (player_pos != Vector3()) {
        Vector2i current_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);
        
        if (current_chunk != last_player_chunk) {
            last_player_chunk = current_chunk;
            update_streaming(current_chunk);
            UtilityFunctions::print("[STREAMING] Player entered chunk ", current_chunk, " — triggering update_streaming()");
        }
    }
    
    process_background_queue();
    process_voxelization_queue(); // PROFESSIONAL NOTE (pre-alpha-0.15): Throttled per-frame dispatch (MAX=1)
    process_lod_upgrade_queue();  // PROFESSIONAL NOTE (pre-alpha-0.15): Progressive LOD upgrades (MAX=1)
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Throttled collision updates
    // Only process collision every COLLISION_FRAME_INTERVAL frames to prevent Jolt Physics crash
    collision_frame_counter++;
    if (collision_frame_counter >= COLLISION_FRAME_INTERVAL) {
        collision_frame_counter = 0;
        update_collisions();
    }
}

void VividTerrainManager::update_streaming(const Vector2i &current_chunk) {
    if (verbose_logging) {
        UtilityFunctions::print("[STREAMING] Update triggered. Player Chunk: (", current_chunk.x, ", ", current_chunk.y, 
            "). Active Chunks: ", active_chunks.size(), ". Pooled: ", unused_chunks.size());
    }
    
    int radius = is_editor_mode ? hysteresis_chunks : render_distance;
    
    // ШАГ 1: IDENTIFY
    HashMap<Vector2i, bool> required_coords;
    for (int dz = -radius; dz <= radius; dz++) {
        for (int dx = -radius; dx <= radius; dx++) {
            required_coords[Vector2i(current_chunk.x + dx, current_chunk.y + dz)] = true;
        }
    }
    
    // ШАГ 2: EVICTION
    List<Vector2i> chunks_to_evict;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (!required_coords.has(pair.key)) {
            chunks_to_evict.push_back(pair.key);
        }
    }
    
    for (const Vector2i &coords : chunks_to_evict) {
        // FIX #16: Batch save через очередь deferred jobs
        if (save_system) {
            std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
            if (heightmap_cache.has(coords)) {
                enqueue_save_job(coords, heightmap_cache[coords]);
            }
        }
        
        if (active_chunks.has(coords)) {
            VividTerrainChunk *chunk = active_chunks[coords];
            if (chunk) {
                // FIX #9: Thread-safe atomic через .store()
                chunk->abort_generation.store(true);
                chunk->is_generating.store(false);
                chunk->remove_collision();
                chunk->generation_state.store(VividTerrainChunk::PENDING);
                if (chunk->is_inside_tree()) {
                    remove_child(chunk);
                }
                return_chunk_to_pool(chunk);
            }
            active_chunks.erase(coords);
        }
    }
    
    if (!chunks_to_evict.is_empty()) {
        UtilityFunctions::print("[STREAMING] Evicted ", chunks_to_evict.size(), " chunks");
    }
    
    // ШАГ 3: ACQUISITION
    int spawned = 0;
    int loaded_from_disk = 0;
    int generated_new = 0;
    int expected_size = chunk_size + 1;
    expected_size *= expected_size;
    
    for (int dz = -radius; dz <= radius; dz++) {
        for (int dx = -radius; dx <= radius; dx++) {
            Vector2i coords(current_chunk.x + dx, current_chunk.y + dz);
            
            if (active_chunks.has(coords)) continue;
            
            String source = "GENERATION";
            
            bool loaded = false;
            if (save_system) {
                PackedFloat32Array disk_data;
                if (save_system->load_chunk(seed, coords, disk_data) && disk_data.size() == expected_size) {
                    std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
                    heightmap_cache[coords] = disk_data;
                    heightmap_cache_lru.push_back(coords);
                    loaded = true;
                    loaded_from_disk++;
                    source = "DISK";
                }
            }
            
            if (!loaded) {
                generated_new++;
            }
            
            Vector3 player_pos = get_player_position();
            spawn_chunk(coords.x, coords.y, player_pos);
            spawned++;
        }
    }
    
    UtilityFunctions::print("[STREAMING] Acquisition complete: ", spawned, " chunks (", 
        loaded_from_disk, " from disk, ", generated_new, " new)");
    
    // ШАГ 4: VOXELIZATION
    if (use_voxel_mode && !is_editor_mode) {
        for (int dz = -radius; dz <= radius; dz++) {
            for (int dx = -radius; dx <= radius; dx++) {
                Vector2i coords(current_chunk.x + dx, current_chunk.y + dz);
                if (active_chunks.has(coords)) {
                    queue_voxelize_chunk(coords);
                }
            }
        }
    }
    
    // ШАГ 5: DYNAMIC LOD REFRESH
    Vector3 player_pos = get_player_position();
    if (player_pos != Vector3()) {
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
            VividTerrainChunk *chunk = pair.value;
            if (!chunk || !chunk->is_inside_tree()) continue;
            
            float chunk_min_x = pair.key.x * chunk_size;
            float chunk_min_z = pair.key.y * chunk_size;
            float closest_x = player_pos.x < chunk_min_x ? chunk_min_x : (player_pos.x > chunk_min_x + chunk_size ? chunk_min_x + chunk_size : player_pos.x);
            float closest_z = player_pos.z < chunk_min_z ? chunk_min_z : (player_pos.z > chunk_min_z + chunk_size ? chunk_min_z + chunk_size : player_pos.z);
            float distance = player_pos.distance_to(Vector3(closest_x, player_pos.y, closest_z));
            
            int new_lod = calculate_lod_level(distance);
            int old_lod = chunk->get_lod_level();
            
            if (new_lod != old_lod) {
                chunk->set_lod_level(new_lod);
                UtilityFunctions::print("[LOD] Chunk ", pair.key, " ", old_lod, " -> ", new_lod, " dist=", distance);
                
                if (!chunk->is_generating.load()) {
                    chunk->is_generating.store(true);
                    generation_queue.push_back(chunk);
                }
            }
        }
    }
    
    // ШАГ 6: IMMEDIATE COLLISION
    int collision_updated = 0;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (!chunk || !chunk->is_inside_tree()) continue;
        if (chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;
        
        int chunk_lod = chunk->get_lod_level();
        
        if (chunk_lod <= 1) {
            if (!chunk->has_collision_node() && chunk_lod == 0) {
                chunk->create_collision();
                UtilityFunctions::print("[PHYSICS] Collision updated for Chunk ", pair.key, " at LOD [", chunk_lod, "]");
                collision_updated++;
            } else if (chunk->has_collision_node() && chunk_lod > 0) {
                chunk->remove_collision();
            }
        } else {
            if (chunk->has_collision_node()) {
                chunk->remove_collision();
            }
        }
    }
    
    if (collision_updated > 0) {
        UtilityFunctions::print("[PHYSICS] Updated collisions for ", collision_updated, " chunks");
    }
    
    // ШАГ 7: GROUND DETECTION
    if (player_pos != Vector3()) {
        Vector2i player_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);
        if (active_chunks.has(player_chunk)) {
            VividTerrainChunk *chunk = active_chunks[player_chunk];
            if (chunk && !chunk->has_collision_node()) {
                UtilityFunctions::print("[WARNING] Player on unbaked chunk (", player_chunk.x, ", ", player_chunk.y, ")!");
            }
        }
    }
}

void VividTerrainManager::process_background_queue() {
    int finalized = 0;
    while (finalized < MAX_FINALIZE_PER_FRAME) {
        std::lock_guard<std::mutex> lock(background_generation_queue_mutex);
        if (background_generation_queue.is_empty()) break;
        VividTerrainChunk::ChunkGenerationData data = background_generation_queue.front()->get();
        background_generation_queue.pop_front();
        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(data.chunk_id));
        // FIX #24: Проверка chunk_id корреляции
        if (!chunk || chunk->is_queued_for_deletion() || chunk->abort_generation.load() || !chunk->is_inside_tree()) {
            UtilityFunctions::print("[TERRAIN] Chunk invalid/aborted, skipping finalize");
            continue;
        }
        if (chunk->generation_state.load() != VividTerrainChunk::DATA_READY) continue;
        chunk->finalize_chunk_mesh(data);
        if (data.edge_heights.valid) {
            std::lock_guard<std::mutex> elock(edge_cache_mutex);
            edge_height_cache[chunk->get_chunk_coords()] = data.edge_heights;
        }
        finalized++;
    }
}

void VividTerrainManager::update_collisions() {
    Vector3 player_pos = get_player_position();
    if (player_pos == Vector3()) return;
    
    Vector2i player_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);
    int processed = 0;
    const float radius_sq = (collision_radius_chunks * chunk_size) * (collision_radius_chunks * chunk_size);
    const float hyst_sq = (hysteresis_chunks * chunk_size) * (hysteresis_chunks * chunk_size);
    
    for (int dz = -collision_radius_chunks; dz <= collision_radius_chunks && processed < MAX_COLLISION_PER_FRAME; dz++) {
        for (int dx = -collision_radius_chunks; dx <= collision_radius_chunks && processed < MAX_COLLISION_PER_FRAME; dx++) {
            Vector2i coords(player_chunk.x + dx, player_chunk.y + dz);
            
            if (!active_chunks.has(coords)) continue;
            
            VividTerrainChunk *chunk = active_chunks[coords];
            if (!chunk) continue;
            if (chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;
            
            if (chunk->get_lod_level() != 0) {
                if (chunk->has_collision_node()) { chunk->remove_collision(); processed++; }
                continue;
            }
            
            if (!chunk->is_inside_tree()) continue;
            
            Vector3 chunk_center = chunk->get_global_position() + Vector3(chunk_size * 0.5f, 0.0f, chunk_size * 0.5f);
            float dist_sq = player_pos.distance_squared_to(chunk_center);
            
            if (dist_sq <= radius_sq && !chunk->has_collision_node()) {
                chunk->create_collision();
                UtilityFunctions::print("[COLLISION] Created for chunk ", chunk->get_chunk_coords());
                processed++;
            } else if (dist_sq > hyst_sq && chunk->has_collision_node()) {
                chunk->remove_collision();
                UtilityFunctions::print("[COLLISION] Removed for chunk ", chunk->get_chunk_coords());
                processed++;
            }
        }
    }
}

VividTerrainChunk* VividTerrainManager::get_unused_chunk() {
    if (unused_chunks.is_empty()) return nullptr;
    VividTerrainChunk *chunk = unused_chunks.front()->get();
    unused_chunks.pop_front();
    return chunk;
}

void VividTerrainManager::return_chunk_to_pool(VividTerrainChunk *chunk) {
    if (chunk) {
        // FIX #9: Thread-safe atomic через .store()
        chunk->abort_generation.store(true);
        chunk->is_generating.store(false);
        chunk->remove_collision();
        chunk->generation_state.store(VividTerrainChunk::PENDING);
        chunk->hide();
        unused_chunks.push_back(chunk);
    }
}

void VividTerrainManager::_ready() {
    UtilityFunctions::print("[TERRAIN] _ready() called");

    is_editor_mode = Engine::get_singleton()->is_editor_hint();

    if (!save_system->is_inside_tree()) {
        add_child(save_system);
        // FIX #17: Правильно инициализируем current_world_seed через публичный сеттер
        save_system->set_current_world_seed(static_cast<int64_t>(seed));
        UtilityFunctions::print("[TERRAIN] _ready → save_system added to tree, seed=", seed);
    }

    UtilityFunctions::print("[TERRAIN] _ready() finished. Waiting for seed/biome_data to be applied from Inspector...");
}

void VividTerrainManager::_notification(int p_what) {
    if (p_what == NOTIFICATION_POST_ENTER_TREE) {
        UtilityFunctions::print("[TERRAIN] NOTIFICATION_POST_ENTER_TREE — all Inspector properties applied");
        
        properties_fully_applied = true;
        
        _connect_biome_signals();
        
        if (biome_data.is_valid() && (generation_scheduled || _force_full_regeneration)) {
            UtilityFunctions::print("[PREGEN] Generation scheduled flag is set — calling start_generation()");
            call_deferred("start_generation");
        } else if (!biome_data.is_valid()) {
            UtilityFunctions::printerr("[TERRAIN] ERROR: biome_data is NULL → pregeneration skipped");
        } else {
            UtilityFunctions::print("[TERRAIN] generation_scheduled=false — waiting for set_seed()/set_biome_data()");
        }
    }
}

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

void VividTerrainManager::update_chunks(const Vector3 &player_position) {
    Vector2i player_chunk = world_to_chunk_coords(player_position.x, player_position.z);
    int chunks_created_this_frame = 0;
    const int MAX_SPAWN_PER_FRAME = 5;

    int effective_radius = is_editor_mode ? hysteresis_chunks : render_distance;

    for (int z = -effective_radius; z <= effective_radius; z++) {
        for (int x = -effective_radius; x <= effective_radius; x++) {
            Vector2i coords(player_chunk.x + x, player_chunk.y + z);
            if (!active_chunks.has(coords)) {
                if (chunks_created_this_frame < MAX_SPAWN_PER_FRAME) {
                    spawn_chunk(coords.x, coords.y, player_position);
                    chunks_created_this_frame++;
                }
            } else {
                VividTerrainChunk *chunk = active_chunks[coords];
                if (chunk) {
                    float chunk_min_x = coords.x * chunk_size;
                    float chunk_min_z = coords.y * chunk_size;
                    float chunk_max_x = chunk_min_x + chunk_size;
                    float chunk_max_z = chunk_min_z + chunk_size;
                    float closest_x = player_position.x < chunk_min_x ? chunk_min_x : (player_position.x > chunk_max_x ? chunk_max_x : player_position.x);
                    float closest_z = player_position.z < chunk_min_z ? chunk_min_z : (player_position.z > chunk_max_z ? chunk_max_z : player_position.z);
                    float distance = player_position.distance_to(Vector3(closest_x, player_position.y, closest_z));
                    int current_lod = calculate_lod_level(distance);
                    if (chunk->get_lod_level() != current_lod) {
                        int old_lod = chunk->get_lod_level();
                        chunk->set_lod_level(current_lod);
                        UtilityFunctions::print("[LOD] Chunk ", coords, " ", old_lod, " -> ", current_lod, " dist=", distance);
                        if (!chunk->is_generating.load()) {
                            chunk->is_generating.store(true);
                            generation_queue.push_back(chunk);
                        }
                    }
                }
            }
        }
    }

    List<Vector2i> chunks_to_remove;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (!is_chunk_visible(pair.key.x, pair.key.y, player_chunk.x, player_chunk.y)) {
            chunks_to_remove.push_back(pair.key);
        }
    }
    for (const Vector2i &coords : chunks_to_remove) {
        despawn_chunk(coords.x, coords.y);
    }
}

void VividTerrainManager::spawn_chunk(int x, int z, const Vector3 &player_pos) {
    VividTerrainChunk *chunk = get_unused_chunk();
    if (!chunk) chunk = memnew(VividTerrainChunk);
    chunk->set_chunk_size(chunk_size);
    chunk->set_biome_data(biome_data);
    chunk->set_chunk_coords(Vector2i(x, z));
    chunk->set_terrain_manager(this);

    float chunk_min_x = x * chunk_size;
    float chunk_min_z = z * chunk_size;
    float chunk_max_x = chunk_min_x + chunk_size;
    float chunk_max_z = chunk_min_z + chunk_size;
    float closest_x = player_pos.x < chunk_min_x ? chunk_min_x : (player_pos.x > chunk_max_x ? chunk_max_x : player_pos.x);
    float closest_z = player_pos.z < chunk_min_z ? chunk_min_z : (player_pos.z > chunk_max_z ? chunk_max_z : player_pos.z);
    float dist = player_pos.distance_to(Vector3(closest_x, player_pos.y, closest_z));
    int lod = calculate_lod_level(dist);
    chunk->set_lod_level(lod);
    if (terrain_material.is_valid()) chunk->set_material_override(terrain_material);

    Vector2i coords(x, z);
    int expected_size = (chunk_size + 1) * (chunk_size + 1);
    bool data_loaded = false;
    String data_source = "NONE";
    
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        bool has_cache = heightmap_cache.has(coords);
        bool valid_cache = has_cache && heightmap_cache[coords].size() == expected_size;
        
        if (valid_cache) {
            chunk->set_cached_heightmap(heightmap_cache[coords]);
            data_loaded = true;
            data_source = "MEMORY_CACHE";
            
            heightmap_cache_lru.erase(coords);
            heightmap_cache_lru.push_back(coords);
        }
    }
    
    if (!data_loaded && save_system) {
        PackedFloat32Array disk_data;
        if (save_system->load_chunk(seed, coords, disk_data) && disk_data.size() == expected_size) {
            chunk->set_cached_heightmap(disk_data);
            std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
            heightmap_cache[coords] = disk_data;
            heightmap_cache_lru.push_back(coords);
            data_loaded = true;
            data_source = "DISK";
        }
    }
    
    if (!data_loaded) {
        data_source = "GENERATION";
    }

    // FIX #9: Thread-safe atomic через .store()
    chunk->abort_generation.store(false);
    chunk->is_generating.store(false);
    chunk->show();
    add_child(chunk);
    active_chunks[Vector2i(x, z)] = chunk;
    chunk->set_position(Vector3(static_cast<float>(x) * chunk_size, 0.0f, static_cast<float>(z) * chunk_size));
    UtilityFunctions::print("[CHUNK] Spawning (", x, ", ", z, "). Source: [", data_source, "] LOD=", lod, " dist=", dist);
    chunk->generate_chunk_optimized();
    
    if (use_voxel_mode && !is_editor_mode) {
        queue_voxelize_chunk(coords);
    }
}

void VividTerrainManager::_log_chunk_spawned(const Vector3 &chunk_pos) {}

void VividTerrainManager::_clear_all_chunks() {
    UtilityFunctions::print("[SEED] _clear_all_chunks() — removing all VividTerrainChunk children");
    
    {
        std::lock_guard<std::mutex> lock(generation_queue_mutex);
        generation_queue.clear();
        UtilityFunctions::print("[SEED] generation_queue cleared");
    }
    {
        std::lock_guard<std::mutex> lock(background_generation_queue_mutex);
        background_generation_queue.clear();
        UtilityFunctions::print("[SEED] background_generation_queue cleared");
    }
    
    // FIX #9: Thread-safe atomic через .store()
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
        }
    }
    
    TypedArray<Node> children = get_children();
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
    
    active_chunks.clear();
    unused_chunks.clear();
    spawn_queue.clear();
    
    UtilityFunctions::print("[SEED] _clear_all_chunks() — removed ", removed, " chunks, active_chunks cleared");
}

void VividTerrainManager::_reset_terrain_for_new_seed(int64_t new_seed) {
    int64_t old_seed = _current_seed;
    UtilityFunctions::print("[SEED] _reset_terrain_for_new_seed(", new_seed, ") — old_seed=", old_seed);
    
    if (save_system && old_seed >= 0 && old_seed != new_seed) {
        save_system->clear_caches_for_seed(old_seed);
        UtilityFunctions::print("[SEED] Cleared caches for old seed ", old_seed);
    }
    
    _clear_all_chunks();
    
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        heightmap_cache.clear();
        edge_height_cache.clear();
        UtilityFunctions::print("[SEED] heightmap_cache + edge_height_cache cleared (under cache_mutex)");
    }
    
    if (biome_data.is_valid()) {
        biome_data->set_master_seed(static_cast<int>(new_seed));
        UtilityFunctions::print("[SEED] biome_data->set_master_seed(", new_seed, ")");
    }
    
    // FIX #17: Обновляем current_world_seed при смене мира
    _current_seed = new_seed;
    
    // Обновляем save_system seed
    if (save_system) {
        save_system->set_current_world_seed(new_seed);
    }
    
    world_pregenerated = false;
    world_loaded_from_disk = false;
    generation_scheduled = false;
    _force_full_regeneration = true;
    last_player_chunk = Vector2i(999999, 999999);
    
    pregen_queue.clear();
    pregen_processed = 0;
    pregen_total = 0;
    
    if (is_editor_mode) {
        UtilityFunctions::print("[SEED] Editor mode — calling regenerate_all_visible_chunks()");
        regenerate_all_visible_chunks();
    } else {
        Vector3 start_pos = get_player_position();
        if (start_pos == Vector3()) {
            start_pos = Vector3(0, 20, 0);
        }
        UtilityFunctions::print("[SEED] Runtime — calling pregenerate_world() directly");
        pregenerate_world(start_pos);
    }
    
    notify_property_list_changed();
    
    UtilityFunctions::print("[SEED] _reset_terrain_for_new_seed(", new_seed, ") — DONE");
}

void VividTerrainManager::regenerate_all_visible_chunks() {
    if (!is_editor_mode) return;
    
    UtilityFunctions::print("[REGEN] regenerate_all_visible_chunks() — forcing full re-spawn");
    
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        if (!heightmap_cache.is_empty()) {
            UtilityFunctions::print("[REGEN] WARNING: heightmap_cache not empty after clear! Forcing clear again.");
            heightmap_cache.clear();
        }
    }
    
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
            chunk->remove_collision();
            if (chunk->is_inside_tree()) {
                remove_child(chunk);
            }
            chunk->queue_free();
        }
    }
    active_chunks.clear();
    
    int radius = hysteresis_chunks;
    Vector3 editor_pos(0, 0, 0);
    int total_needed = (radius * 2 + 1) * (radius * 2 + 1);
    
    UtilityFunctions::print("[REGEN] Generating ", total_needed, " chunks for radius ", radius);
    
    for (int x = -radius; x <= radius; x++) {
        for (int z = -radius; z <= radius; z++) {
            Vector2i coords(x, z);
            _pregen_process_chunk(coords);
            spawn_chunk(x, z, editor_pos);
        }
    }
    
    UtilityFunctions::print("[REGEN] regenerate_all_visible_chunks() — DONE. Active: ", active_chunks.size());
    
    notify_property_list_changed();
    emit_signal("property_list_changed");
}

void VividTerrainManager::force_editor_refresh() {
    if (!is_editor_mode) return;
    
    bool force_regen = _force_full_regeneration;
    if (force_regen) {
        _force_full_regeneration = false;
        UtilityFunctions::print("[EDITOR] FORCE FULL REGENERATION after seed change — generating all chunks");
    } else {
        UtilityFunctions::print("[EDITOR] World locked at (0,0,0). Spawning static grid...");
    }
    
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
            {
                std::lock_guard<std::mutex> lock(generation_queue_mutex);
                generation_queue.erase(chunk);
            }
            chunk->remove_collision();
            chunk->generation_state.store(VividTerrainChunk::PENDING);
            chunk->hide();
            return_chunk_to_pool(chunk);
            if (chunk->is_inside_tree()) {
                remove_child(chunk);
            }
        }
    }
    active_chunks.clear();
    
    last_player_chunk = Vector2i(999999, 999999);
    
    {
        std::lock_guard<std::mutex> elock(edge_cache_mutex);
        edge_height_cache.clear();
    }
    
    int expected_size = (chunk_size + 1) * (chunk_size + 1);
    int radius = hysteresis_chunks;
    Vector3 editor_pos(0, 0, 0);
    int spawned = 0;
    int cache_fallbacks = 0;
    int generated_fresh = 0;
    
    for (int x = -radius; x <= radius; ++x) {
        for (int z = -radius; z <= radius; ++z) {
            Vector2i coords(x, z);
            if (!active_chunks.has(coords)) {
                bool cache_valid = false;
                {
                    std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
                    cache_valid = heightmap_cache.has(coords) && heightmap_cache[coords].size() == expected_size;
                }
                
                if (force_regen && !cache_valid) {
                    _pregen_process_chunk(coords);
                    generated_fresh++;
                } else if (!cache_valid && heightmap_cache.has(coords)) {
                    cache_fallbacks++;
                }
                
                spawn_chunk(x, z, editor_pos);
                spawned++;
            }
        }
    }
    
    notify_property_list_changed();
    emit_signal("property_list_changed");
    
    if (force_regen) {
        UtilityFunctions::print("[EDITOR] FORCE REGENERATION complete: ", spawned, " chunks spawned (", generated_fresh, " generated fresh)");
    } else {
        UtilityFunctions::print("[EDITOR] Forced spawn of ", spawned, " chunks (cache fallbacks: ", cache_fallbacks, ")");
    }
}

void VividTerrainManager::spawn_all_cached_chunks() {
    spawn_queue.clear();
    int expected_size = (chunk_size + 1) * (chunk_size + 1);
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        for (const KeyValue<Vector2i, PackedFloat32Array> &pair : heightmap_cache) {
            if (pair.value.size() == expected_size) {
                spawn_queue.push_back(pair.key);
            } else {
                UtilityFunctions::print("[EDITOR] spawn_all_cached_chunks — skipping invalid cache at ", pair.key, " (size=", pair.value.size(), " vs ", expected_size, ")");
            }
        }
    }
    
    UtilityFunctions::print("[EDITOR] spawn_all_cached_chunks() — queue filled with ", spawn_queue.size(), " chunks");
    
    if (!spawn_queue.is_empty()) {
        call_deferred("_spawn_batch");
    }
}

void VividTerrainManager::_spawn_batch() {
    if (spawn_queue.is_empty()) {
        UtilityFunctions::print("[EDITOR] spawn_all_cached_chunks DONE — all chunks spawned");
        return;
    }
    
    Vector3 current_pos = get_player_position();
    if (current_pos == Vector3()) {
        current_pos = get_global_position();
    }
    
    int spawned_this_batch = 0;
    while (!spawn_queue.is_empty() && spawned_this_batch < CHUNKS_PER_BATCH) {
        Vector2i coords = spawn_queue.front()->get();
        spawn_queue.pop_front();
        
        if (!active_chunks.has(coords)) {
            spawn_chunk(coords.x, coords.y, current_pos);
            spawned_this_batch++;
        }
    }
    
    UtilityFunctions::print("[EDITOR] _spawn_batch() — spawned ", spawned_this_batch, " chunks, ", spawn_queue.size(), " remaining");
    
    if (!spawn_queue.is_empty()) {
        call_deferred("_spawn_batch");
    } else {
        UtilityFunctions::print("[EDITOR] spawn_all_cached_chunks COMPLETED — total active chunks: ", active_chunks.size());
    }
}

void VividTerrainManager::despawn_chunk(int x, int z) {
    Vector2i coords(x, z);
    if (active_chunks.has(coords)) {
        VividTerrainChunk *chunk = active_chunks[coords];
        if (chunk) {
            UtilityFunctions::print("[DESPAWN] Chunk at ", coords);
            // FIX #9: Thread-safe atomic
            chunk->abort_generation.store(true);
            chunk->is_generating.store(false);
            {
                std::lock_guard<std::mutex> lock(generation_queue_mutex);
                generation_queue.erase(chunk);
            }
            {
                std::lock_guard<std::mutex> lock(background_generation_queue_mutex);
                ObjectID chunk_id = static_cast<ObjectID>(chunk->get_instance_id());
                for (List<VividTerrainChunk::ChunkGenerationData>::Element *E = background_generation_queue.front(); E; E = E->next()) {
                    if (E->get().chunk_id == chunk_id) { background_generation_queue.erase(E); break; }
                }
            }
            chunk->remove_collision();
            chunk->generation_state.store(VividTerrainChunk::PENDING);
            chunk->hide();
            return_chunk_to_pool(chunk);
            remove_child(chunk);
        }
        {
            std::lock_guard<std::mutex> elock(edge_cache_mutex);
            edge_height_cache.erase(coords);
        }
        active_chunks.erase(coords);
    }
}

void VividTerrainManager::pregenerate_world(const Vector3 &player_pos) {
    if (!biome_data.is_valid()) {
        UtilityFunctions::printerr("[PREGEN] biome_data is INVALID — cannot generate world");
        return;
    }
    
    if (!is_editor_mode && (world_pregenerated || world_loaded_from_disk)) {
        UtilityFunctions::print("[PREGEN] Already pregenerated/disk-loaded → skipping");
        return;
    }

    if (!save_system) {
        UtilityFunctions::printerr("[PREGEN] Save system is null!");
        return;
    }

    UtilityFunctions::print("[PREGEN] Starting with seed=", seed, ", biome valid=", biome_data.is_valid());

    bool world_fully_saved = save_system->is_world_fully_saved(seed);
    bool biome_compatible = false;

    if (world_fully_saved) {
        UtilityFunctions::print("[PREGEN] World folder exists on disk. Checking biome compatibility...");
        biome_compatible = save_system->validate_biome_compatibility(seed, biome_data);
        if (biome_compatible) {
            UtilityFunctions::print("[VALIDATE] biome_params.json found → hash MATCH");
        } else {
            UtilityFunctions::print("[VALIDATE] biome_params.json found → hash MISMATCH");
        }
    }

    if (world_fully_saved && biome_compatible) {
        UtilityFunctions::print("[LOAD] World fully saved and biome compatible — loading from disk (seed=", seed, ")");

        if (save_system->try_load_existing_world(seed, biome_data, heightmap_cache)) {
            int chunks_loaded = heightmap_cache.size();
            UtilityFunctions::print("[LOAD] World successfully restored from disk. Chunks in cache: ", chunks_loaded);

            world_loaded_from_disk = true;
            world_pregenerated = true;
            pregen_queue.clear();
            pregen_processed = pregen_total = 0;

            if (is_editor_mode) {
                UtilityFunctions::print("[PREGEN] Editor mode — calling force_editor_refresh()");
                call_deferred("force_editor_refresh");
            } else {
                Vector3 current_pos = get_player_position();
                if (current_pos == Vector3()) {
                    current_pos = Vector3(0, 20, 0);
                    UtilityFunctions::print("[PREGEN] Player position not available → using fallback (0,20,0)");
                }
                update_chunks(current_pos);
                UtilityFunctions::print("[PREGEN] Visible chunks spawned from cache: ", active_chunks.size());
            }

            set_process(false);
            return;
        }
    }

    if (!world_fully_saved) {
        UtilityFunctions::print("[PREGEN] World not found on disk — generating new world for seed ", seed);
    } else {
        UtilityFunctions::print("[PREGEN] Biome parameters changed — regenerating world for seed ", seed);
    }

    if (is_editor_mode) {
        UtilityFunctions::print("[PREGEN] Editor mode — generating visible area only (hysteresis_chunks=", hysteresis_chunks, ")");
        
        Vector3 editor_pos = get_player_position();
        if (editor_pos == Vector3()) {
            editor_pos = get_global_position();
            UtilityFunctions::print("[PREGEN] Player position not available → using node global position");
        }
        
        int total_chunks_needed = (hysteresis_chunks * 2 + 1) * (hysteresis_chunks * 2 + 1);
        int max_iterations = total_chunks_needed / 5 + 1;
        
        UtilityFunctions::print("[PREGEN] Editor: generating ", total_chunks_needed, " chunks in ", max_iterations, " iterations");
        
        for (int i = 0; i < max_iterations && active_chunks.size() < total_chunks_needed; ++i) {
            update_chunks(editor_pos);
        }
        
        UtilityFunctions::print("[PREGEN] Editor: visible area generated — ", active_chunks.size(), " chunks active");
        
        world_pregenerated = true;
        set_process(false);
        return;
    }
    
    UtilityFunctions::print("[PREGEN] Runtime: Full world generation (radius=", pregenerate_radius, ")");

    Vector2i center = world_to_chunk_coords(player_pos.x, player_pos.z);
    pregen_queue.clear();
    pregen_processed = 0;

    for (int layer = 0; layer <= pregenerate_radius; ++layer) {
        if (layer == 0) {
            pregen_queue.push_back(center);
            continue;
        }
        for (int dx = -layer; dx <= layer; ++dx)
            pregen_queue.push_back({center.x + dx, center.y - layer});
        for (int dz = -layer + 1; dz <= layer; ++dz)
            pregen_queue.push_back({center.x + layer, center.y + dz});
        for (int dx = layer - 1; dx >= -layer; --dx)
            pregen_queue.push_back({center.x + dx, center.y + layer});
        for (int dz = layer - 1; dz >= -layer + 1; --dz)
            pregen_queue.push_back({center.x - layer, center.y + dz});
    }

    pregen_total = pregen_queue.size();

    if (!pregen_queue.is_empty()) {
        Vector2i fc = pregen_queue.front()->get();
        pregen_queue.pop_front();
        _pregen_process_chunk(fc);
        pregen_processed++;
    }

    UtilityFunctions::print("[PREGEN] Queued generation started: ", pregen_total, " chunks");
    set_process(true);
}

void VividTerrainManager::_pregen_process_chunk(const Vector2i &coords) {
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        if (heightmap_cache.has(coords)) return;
    }
    
    if (!biome_data.is_valid()) return;
    
    // FIX #7: Используем единую функцию generate_chunk_data с sync_chunk_edges
    PackedFloat32Array data = generate_chunk_data(coords);
    
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        heightmap_cache[coords] = data;
        heightmap_cache_lru.push_back(coords);
    }
    
    _evict_old_cache_entries();
    
    if (save_system) {
        enqueue_save_job(coords, data);
    }
    
    UtilityFunctions::print("[PREGEN] Processing chunk (", coords.x, ",", coords.y, ") [", pregen_processed, "/", pregen_total, "]");
}

void VividTerrainManager::_evict_old_cache_entries() {
    std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
    
    if (heightmap_cache.size() <= MAX_CACHE_SIZE) return;
    
    int to_evict = heightmap_cache.size() - MAX_CACHE_SIZE;
    UtilityFunctions::print("[CACHE-EVICT] Cache size ", heightmap_cache.size(), " exceeds MAX ", 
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
    
    UtilityFunctions::print("[CACHE-EVICT] Eviction complete — cache size now ", heightmap_cache.size());
}

void VividTerrainManager::reconfigure_all_chunks() {
    UtilityFunctions::print("[RECONFIG] reconfigure_all_chunks() — chunk_size=", chunk_size, " voxel_grid_resolution=", voxel_grid_resolution);
    
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        heightmap_cache.clear();
        edge_height_cache.clear();
    }
    
    _clear_all_chunks();
    
    world_pregenerated = false;
    world_loaded_from_disk = false;
    last_player_chunk = Vector2i(999999, 999999);
    
    if (is_editor_mode) {
        call_deferred("force_editor_refresh");
    } else {
        Vector3 pos = get_player_position();
        if (pos == Vector3()) {
            pos = Vector3(0, 20, 0);
        }
        pregenerate_world(pos);
    }
    
    notify_property_list_changed();
}

String VividTerrainManager::get_world_dir() const {
    if (save_system) {
        return save_system->get_world_dir(seed);
    }
    return String("user://terrain_cache/world_") + String::num_int64(seed) + String("/");
}

String VividTerrainManager::get_chunks_dir() const {
    if (save_system) {
        return save_system->get_chunks_dir(seed);
    }
    return get_world_dir() + String("chunks/");
}

void VividTerrainManager::ensure_world_directory() {
    if (save_system) {
        return;
    }
    
    String world_dir = get_world_dir();
    String chunks_dir = get_chunks_dir();
    
    if (!DirAccess::dir_exists_absolute(world_dir)) {
        DirAccess::make_dir_recursive_absolute(world_dir);
    }
    if (!DirAccess::dir_exists_absolute(chunks_dir)) {
        DirAccess::make_dir_recursive_absolute(chunks_dir);
    }
}

bool VividTerrainManager::save_chunk_to_disk(const Vector2i &coords, const PackedFloat32Array &data) {
    if (save_system) {
        return save_system->save_chunk(seed, coords, data);
    }
    String file_path = get_chunks_dir() + String("chunk_") + 
        String::num_int64(coords.x) + String("_") + String::num_int64(coords.y) + String(".bin");
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::WRITE);
    if (file.is_null() || file->get_error() != OK) return false;
    
    for (int i = 0; i < data.size(); i++) {
        file->store_float(data[i]);
    }
    file->close();
    return true;
}

bool VividTerrainManager::load_chunk_from_disk(const Vector2i &coords, PackedFloat32Array &out_data) {
    if (save_system) {
        return save_system->load_chunk(seed, coords, out_data);
    }
    String file_path = get_chunks_dir() + String("chunk_") + 
        String::num_int64(coords.x) + String("_") + String::num_int64(coords.y) + String(".bin");
    
    if (!FileAccess::file_exists(file_path)) return false;
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
    if (file.is_null() || file->get_error() != OK) return false;
    
    int expected_size = (chunk_size + 1) * (chunk_size + 1);
    out_data.resize(expected_size);
    for (int i = 0; i < expected_size; i++) {
        out_data.set(i, file->get_float());
    }
    file->close();
    return out_data.size() == expected_size;
}

bool VividTerrainManager::save_world_metadata() {
    if (save_system) {
        return save_system->save_world_metadata(seed, biome_data, pregenerate_radius, heightmap_cache);
    }
    String meta_path = get_world_dir() + String("metadata.txt");
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::WRITE);
    if (file.is_null() || file->get_error() != OK) return false;
    
    file->store_line(String("seed=") + String::num_int64(seed));
    file->store_line(String("chunk_size=") + String::num_int64(chunk_size));
    file->store_line(String("pregenerate_radius=") + String::num_int64(pregenerate_radius));
    file->store_line(String("version=1"));
    
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        for (const auto& pair : heightmap_cache) {
            file->store_line(String("chunk=") + String::num_int64(pair.key.x) + String(",") + String::num_int64(pair.key.y));
        }
    }
    
    file->close();
    return true;
}

bool VividTerrainManager::load_world_metadata() {
    if (save_system) {
        Dictionary meta;
        if (!save_system->load_world_metadata(seed, meta)) return false;
        
        int loaded = save_system->load_all_chunks(seed, heightmap_cache);
        return loaded > 0;
    }
    String meta_path = get_world_dir() + String("metadata.txt");
    
    if (!FileAccess::file_exists(meta_path)) return false;
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null() || file->get_error() != OK) return false;
    
    int saved_seed = -1;
    int saved_chunk_size = -1;
    int loaded_count = 0;
    int full_res = chunk_size + 1;
    
    while (!file->eof_reached()) {
        String line = file->get_line();
        if (line.is_empty()) continue;
        
        if (line.begins_with("seed=")) {
            saved_seed = line.substr(5).to_int();
        } else if (line.begins_with("chunk_size=")) {
            saved_chunk_size = line.substr(11).to_int();
        } else if (line.begins_with("chunk=")) {
            String coords_str = line.substr(6);
            int comma_pos = coords_str.find(",");
            if (comma_pos >= 0) {
                int cx = coords_str.substr(0, comma_pos).to_int();
                int cz = coords_str.substr(comma_pos + 1).to_int();
                Vector2i coords(cx, cz);
                
                PackedFloat32Array data;
                if (load_chunk_from_disk(coords, data) && data.size() == full_res * full_res) {
                    std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
                    heightmap_cache[coords] = data;
                    loaded_count++;
                }
            }
        }
    }
    file->close();
    
    if (saved_seed != seed || saved_chunk_size != chunk_size) {
        UtilityFunctions::print("[LOAD] World mismatch (saved seed=", saved_seed, " current=", seed, "). Regenerating.");
        return false;
    }
    
    return loaded_count > 0;
}

Vector2i VividTerrainManager::world_to_chunk_coords(float world_x, float world_z) {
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

bool VividTerrainManager::is_chunk_visible(int chunk_x, int chunk_z, int player_chunk_x, int player_chunk_z) {
    int dx = abs(chunk_x - player_chunk_x);
    int dz = abs(chunk_z - player_chunk_z);
    
    int despawn_radius = is_editor_mode ? (hysteresis_chunks + 2) : (render_distance + 1);
    
    return (dx <= despawn_radius && dz <= despawn_radius);
}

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
    
    UtilityFunctions::print("[SEED] Switching seed (", old_seed, " → ", new_seed, ") — old world stays on disk forever");
    
    seed = p_seed;
    _current_seed = new_seed;
    
    _reset_terrain_for_new_seed(new_seed);
}

void VividTerrainManager::set_render_distance(int distance) {
    if (render_distance == distance) return;
    
    UtilityFunctions::print("[EDITOR] Property changed. render_distance: ", distance);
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
    world_pregenerated = false;
    world_loaded_from_disk = false;
    last_player_chunk = Vector2i(999999, 999999);
    
    if (is_editor_mode) {
        call_deferred("start_generation");
    }
    notify_property_list_changed();
}

void VividTerrainManager::set_chunk_size(float size) {
    int new_size = (int)size;
    if (chunk_size == new_size) return;
    
    UtilityFunctions::print("[EDITOR] Property changed. chunk_size: ", new_size);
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
        UtilityFunctions::print("[BIOME] Deferred update skipped (setup in progress)");
        return;
    }
    
    if (save_system && biome_data.is_valid()) {
        if (save_system->validate_biome_compatibility(seed, biome_data)) {
            UtilityFunctions::print("[BIOME] Deferred update — biome_hash MATCHES saved → no invalidation needed");
            return;
        }
        
        UtilityFunctions::print("[BIOME] Biome hash CHANGED → deleting world folder (seed ", seed, ")");
        save_system->delete_world_folder(seed);
    }
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        heightmap_cache.clear();
    }
    {
        std::lock_guard<std::mutex> elock(edge_cache_mutex);
        edge_height_cache.clear();
    }
    world_pregenerated = false;
    world_loaded_from_disk = false;
    
    Vector3 pos = get_player_position();
    if (pos == Vector3()) {
        pos = Vector3(0, 20, 0);
    }
    UtilityFunctions::print("[BIOME] Starting new pregeneration for seed ", seed);
    call_deferred("pregenerate_world", pos);
    
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            chunk->generate_chunk_optimized();
        }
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
    
    UtilityFunctions::print("[EDITOR] Property changed. hysteresis_chunks: ", new_val);
    hysteresis_chunks = new_val;
    
    if (is_editor_mode) {
        call_deferred("force_editor_refresh");
    }
    notify_property_list_changed();
}

int VividTerrainManager::calculate_lod_level(float distance) {
    float lod0_range = chunk_size * (2.0f + lod_threshold * 3.0f);
    if (distance <= lod0_range) return 0;
    float max_dist = render_distance * chunk_size;
    if (distance >= max_dist) return lod_levels - 1;
    float normalized = (distance - lod0_range) / (max_dist - lod0_range);
    if (normalized < 0.0f) normalized = 0.0f;
    if (normalized > 1.0f) normalized = 1.0f;
    float exponent = 1.0f / (0.5f + lod_threshold);
    float adjusted = std::pow(normalized, exponent);
    int level = (int)(adjusted * (lod_levels - 1));
    if (level < 0) level = 0;
    if (level > lod_levels - 1) level = lod_levels - 1;
    return level;
}

Vector3 VividTerrainManager::get_player_position() const {
    if (is_editor_mode) {
        return Vector3(0, 0, 0);
    }
    
    if (Node3D *player = Object::cast_to<Node3D>(get_node_or_null(player_node_path))) {
        if (player->is_inside_tree()) {
            Vector3 pos = player->get_global_position();
            const_cast<VividTerrainManager*>(this)->last_valid_player_position = pos;
            return pos;
        }
    }
    
    if (Viewport *vp = get_viewport()) {
        if (Camera3D *cam = vp->get_camera_3d()) {
            if (cam->is_inside_tree()) {
                Vector3 pos = cam->get_global_position();
                const_cast<VividTerrainManager*>(this)->last_valid_player_position = pos;
                return pos;
            }
        }
    }
    
    if (last_valid_player_position != Vector3()) {
        return last_valid_player_position;
    }
    
    return Vector3(0, 20, 0);
}

int VividTerrainManager::get_lod_stride(int lod_level) {
    switch (lod_level) { case 0: return 1; case 1: return 2; default: return 1; }
}

void VividTerrainManager::_bind_methods() {
    ClassDB::bind_method(D_METHOD("pregenerate_world", "center_position"), &VividTerrainManager::pregenerate_world);
    ClassDB::bind_method(D_METHOD("spawn_all_cached_chunks"), &VividTerrainManager::spawn_all_cached_chunks);
    ClassDB::bind_method(D_METHOD("_spawn_batch"), &VividTerrainManager::_spawn_batch);
    
    ClassDB::bind_method(D_METHOD("_clear_all_chunks"), &VividTerrainManager::_clear_all_chunks);
    ClassDB::bind_method(D_METHOD("_reset_terrain_for_new_seed", "new_seed"), &VividTerrainManager::_reset_terrain_for_new_seed);
    
    ClassDB::bind_method(D_METHOD("set_biome_data", "p_data"), &VividTerrainManager::set_biome_data);
    ClassDB::bind_method(D_METHOD("get_biome_data"), &VividTerrainManager::get_biome_data);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "biome_data", PROPERTY_HINT_RESOURCE_TYPE, "VividBiomeData"), "set_biome_data", "get_biome_data");
    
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
    
    ClassDB::bind_method(D_METHOD("set_lod_levels", "levels"), &VividTerrainManager::set_lod_levels);
    ClassDB::bind_method(D_METHOD("get_lod_levels"), &VividTerrainManager::get_lod_levels);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "lod_levels", PROPERTY_HINT_RANGE, "1,4,1"), "set_lod_levels", "get_lod_levels");
    
    ClassDB::bind_method(D_METHOD("set_lod_threshold", "threshold"), &VividTerrainManager::set_lod_threshold);
    ClassDB::bind_method(D_METHOD("get_lod_threshold"), &VividTerrainManager::get_lod_threshold);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lod_threshold", PROPERTY_HINT_RANGE, "0.1,1.0,0.1"), "set_lod_threshold", "get_lod_threshold");
    
    ClassDB::bind_method(D_METHOD("_on_update_timer_timeout"), &VividTerrainManager::_on_update_timer_timeout);
    ClassDB::bind_method(D_METHOD("_on_biome_data_changed"), &VividTerrainManager::_on_biome_data_changed);
    ClassDB::bind_method(D_METHOD("_do_deferred_update"), &VividTerrainManager::_do_deferred_update);
    ClassDB::bind_method(D_METHOD("start_generation"), &VividTerrainManager::start_generation);
    ClassDB::bind_method(D_METHOD("_log_chunk_spawned", "chunk_pos"), &VividTerrainManager::_log_chunk_spawned);
    ClassDB::bind_method(D_METHOD("_on_noise_changed"), &VividTerrainManager::_on_noise_changed);
    ClassDB::bind_method(D_METHOD("_connect_biome_signals"), &VividTerrainManager::_connect_biome_signals);
    ClassDB::bind_method(D_METHOD("get_player_position"), &VividTerrainManager::get_player_position);
    ClassDB::bind_method(D_METHOD("force_editor_refresh"), &VividTerrainManager::force_editor_refresh);
    ClassDB::bind_method(D_METHOD("update_streaming", "current_chunk"), &VividTerrainManager::update_streaming);
    ClassDB::bind_method(D_METHOD("generate_chunk_data", "coords"), &VividTerrainManager::generate_chunk_data);
    ClassDB::bind_method(D_METHOD("reconfigure_all_chunks"), &VividTerrainManager::reconfigure_all_chunks);
    
    ClassDB::bind_method(D_METHOD("queue_voxelize_chunk", "coords"), &VividTerrainManager::queue_voxelize_chunk);
}

void VividTerrainManager::set_use_voxel_mode(bool p_enabled) {
    if (use_voxel_mode == p_enabled) return;
    
    use_voxel_mode = p_enabled;
    UtilityFunctions::print("[VOXEL] Voxel mode set to: ", use_voxel_mode ? "ENABLED" : "DISABLED");
    
    if (use_voxel_mode && !is_editor_mode) {
        UtilityFunctions::print("[VOXEL] Queueing all active chunks for voxelization...");
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
            queue_voxelize_chunk(pair.key);
        }
    }
}

void VividTerrainManager::enqueue_save_job(const Vector2i &coords, const PackedFloat32Array &data) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    DeferredJob job;
    job.type = DeferredJob::SAVE_CHUNK;
    job.coords = coords;
    job.height_data = data;
    deferred_job_queue.push_back(job);
}

void VividTerrainManager::enqueue_cleanup_job(const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    DeferredJob job;
    job.type = DeferredJob::CLEANUP_CHUNK;
    job.coords = coords;
    deferred_job_queue.push_back(job);
}

void VividTerrainManager::process_deferred_jobs() {
    int processed = 0;
    // FIX #16: Забираем все jobs за одну блокировку
    List<DeferredJob> local_jobs;
    {
        std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
        while (!deferred_job_queue.is_empty() && processed < MAX_DEFERRED_JOBS_PER_FRAME) {
            local_jobs.push_back(deferred_job_queue.front()->get());
            deferred_job_queue.pop_front();
            processed++;
        }
    }
    
    // Обрабатываем без блокировки
    for (List<DeferredJob>::Element *E = local_jobs.front(); E; E = E->next()) {
        const DeferredJob &job = E->get();
        switch (job.type) {
            case DeferredJob::SAVE_CHUNK:
                if (save_system) {
                    save_system->save_chunk(seed, job.coords, job.height_data);
                }
                break;
            case DeferredJob::CLEANUP_CHUNK:
                break;
        }
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): process_voxelization_queue
// Throttled per-frame dispatch of voxelization tasks.
// Limits to MAX_VOXELIZE_PER_FRAME (3) tasks dispatched per frame to prevent
// frame-time spikes from batch voxelization.
// ========================================================================

void VividTerrainManager::process_voxelization_queue() {
    if (!use_voxel_mode || is_editor_mode) return;
    
    int dispatched = 0;
    while (dispatched < MAX_VOXELIZE_PER_FRAME) {
        Vector2i coords;
        bool has_item = false;
        
        {
            std::lock_guard<std::mutex> lock(voxelization_queue_mutex);
            if (voxelization_queue.is_empty()) break;
            coords = voxelization_queue.front()->get();
            voxelization_queue.pop_front();
            has_item = true;
        }
        
        if (!has_item) break;
        
        // Dispatch the actual voxelization task
        VividTerrainChunk *chunk = nullptr;
        if (active_chunks.has(coords)) {
            chunk = active_chunks[coords];
        }
        if (!chunk) { dispatched++; continue; }
        
        // FIX #10: RAII — unique_ptr with custom deleter
        std::unique_ptr<VoxelizationTaskData, void(*)(VoxelizationTaskData*)> task_data(
            memnew(VoxelizationTaskData),
            [](VoxelizationTaskData* p) { memdelete(p); }
        );
        task_data->manager_id = get_instance_id();
        task_data->chunk_id = chunk->get_instance_id();
        task_data->coords = coords;
        
        WorkerThreadPool::get_singleton()->add_native_task(
            _voxelize_chunk_task,
            task_data.release(),
            true
        );
        
        dispatched++;
    }
}

void VividTerrainManager::queue_voxelize_chunk(const Vector2i &coords) {
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Use dedup flags instead of iterating queue
    // O(1) check instead of O(n) scan
    {
        std::lock_guard<std::mutex> lock(dedup_mutex);
        if (is_queued_for_voxelize.has(coords) && is_queued_for_voxelize[coords]) {
            return; // Already queued
        }
        is_queued_for_voxelize[coords] = true;
    }
    
    // PROFESSIONAL NOTE: Just add to queue — process_voxelization_queue() handles dispatch
    // Do NOT immediately dispatch here — that defeats the purpose of throttling
    {
        std::lock_guard<std::mutex> lock(voxelization_queue_mutex);
        voxelization_queue.push_back(coords);
    }
}

void VividTerrainManager::_voxelize_chunk_task(void *p_userdata) {
    VoxelizationTaskData *task_data = static_cast<VoxelizationTaskData*>(p_userdata);
    
    // FIX #25: Проверяем is_queued_for_deletion менеджера
    VividTerrainManager *manager = Object::cast_to<VividTerrainManager>(
        ObjectDB::get_instance(task_data->manager_id)
    );
    
    if (!manager || manager->is_queued_for_deletion() || !manager->is_inside_tree()) {
        memdelete(task_data);
        return;
    }
    
    // FIX #3: Используем chunk_id для thread-safe доступа к chunk
    VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(
        ObjectDB::get_instance(task_data->chunk_id)
    );
    
    if (!chunk || chunk->is_queued_for_deletion() || !chunk->is_inside_tree()) {
        memdelete(task_data);
        return;
    }
    
    PackedFloat32Array height_data = chunk->get_cached_heightmap();
    int full_res = manager->chunk_size + 1;
    
    if (height_data.size() != full_res * full_res) {
        memdelete(task_data);
        return;
    }
    
    VividSparseVoxelChunk *voxel_chunk = chunk->get_or_create_sparse_voxel_chunk();
    if (!voxel_chunk) {
        memdelete(task_data);
        return;
    }
    
    voxel_chunk->set_chunk_coords(task_data->coords);
    voxel_chunk->set_chunk_size(manager->chunk_size);
    voxel_chunk->set_biome_data(manager->biome_data);
    voxel_chunk->set_heightmap_data(height_data);
    
    voxel_chunk->generate_sparse_voxels_from_heightmap();
    voxel_chunk->generate_voxel_mesh();
    
    {
        std::lock_guard<std::mutex> lock(manager->voxelization_queue_mutex);
        manager->voxelization_queue.erase(task_data->coords);
    }
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Clear dedup flag
    {
        std::lock_guard<std::mutex> lock(manager->dedup_mutex);
        manager->is_queued_for_voxelize.erase(task_data->coords);
    }
    
    UtilityFunctions::print("[VOXEL] Chunk ", task_data->coords, " voxelized successfully");
    
    memdelete(task_data);
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): Progressive Voxel Refinement
// LOD Upgrade Queue — processes up to MAX_LOD_UPGRADE_PER_FRAME chunks
// that need to be upgraded from low LOD to higher quality.
// ========================================================================

void VividTerrainManager::queue_lod_upgrade(const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(lod_upgrade_queue_mutex);
    
    // Don't duplicate
    for (const Vector2i &queued : lod_upgrade_queue) {
        if (queued == coords) return;
    }
    
    lod_upgrade_queue.push_back(coords);
}

void VividTerrainManager::process_lod_upgrade_queue() {
    if (!use_voxel_mode || is_editor_mode) return;
    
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
        
        // Find the chunk
        VividTerrainChunk *chunk = nullptr;
        if (active_chunks.has(coords)) {
            chunk = active_chunks[coords];
        }
        if (!chunk) { upgraded++; continue; }
        
        VividSparseVoxelChunk *voxel_chunk = chunk->sparse_voxel_chunk;
        if (!voxel_chunk) { upgraded++; continue; }
        
        // Only upgrade if still at low LOD
        if (!voxel_chunk->needs_lod_upgrade()) { upgraded++; continue; }
        
        // FIX #10: RAII — unique_ptr with custom deleter
        std::unique_ptr<LodUpgradeTaskData, void(*)(LodUpgradeTaskData*)> task_data(
            memnew(LodUpgradeTaskData),
            [](LodUpgradeTaskData* p) { memdelete(p); }
        );
        task_data->manager_id = get_instance_id();
        task_data->chunk_id = chunk->get_instance_id();
        task_data->coords = coords;
        
        WorkerThreadPool::get_singleton()->add_native_task(
            _lod_upgrade_task,
            task_data.release(),
            true
        );
        
        upgraded++;
    }
}

void VividTerrainManager::_lod_upgrade_task(void *p_userdata) {
    LodUpgradeTaskData *task_data = static_cast<LodUpgradeTaskData*>(p_userdata);
    
    // Safety checks
    VividTerrainManager *manager = Object::cast_to<VividTerrainManager>(
        ObjectDB::get_instance(task_data->manager_id)
    );
    
    if (!manager || manager->is_queued_for_deletion() || !manager->is_inside_tree()) {
        memdelete(task_data);
        return;
    }
    
    VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(
        ObjectDB::get_instance(task_data->chunk_id)
    );
    
    if (!chunk || chunk->is_queued_for_deletion() || !chunk->is_inside_tree()) {
        memdelete(task_data);
        return;
    }
    
    VividSparseVoxelChunk *voxel_chunk = chunk->sparse_voxel_chunk;
    if (!voxel_chunk || !voxel_chunk->needs_lod_upgrade()) {
        memdelete(task_data);
        return;
    }
    
    // Perform the LOD upgrade (runs in background thread)
    // _upgrade_voxel_lod internally calls generate_voxel_mesh_at_lod
    // which handles all the mesh generation with proper LOD
    voxel_chunk->call_deferred("_upgrade_voxel_lod");
    
    UtilityFunctions::print("[LOD-UPGRADE] Chunk ", task_data->coords, " queued for LOD upgrade");
    
    memdelete(task_data);
}
