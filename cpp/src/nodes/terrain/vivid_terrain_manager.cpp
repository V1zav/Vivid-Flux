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
#include "../../data/resources/vivid_biome_data.h"

using namespace godot;

VividTerrainManager::VividTerrainManager() {
    // PROFESSIONAL NOTE: save_system создаётся в конструкторе, but add_child ПОЗЖЕ (в _ready)
    // Это гарантирует, что объект существует до любого call_deferred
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
    if (update_timer) update_timer->start();
}

VividTerrainManager::~VividTerrainManager() {}

void VividTerrainManager::_process(double delta) {
    // PROFESSIONAL NOTE: Обработка очереди предгенерации
    if (!pregen_queue.is_empty() && !Engine::get_singleton()->is_editor_hint()) {
        int processed_this_frame = 0;
        while (!pregen_queue.is_empty() && processed_this_frame < CHUNKS_PER_FRAME) {
            Vector2i coords = pregen_queue.front()->get();
            pregen_queue.pop_front();
            _pregen_process_chunk(coords);
            pregen_processed++;
            processed_this_frame++;
        }
        
        // PROFESSIONAL NOTE: Если очередь пуста — сохраняем метаданные и выключаемся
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
    
    VividTerrainChunk::process_generation_queue();
    process_background_queue();
    update_collisions();
}

void VividTerrainManager::process_background_queue() {
    int finalized = 0;
    while (finalized < MAX_FINALIZE_PER_FRAME) {
        std::lock_guard<std::mutex> lock(VividTerrainChunk::background_queue_mutex);
        if (VividTerrainChunk::background_generation_queue.is_empty()) break;
        VividTerrainChunk::ChunkGenerationData data = VividTerrainChunk::background_generation_queue.front()->get();
        VividTerrainChunk::background_generation_queue.pop_front();
        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(data.chunk_id));
        if (!chunk || chunk->is_queued_for_deletion() || chunk->abort_generation || !chunk->is_inside_tree()) {
            UtilityFunctions::print("[TERRAIN] Chunk invalid/aborted, skipping finalize");
            continue;
        }
        if (chunk->generation_state.load() != VividTerrainChunk::DATA_READY) continue;
        UtilityFunctions::print("[TERRAIN] Finalizing chunk ", chunk->get_chunk_coords());
        chunk->finalize_chunk_mesh(data);
        // Сохраняем рёбра в кэш для синхронизации с соседями
        if (data.edge_heights.valid) {
            std::lock_guard<std::mutex> elock(edge_cache_mutex);
            edge_height_cache[chunk->get_chunk_coords()] = data.edge_heights;
            UtilityFunctions::print("[SEAM] Chunk ", chunk->get_chunk_coords(), " edges cached");
        }
        finalized++;
    }
}

void VividTerrainManager::update_collisions() {
    Vector3 player_pos = get_player_position();
    if (player_pos == Vector3()) return;
    const float radius_sq = (collision_radius_chunks * chunk_size) * (collision_radius_chunks * chunk_size);
    const float hyst_sq = (hysteresis_chunks * chunk_size) * (hysteresis_chunks * chunk_size);
    int processed = 0;
    for (const auto& p : active_chunks) {
        if (processed >= MAX_COLLISION_PER_FRAME) break;
        VividTerrainChunk* chunk = p.value;
        if (!chunk) continue;
        if (chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;
        if (chunk->get_lod_level() != 0) {
            if (chunk->has_collision_node()) { chunk->remove_collision(); processed++; }
            continue;
        }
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

VividTerrainChunk* VividTerrainManager::get_unused_chunk() {
    if (unused_chunks.is_empty()) return nullptr;
    VividTerrainChunk *chunk = unused_chunks.front()->get();
    unused_chunks.pop_front();
    return chunk;
}

void VividTerrainManager::return_chunk_to_pool(VividTerrainChunk *chunk) {
    if (chunk) {
        chunk->abort_generation = true;
        chunk->is_generating = false;
        chunk->hide();
        unused_chunks.push_back(chunk);
    }
}

// ========================================================================
// PROFESSIONAL NOTE: _ready() вызывается ПОСЛЕ полной сборки дерева сцены
// Это самый безопасный момент для add_child(save_system) и запуска предгенерации
// Порядок: Constructor → NOTIFICATION_ENTER_TREE → NOTIFICATION_READY → _ready()
// ========================================================================
void VividTerrainManager::_ready() {
    UtilityFunctions::print("[TERRAIN] _ready() called");

    is_editor_mode = Engine::get_singleton()->is_editor_hint();

    if (is_editor_mode) {
        UtilityFunctions::print("[TERRAIN] Editor mode → instant chunk generation");
        Vector3 editor_pos = get_global_position();
        int total_chunks_needed = (hysteresis_chunks * 2 + 1) * (hysteresis_chunks * 2 + 1);
        int max_iterations = total_chunks_needed / 5 + 1;
        for (int i = 0; i < max_iterations && active_chunks.size() < total_chunks_needed; ++i) {
            update_chunks(editor_pos);
        }
        UtilityFunctions::print("[TERRAIN] Editor chunks spawned: ", active_chunks.size());
        return;
    }

    // ────────────────────────────────────────────────────────────────
    // PROFESSIONAL NOTE: Runtime-ветка — save_system гарантированно != null (создан в конструкторе)
    // ────────────────────────────────────────────────────────────────
    UtilityFunctions::print("[TERRAIN] Runtime mode");

    if (!save_system->is_inside_tree()) {
        add_child(save_system);
        UtilityFunctions::print("[TERRAIN] _ready → save_system added to tree");
    }

    Vector3 start_pos = get_player_position();
    if (start_pos == Vector3()) {
        start_pos = Vector3(0, 20, 0);
        UtilityFunctions::print("[TERRAIN] Player position not available yet → using fallback (0,20,0)");
    }

    if (biome_data.is_valid() && !world_pregeneration_scheduled) {
        world_pregeneration_scheduled = true;
        UtilityFunctions::print("[TERRAIN] _ready → scheduling pregenerate_world from pos: ", start_pos);
        call_deferred("pregenerate_world", start_pos);
    } else if (!biome_data.is_valid()) {
        UtilityFunctions::printerr("[TERRAIN] ERROR: biome_data is NULL → pregeneration skipped");
    }

    UtilityFunctions::print("[TERRAIN] _ready → scheduling start_generation()");
    call_deferred("start_generation");
}

void VividTerrainManager::_notification(int p_what) {
    if (p_what == NOTIFICATION_POST_ENTER_TREE) {
        _connect_biome_signals();
    }
}

void VividTerrainManager::_connect_biome_signals() {
    if (biome_data.is_null()) return;
    
    // PROFESSIONAL NOTE: Защита от повторного подключения — disconnect first, then connect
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
    Vector3 player_pos = get_player_position();
    if (player_pos == Vector3()) return;
    Vector2i player_chunk = world_to_chunk_coords(player_pos.x, player_pos.z);
    last_player_chunk = player_chunk;
    update_chunks(player_pos);
    notify_property_list_changed();
}

void VividTerrainManager::update_chunks(const Vector3 &player_position) {
    Vector2i current = world_to_chunk_coords(player_position.x, player_position.z);
    int radius = is_editor_mode ? hysteresis_chunks : render_distance;

    if (current == last_player_chunk) return;
    last_player_chunk = current;

    UtilityFunctions::print("[CHUNK-DEBUG] update_chunks center=", current, " radius=", radius, " (editor=", is_editor_mode, ")");

    int chunks_created_this_frame = 0;
    const int MAX_SPAWN_PER_FRAME = 5;

    for (int z = -radius; z <= radius; z++) {
        for (int x = -radius; x <= radius; x++) {
            Vector2i coords(current.x + x, current.y + z);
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
                        if (!chunk->is_generating) {
                            chunk->is_generating = true;
                            VividTerrainChunk::generation_queue.push_back(chunk);
                        }
                    }
                }
            }
        }
    }

    List<Vector2i> chunks_to_remove;
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        if (!is_chunk_visible(pair.key.x, pair.key.y, current.x, current.y)) {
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
    chunk->set_chunk_size((int)chunk_size);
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

    // Передаём данные из глобального кэша в чанк (если есть)
    Vector2i coords(x, z);
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        bool has_cache = heightmap_cache.has(coords);
        UtilityFunctions::print("[CHUNK-DEBUG] spawn_chunk(", x, ",", z, "): heightmap_cache.has(", coords, ") = ", has_cache ? "YES" : "NO", " (cache size=", heightmap_cache.size(), ")");
        if (has_cache) {
            chunk->set_cached_heightmap(heightmap_cache[coords]);
            UtilityFunctions::print("[CHUNK-DEBUG] spawn_chunk(", x, ",", z, "): cached_heightmap SET, size=", heightmap_cache[coords].size());
        } else {
            UtilityFunctions::print("[CHUNK-DEBUG] spawn_chunk(", x, ",", z, "): NO cached data, will need full generation");
        }
    }

    chunk->abort_generation = false;
    chunk->is_generating = false;
    chunk->show();
    add_child(chunk);
    active_chunks[Vector2i(x, z)] = chunk;
    chunk->set_position(Vector3(static_cast<float>(x) * chunk_size, 0.0f, static_cast<float>(z) * chunk_size));
    UtilityFunctions::print("[LOD] Chunk ", Vector2i(x, z), " distance=", dist, " -> level ", lod, " (threshold=", lod_threshold, ")");
    chunk->generate_chunk_optimized();
}

void VividTerrainManager::_log_chunk_spawned(const Vector3 &chunk_pos) {}

// ========================================================================
// PROFESSIONAL NOTE: force_editor_refresh — принудительное обновление редактора
//
// Критично для Editor mode:
// - После загрузки полного мира с диска или завершения генерации,
//   старые чанки (MeshInstance3D) остаются в сцене и мешают отображению.
// - Этот метод очищает active_chunks, удаляет старые ноды из сцены,
//   сбрасывает last_player_chunk и пересоздаёт видимые чанки из кэша.
// - Вызывается через call_deferred после world_pregenerated = true
//   или после disk-load в Editor mode.
// ========================================================================

void VividTerrainManager::force_editor_refresh() {
    if (!is_editor_mode) return;

    UtilityFunctions::print("[EDITOR] force_editor_refresh()");

    last_player_chunk = Vector2i(999999, 999999);   // сброс центра

    // НЕ очищаем active_chunks полностью — только помечаем на обновление
    notify_property_list_changed();
    update_configuration_warnings();

    // Откладываем обновление, чтобы камера успела стабилизироваться
    call_deferred("update_chunks", get_player_position());
}

void VividTerrainManager::_generate_chunk_task(void *p_userdata) {
    ObjectID *id_ptr = (ObjectID*)p_userdata;
    ObjectID id = *id_ptr;
    memdelete(id_ptr);
    if (!ObjectDB::get_instance(id)) return;
    VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(id));
    if (!chunk || chunk->is_queued_for_deletion() || chunk->abort_generation) return;
    Ref<ArrayMesh> mesh = chunk->create_chunk_mesh_optimized();
    if (mesh.is_valid()) {
        Object *final_check = ObjectDB::get_instance(id);
        if (final_check && !final_check->is_queued_for_deletion()) {
            Callable(final_check, "_finalize_chunk_generation").call_deferred(mesh);
        }
    }
}

void VividTerrainManager::despawn_chunk(int x, int z) {
    Vector2i coords(x, z);
    if (active_chunks.has(coords)) {
        VividTerrainChunk *chunk = active_chunks[coords];
        if (chunk) {
            UtilityFunctions::print("[DESPAWN] Chunk at ", coords);
            chunk->abort_generation = true;
            chunk->is_generating = false;
            {
                std::lock_guard<std::mutex> lock(VividTerrainChunk::queue_mutex);
                VividTerrainChunk::generation_queue.erase(chunk);
            }
            {
                std::lock_guard<std::mutex> lock(VividTerrainChunk::background_queue_mutex);
                ObjectID chunk_id = static_cast<ObjectID>(chunk->get_instance_id());
                for (List<VividTerrainChunk::ChunkGenerationData>::Element *E = VividTerrainChunk::background_generation_queue.front(); E; E = E->next()) {
                    if (E->get().chunk_id == chunk_id) { VividTerrainChunk::background_generation_queue.erase(E); break; }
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

// ========================================================================
// PROFESSIONAL NOTE: ПРЕДГЕНЕРАЦИЯ МИРА — переписана с чистой if/else структурой.
//
// Логика (3 ветки):
//   1. world_pregenerated или world_loaded_from_disk → пропуск (уже готов)
//   2. try_load_existing_world() succeeded → загрузка из диска, world_loaded_from_disk = true
//   3. else → полная генерация через очередь (_pregen_process_chunk)
//
// PROFESSIONAL NOTE: try_load_existing_world() проверяет metadata.json + biome_hash.
// При biome_hash != → возвращает false → полная генерация (включая invalidation при необходимости).
// При совпадении → загружает ВСЕ чанки в heightmap_cache и возвращает true.
// ========================================================================

void VividTerrainManager::pregenerate_world(const Vector3 &player_pos) {
    // PROFESSIONAL NOTE: Защита от повторного вызова
    if (world_pregenerated || world_loaded_from_disk) {
        UtilityFunctions::print("[PREGEN] Already pregenerated/disk-loaded → skipping");
        return;
    }

    if (!save_system) {
        UtilityFunctions::printerr("[PREGEN] Save system is null!");
        return;
    }

    UtilityFunctions::print("[PREGEN] Attempting to load existing world from disk...");

    // ====================================================================
    // ВЕТКА 1: Попытка загрузить существующий мир
    // ====================================================================
    if (save_system->try_load_existing_world(seed, biome_data, heightmap_cache)) {
        // PROFESSIONAL NOTE: Мир успешно восстановлен — heightmap_cache полностью заполнен
        int chunks_loaded = heightmap_cache.size();
        UtilityFunctions::print("[PREGEN] World successfully restored from disk. Chunks in cache: ", chunks_loaded);

        world_loaded_from_disk = true;
        world_pregenerated = true;
        pregen_queue.clear();
        pregen_processed = pregen_total = 0;

        // PROFESSIONAL NOTE: Сразу заспавнить видимые чанки из кэша
        Vector3 current_pos = get_player_position();
        if (current_pos == Vector3()) {
            current_pos = Vector3(0, 20, 0);
            UtilityFunctions::print("[PREGEN] Player position not available → using fallback (0,20,0)");
        }
        update_chunks(current_pos);
        UtilityFunctions::print("[PREGEN] Visible chunks spawned from cache: ", active_chunks.size());

        if (is_editor_mode) {
            call_deferred("force_editor_refresh");
        }

        // PROFESSIONAL NOTE: Выключаем _process — очередь пуста, мир готов
        set_process(false);
        return;
    }

    // ====================================================================
    // ВЕТКА 2: Полная генерация мира
    // ====================================================================
    UtilityFunctions::print("[PREGEN] Full world generation (radius=", pregenerate_radius, ")");

    Vector2i center = world_to_chunk_coords(player_pos.x, player_pos.z);
    pregen_queue.clear();
    pregen_processed = 0;

    // PROFESSIONAL NOTE: Спиральная генерация — центр первый, затем слоями наружу
    for (int layer = 0; layer <= pregenerate_radius; ++layer) {
        if (layer == 0) {
            pregen_queue.push_back(center);
            continue;
        }
        // верх
        for (int dx = -layer; dx <= layer; ++dx)
            pregen_queue.push_back({center.x + dx, center.y - layer});
        // право
        for (int dz = -layer + 1; dz <= layer; ++dz)
            pregen_queue.push_back({center.x + layer, center.y + dz});
        // низ
        for (int dx = layer - 1; dx >= -layer; --dx)
            pregen_queue.push_back({center.x + dx, center.y + layer});
        // лево
        for (int dz = layer - 1; dz >= -layer + 1; --dz)
            pregen_queue.push_back({center.x - layer, center.y + dz});
    }

    pregen_total = pregen_queue.size();

    // PROFESSIONAL NOTE: Первый чанк сразу (центр) — быстрый старт
    if (!pregen_queue.is_empty()) {
        Vector2i fc = pregen_queue.front()->get();
        pregen_queue.pop_front();
        _pregen_process_chunk(fc);
        pregen_processed++;
    }

    UtilityFunctions::print("[PREGEN] Queued generation started: ", pregen_total, " chunks");
    set_process(true);  // PROFESSIONAL NOTE: Включаем _process для пошаговой обработки очереди
}

void VividTerrainManager::_pregen_process_chunk(const Vector2i &coords) {
    // PROFESSIONAL NOTE: Проверяем кэш
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        if (heightmap_cache.has(coords)) return;
    }
    
    if (!biome_data.is_valid()) return;
    
    // PROFESSIONAL NOTE: Генерируем высоты для чанка
    int full_res = (int)chunk_size + 1;
    PackedFloat32Array data;
    data.resize(full_res * full_res);
    float wox = (float)coords.x * chunk_size;
    float woz = (float)coords.y * chunk_size;
    for (int gz = 0; gz < full_res; gz++) {
        for (int gx = 0; gx < full_res; gx++) {
            data.set(gz * full_res + gx, biome_data->calculate_height(gx + wox, gz + woz));
        }
    }
    
    // PROFESSIONAL NOTE: Сохраняем в кэш
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        heightmap_cache[coords] = data;
    }
    
    // PROFESSIONAL NOTE: Сохраняем на диск
    if (save_system) {
        save_system->save_chunk(seed, coords, data);
    }
    
    UtilityFunctions::print("[PREGEN] Processing chunk (", coords.x, ",", coords.y, ") [", pregen_processed, "/", pregen_total, "]");
}

// ========================================================================
// PROFESSIONAL NOTE: Старые методы сохранения/загрузки — оставлены для совместимости
// Новая логика использует VividWorldSaveSystem
// ========================================================================

String VividTerrainManager::get_world_dir() const {
    if (save_system) {
        return save_system->get_world_dir(seed);
    }
    // PROFESSIONAL NOTE: Fallback для editor режима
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
        // PROFESSIONAL NOTE: save_system автоматически создаёт директории
        return;
    }
    // PROFESSIONAL NOTE: Fallback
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
    // PROFESSIONAL NOTE: Fallback — запись float по float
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
    // PROFESSIONAL NOTE: Fallback
    String file_path = get_chunks_dir() + String("chunk_") + 
        String::num_int64(coords.x) + String("_") + String::num_int64(coords.y) + String(".bin");
    
    if (!FileAccess::file_exists(file_path)) return false;
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
    if (file.is_null() || file->get_error() != OK) return false;
    
    int expected_size = ((int)chunk_size + 1) * ((int)chunk_size + 1);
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
    // PROFESSIONAL NOTE: Fallback — старый формат .txt
    String meta_path = get_world_dir() + String("metadata.txt");
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::WRITE);
    if (file.is_null() || file->get_error() != OK) return false;
    
    file->store_line(String("seed=") + String::num_int64(seed));
    file->store_line(String("chunk_size=") + String::num_int64((int)chunk_size));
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
        
        // PROFESSIONAL NOTE: Загружаем чанки в heightmap_cache
        int loaded = save_system->load_all_chunks(seed, heightmap_cache);
        return loaded > 0;
    }
    // PROFESSIONAL NOTE: Fallback — старый формат .txt
    String meta_path = get_world_dir() + String("metadata.txt");
    
    if (!FileAccess::file_exists(meta_path)) return false;
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null() || file->get_error() != OK) return false;
    
    int saved_seed = -1;
    int saved_chunk_size = -1;
    int loaded_count = 0;
    int full_res = (int)chunk_size + 1;
    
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
    
    if (saved_seed != seed || saved_chunk_size != (int)chunk_size) {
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
    return (dx <= render_distance + 1 && dz <= render_distance + 1);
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
    
    // PROFESSIONAL NOTE: Блокируем инвалидацию на время инициализации
    // apply_refraction_mode() эмитирует "changed" → _on_biome_data_changed() → invalidate
    // Без этого флага каждый запуск удаляет сохранения
    biome_setup_in_progress = true;
    
    biome_data = p_data;
    _connect_biome_signals();
    
    if (biome_data.is_valid()) { 
        biome_data->apply_refraction_mode();
        // PROFESSIONAL NOTE: НЕ вызываем _on_biome_data_changed() явно!
        // apply_refraction_mode() уже эмитирует "changed", сигнал подхватится сам.
        // Явный вызов + сигнал = двойная инвалидация.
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
    
    // PROFESSIONAL NOTE: При смене seed НЕ удаляем папку старого мира — каждый seed хранится навсегда.
    // Только очищаем in-memory кэши. Старый мир остаётся на диске для будущей загрузки.
    UtilityFunctions::print("[SEED] Switching seed (", seed, " → ", p_seed, ") — old world stays on disk");
    
    if (save_system) {
        save_system->clear_caches_for_seed(seed);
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
    world_loaded_from_disk = false;  // PROFESSIONAL NOTE: Сбрасываем флаг дисковой загрузки
    
    seed = p_seed;
    if (biome_data.is_valid()) {
        biome_data->set_master_seed(seed);
        for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
            if (pair.value) pair.value->set_biome_data(biome_data);
        }
    }
    
    // PROFESSIONAL NOTE: Запускаем предгенерацию для нового seed
    Vector3 pos = get_player_position();
    if (pos == Vector3()) {
        pos = Vector3(0, 20, 0);
    }
    UtilityFunctions::print("[SEED] Starting pregeneration for seed ", seed);
    call_deferred("pregenerate_world", pos);

    if (is_editor_mode) {
        call_deferred("force_editor_refresh");
    }
}

void VividTerrainManager::set_render_distance(int distance) { render_distance = distance; }
void VividTerrainManager::set_chunk_size(float size) { chunk_size = size; }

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
    
    // PROFESSIONAL NOTE: Пропускаем инвалидацию во время инициализации биома
    // apply_refraction_mode() эмитирует "changed" при каждой загрузке → без этого флага каждый запуск удаляет мир
    if (biome_setup_in_progress) {
        UtilityFunctions::print("[BIOME] Deferred update skipped (setup in progress)");
        return;
    }
    
    // PROFESSIONAL NOTE: Проверяем, изменился ли реально biome_hash перед инвалидацией.
    // Старая логика всегда удаляла мир при любом "changed" сигнале → каждый запуск regen.
    // Новая логика: сравниваем hash — если совпадает, пропускаем инвалидацию.
    if (save_system && biome_data.is_valid()) {
        // PROFESSIONAL NOTE: validate_biome_compatibility читает biome_params.json и сравнивает hash
        if (save_system->validate_biome_compatibility(seed, biome_data)) {
            UtilityFunctions::print("[BIOME] Deferred update — biome_hash MATCHES saved → no invalidation needed");
            // PROFESSIONAL NOTE: Hash совпадает — значит сигнал "changed" пришёл от apply_refraction_mode()
            // или другого несущественного изменения. Не инвалидируем мир.
            return;
        }
        
        // PROFESSIONAL NOTE: Hash НЕ совпадает — параметры биома реально изменились.
        // Только здесь удаляем папку мира с диска. При смене seed — НЕ удаляем.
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
    world_loaded_from_disk = false;  // PROFESSIONAL NOTE: Сбрасываем флаг дисковой загрузки
    
    // PROFESSIONAL NOTE: Запускаем новую предгенерацию
    Vector3 pos = get_player_position();
    if (pos == Vector3()) {
        pos = Vector3(0, 20, 0);
    }
    UtilityFunctions::print("[BIOME] Starting new pregeneration for seed ", seed);
    call_deferred("pregenerate_world", pos);
    
    // PROFESSIONAL NOTE: Перегенерация существующих чанков
    WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
    for (const KeyValue<Vector2i, VividTerrainChunk*> &pair : active_chunks) {
        VividTerrainChunk *chunk = pair.value;
        if (chunk) {
            if (pool) {
                ObjectID *id_ptr = memnew(ObjectID(chunk->get_instance_id()));
                pool->add_native_task(&VividTerrainManager::_generate_chunk_task, id_ptr, false, "TerrainUpdate");
            } else {
                chunk->generate_chunk_optimized();
            }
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
    hysteresis_chunks = val < 3 ? 3 : (val > 15 ? 15 : val);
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
        if (Viewport *vp = get_viewport()) {
            if (Camera3D *cam = vp->get_camera_3d()) {
                return cam->get_global_position();
            }
        }
        return Vector3(); // fallback
    }
    // Runtime — существующий код
    if (Node3D *player = Object::cast_to<Node3D>(get_node_or_null(player_node_path))) return player->get_global_position();
    if (Viewport *vp = get_viewport()) {
        if (Camera3D *cam = vp->get_camera_3d()) return cam->get_global_position();
    }
    return Vector3();
}

int VividTerrainManager::get_lod_stride(int lod_level) {
    switch (lod_level) { case 0: return 1; case 1: return 2; default: return 1; }
}

void VividTerrainManager::_bind_methods() {
    // PROFESSIONAL NOTE: Регистрация метода для call_deferred("pregenerate_world", pos)
    ClassDB::bind_method(D_METHOD("pregenerate_world", "center_position"), &VividTerrainManager::pregenerate_world);
    
    ClassDB::bind_method(D_METHOD("set_biome_data", "p_data"), &VividTerrainManager::set_biome_data);
    ClassDB::bind_method(D_METHOD("get_biome_data"), &VividTerrainManager::get_biome_data);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "biome_data", PROPERTY_HINT_RESOURCE_TYPE, "VividBiomeData"), "set_biome_data", "get_biome_data");
    ClassDB::bind_method(D_METHOD("set_render_distance", "distance"), &VividTerrainManager::set_render_distance);
    ClassDB::bind_method(D_METHOD("get_render_distance"), &VividTerrainManager::get_render_distance);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "render_distance", PROPERTY_HINT_RANGE, "1,20,1"), "set_render_distance", "get_render_distance");
    ClassDB::bind_method(D_METHOD("set_chunk_size", "size"), &VividTerrainManager::set_chunk_size);
    ClassDB::bind_method(D_METHOD("get_chunk_size"), &VividTerrainManager::get_chunk_size);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "chunk_size", PROPERTY_HINT_RANGE, "16,256,1"), "set_chunk_size", "get_chunk_size");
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
    ClassDB::bind_method(D_METHOD("update_chunks"), &VividTerrainManager::update_chunks);
}
