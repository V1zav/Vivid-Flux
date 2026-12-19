#include "vivid_terrain_generator.h"
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <vector>
#include "vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/os.hpp>
#include <cmath>

using namespace godot;

VividTerrainGenerator::VividTerrainGenerator() {}

void VividTerrainGenerator::init(VividTerrainManager *p_manager) {
    manager = p_manager;
}

// ========================================================================
// Core chunk data generation (CPU-only, main thread)
// ========================================================================

// Raw analytic heightmap for one chunk — no edge sync, no cache, no Godot Object API
// beyond the biome's own const noise reads. Split out so pregeneration can run it on
// WorkerThreadPool: it is the expensive half (full_res^2 x ~12 noise calls) and it has no
// cross-chunk dependencies. Everything order-sensitive (edge sync, caches, save jobs) stays
// on the main thread.
//
// PackedFloat32Array::set() is a GDExtension boundary ptrcall, so the caller passes ptrw()
// and this writes straight to memory.
void VividTerrainGenerator::fill_raw_heightmap(
    const Vector2i &coords, int chunk_size,
    const VividBiomeData *biome_data, float *out)
{
    if (!biome_data || !out) return;
    const int full_res = chunk_size + 1;
    const float wox = (float)coords.x * chunk_size;
    const float woz = (float)coords.y * chunk_size;

    for (int gz = 0; gz < full_res; gz++) {
        float *row = out + gz * full_res;
        const float wz = (float)gz + woz;
        for (int gx = 0; gx < full_res; gx++) {
            row[gx] = biome_data->calculate_height((float)gx + wox, wz);
        }
    }
}

PackedFloat32Array VividTerrainGenerator::generate_chunk_data(
    const Vector2i &coords, int chunk_size,
    const Ref<VividBiomeData> &biome_data)
{
    int full_res = chunk_size + 1;
    PackedFloat32Array data;
    data.resize(full_res * full_res);

    if (!biome_data.is_valid()) {
        data.fill(0.0f);
        return data;
    }

    fill_raw_heightmap(coords, chunk_size, biome_data.ptr(), data.ptrw());
    sync_and_publish_edges(coords, chunk_size, data);
    return data;
}

// Order-sensitive half of chunk-data generation: pull the neighbours' shared edges into this
// chunk, then publish this chunk's own edges for neighbours generated later. MAIN THREAD
// ONLY — it takes edge_cache_mutex and the result depends on generation order, which is why
// the parallel pregeneration batch computes only the raw heightmap and calls this serially.
void VividTerrainGenerator::sync_and_publish_edges(
    const Vector2i &coords, int chunk_size, PackedFloat32Array &data)
{
    if (!manager) return;
    const int full_res = chunk_size + 1;

    {
        std::lock_guard<std::mutex> lock(manager->edge_cache_mutex);
        VividTerrainChunk::sync_chunk_edges(data, full_res, coords, manager->edge_height_cache);
    }

    // Store right and front edges for future neighbors
    VividTerrainChunk::EdgeHeights edges;
    edges.right_edge.resize(full_res);
    edges.front_edge.resize(full_res);
    const int full_res_m1 = full_res - 1;
    {
        const float *src = data.ptr();
        float *right = edges.right_edge.ptrw();
        float *front = edges.front_edge.ptrw();
        for (int z = 0; z < full_res; z++) right[z] = src[z * full_res + full_res_m1];
        for (int x = 0; x < full_res; x++) front[x] = src[full_res_m1 * full_res + x];
    }
    edges.valid = true;

    {
        std::lock_guard<std::mutex> lock(manager->edge_cache_mutex);
        manager->edge_height_cache[coords] = edges;
    }
}

// Serial tail of one pregenerated chunk: edge sync, caches, save job. Takes the raw
// heightmap the worker pool already produced.
void VividTerrainGenerator::_pregen_store_chunk(
    const Vector2i &coords, int chunk_size, PackedFloat32Array &data)
{
    if (!manager) return;
    sync_and_publish_edges(coords, chunk_size, data);

    {
        std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
        manager->heightmap_cache[coords] = data;
        manager->heightmap_cache_lru.push_back(coords);
    }

    manager->_evict_old_cache_entries();

    if (manager->save_system) {
        manager->persistence.enqueue_save_job(coords, data);
    }
}

// ========================================================================
// Queue processing (main thread)
// ========================================================================

// PROFESSIONAL NOTE: These methods now receive the facade's queues by reference.
// The caller (VividTerrainManager) holds the respective mutex before calling.
// This eliminates the dual-queue bug where chunks pushed to the facade's queue
// but the generator read from its own never-populated copy.

void VividTerrainGenerator::process_generation_queue(
    int max_per_frame,
    List<VividTerrainChunk*> &queue)
{
    for (int i = 0; i < max_per_frame; ++i) {
        if (queue.is_empty()) break;
        VividTerrainChunk *chunk = queue.front()->get();
        queue.pop_front();

        if (ObjectDB::get_instance(chunk->get_instance_id())) {
            chunk->generate_chunk_optimized();
        }
    }
}

void VividTerrainGenerator::process_background_queue(
    int max_per_frame,
    List<VividTerrainChunk::ChunkGenerationData> &queue)
{
    int finalized = 0;
    while (finalized < max_per_frame) {
        if (queue.is_empty()) break;
        VividTerrainChunk::ChunkGenerationData data = queue.front()->get();
        queue.pop_front();
        VividTerrainChunk *chunk = Object::cast_to<VividTerrainChunk>(ObjectDB::get_instance(data.chunk_id));
        if (!chunk || chunk->is_queued_for_deletion() || chunk->abort_generation.load() || !chunk->is_inside_tree()) {
            VIVID_LOG("[TERRAIN] Chunk invalid/aborted, skipping finalize");
            continue;
        }
        if (chunk->generation_state.load() != VividTerrainChunk::DATA_READY) continue;
        chunk->finalize_chunk_mesh(data);
        if (data.edge_heights.valid) {
            std::lock_guard<std::mutex> elock(manager->edge_cache_mutex);
            manager->edge_height_cache[chunk->get_chunk_coords()] = data.edge_heights;
        }
        finalized++;
    }
}

// ========================================================================
// Pregeneration
// ========================================================================

void VividTerrainGenerator::pregenerate_world(
    const Vector3 &player_pos, bool is_editor_mode,
    int seed, int hysteresis_chunks, int pregenerate_radius)
{
    if (!manager) return;

    if (!manager->biome_data.is_valid()) {
        VIVID_ERR("[PREGEN] biome_data is INVALID — cannot generate world");
        return;
    }

    if (!is_editor_mode && (world_pregenerated || world_loaded_from_disk)) {
        VIVID_LOG_HOT("[PREGEN] Already pregenerated/disk-loaded → skipping");
        return;
    }

    if (!manager->save_system) {
        VIVID_ERR("[PREGEN] Save system is null!");
        return;
    }

    VIVID_LOG_HOT("[PREGEN] Starting with seed=", seed, ", biome valid=", manager->biome_data.is_valid());

    bool world_fully_saved = manager->save_system->is_world_fully_saved(seed);
    bool biome_compatible = false;

    if (world_fully_saved) {
        VIVID_LOG_HOT("[PREGEN] World folder exists on disk. Checking biome compatibility...");
        biome_compatible = manager->save_system->validate_biome_compatibility(seed, manager->biome_data);
        if (biome_compatible) {
            VIVID_LOG("[VALIDATE] biome_params.json found → hash MATCH");
        } else {
            VIVID_LOG("[VALIDATE] biome_params.json found → hash MISMATCH");
        }
    }

    if (world_fully_saved && biome_compatible) {
        VIVID_LOG("[LOAD] World fully saved and biome compatible — loading from disk (seed=", seed, ")");

        if (manager->save_system->try_load_existing_world(seed, manager->biome_data, manager->heightmap_cache)) {
            int chunks_loaded = manager->heightmap_cache.size();
            VIVID_LOG("[LOAD] World successfully restored from disk. Chunks in cache: ", chunks_loaded);

            world_loaded_from_disk = true;
            world_pregenerated = true;
            pregen_queue.clear();
            pregen_processed = pregen_total = 0;

            if (is_editor_mode) {
                VIVID_LOG_HOT("[PREGEN] Editor mode — calling force_editor_refresh()");
                manager->call_deferred("force_editor_refresh");
            } else {
                Vector3 current_pos = manager->get_player_position();
                if (current_pos == Vector3()) {
                    current_pos = Vector3(0, 20, 0);
                    VIVID_LOG_HOT("[PREGEN] Player position not available → using fallback (0,20,0)");
                }
                manager->update_chunks(current_pos);
                VIVID_LOG_HOT("[PREGEN] Visible chunks spawned from cache: ", manager->streamer.get_active_count());
            }
            return;
        }
    }

    if (!world_fully_saved) {
        VIVID_LOG_HOT("[PREGEN] World not found on disk — generating new world for seed ", seed);
    } else {
        VIVID_LOG_HOT("[PREGEN] Biome parameters changed — regenerating world for seed ", seed);
    }

    if (is_editor_mode) {
        VIVID_LOG_HOT("[PREGEN] Editor mode — generating visible area only (hysteresis_chunks=", hysteresis_chunks, ")");

        Vector3 editor_pos = manager->get_player_position();
        if (editor_pos == Vector3()) {
            editor_pos = manager->get_global_position();
            VIVID_LOG_HOT("[PREGEN] Player position not available → using node global position");
        }

        int total_chunks_needed = (hysteresis_chunks * 2 + 1) * (hysteresis_chunks * 2 + 1);
        int max_iterations = total_chunks_needed / 5 + 1;

        VIVID_LOG_HOT("[PREGEN] Editor: generating ", total_chunks_needed, " chunks in ", max_iterations, " iterations");

        for (int i = 0; i < max_iterations && manager->streamer.get_active_count() < total_chunks_needed; ++i) {
            manager->update_chunks(editor_pos);
        }

        VIVID_LOG_HOT("[PREGEN] Editor: visible area generated — ", manager->streamer.get_active_count(), " chunks active");

        world_pregenerated = true;
        return;
    }

    VIVID_LOG_HOT("[PREGEN] Runtime: Full world generation (radius=", pregenerate_radius, ")");

    Vector2i center = manager->world_to_chunk_coords(player_pos.x, player_pos.z);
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
        _pregen_process_chunk(fc, manager->chunk_size, seed);
        pregen_processed++;
    }

    VIVID_LOG_HOT("[PREGEN] Queued generation started: ", pregen_total, " chunks");
    manager->set_process(true);
}

// Payload for the parallel pregeneration batch. POD only — the worker callback touches
// nothing but the biome's const noise and its own slice of `heights`.
namespace {
struct PregenBatch {
    const VividBiomeData *biome = nullptr;
    int chunk_size = 32;
    std::vector<Vector2i> coords;
    std::vector<PackedFloat32Array> heights; // one per coords entry, pre-resized
};

void _pregen_batch_task(void *p_userdata, uint32_t p_index) {
    PregenBatch *batch = static_cast<PregenBatch *>(p_userdata);
    VividTerrainGenerator::fill_raw_heightmap(
        batch->coords[p_index], batch->chunk_size, batch->biome,
        batch->heights[p_index].ptrw());
}
} // namespace

void VividTerrainGenerator::process_pregen_queue() {
    if (!manager) return;

    // PARALLEL PREGEN (2026-09-08): the raw heightmap is ~full_res^2 x 12 noise calls per
    // chunk — for a radius-12 world at chunk_size 64 that is ~34M GDExtension boundary calls,
    // and running it one chunk at a time on the main thread was most of the world-generation
    // wall clock. It has no cross-chunk dependencies, so a whole batch goes to the worker
    // pool at once. Everything that DOES have ordering or shared state — edge sync, the
    // heightmap/edge caches, save jobs — stays on the main thread below, in queue order.
    //
    // Blocking on the batch is deliberate: during pregeneration there is no gameplay to keep
    // responsive, and the batch is sized to keep one frame bounded.
    int processed_this_frame = 0;
    if (manager->biome_data.is_valid() && !pregen_queue.is_empty()) {
        PregenBatch batch;
        batch.biome = manager->biome_data.ptr();
        batch.chunk_size = manager->chunk_size;
        const int full_res = batch.chunk_size + 1;

        while (!pregen_queue.is_empty() && (int)batch.coords.size() < PREGEN_PARALLEL_BATCH) {
            Vector2i coords = pregen_queue.front()->get();
            pregen_queue.pop_front();
            {
                std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
                if (manager->heightmap_cache.has(coords)) continue;
            }
            batch.coords.push_back(coords);
            PackedFloat32Array h;
            h.resize(full_res * full_res);
            batch.heights.push_back(h);
        }

        if (!batch.coords.empty()) {
            WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
            WorkerThreadPool::GroupID gid = pool->add_native_group_task(
                _pregen_batch_task, &batch, (int)batch.coords.size(), -1, true,
                String("vivid_pregen_heightmaps"));
            pool->wait_for_group_task_completion(gid);

            for (size_t i = 0; i < batch.coords.size(); i++) {
                _pregen_store_chunk(batch.coords[i], batch.chunk_size, batch.heights[i]);
                pregen_processed++;
                processed_this_frame++;
            }
        }
    }

    if (pregen_queue.is_empty()) {
        VIVID_LOG_HOT("[PREGEN] Queued pregeneration finished. Processed: ", pregen_processed, " chunks");
        if (manager->save_system && manager->biome_data.is_valid()) {
            manager->save_system->save_world_metadata(manager->seed, manager->biome_data,
                                                       manager->pregenerate_radius, manager->heightmap_cache);
            manager->save_system->save_biome_params(manager->seed, manager->biome_data);
        }
        world_pregenerated = true;
    }
}

void VividTerrainGenerator::_pregen_process_chunk(const Vector2i &coords, int chunk_size, int seed) {
    if (!manager) return;

    {
        std::lock_guard<std::mutex> lock(manager->heightmap_cache_mutex);
        if (manager->heightmap_cache.has(coords)) return;
    }

    if (!manager->biome_data.is_valid()) return;

    // Single-chunk path (first spiral chunk, editor refresh). generate_chunk_data already
    // does the edge sync, so store the rest via the shared tail rather than a second copy.
    const int full_res = chunk_size + 1;
    PackedFloat32Array data;
    data.resize(full_res * full_res);
    fill_raw_heightmap(coords, chunk_size, manager->biome_data.ptr(), data.ptrw());
    _pregen_store_chunk(coords, chunk_size, data);

    VIVID_LOG_HOT("[PREGEN] Processing chunk (", coords.x, ",", coords.y, ") [", pregen_processed, "/", pregen_total, "]");
}

// ========================================================================
// LOD helpers
// ========================================================================

int VividTerrainGenerator::calculate_lod_level(float distance, int chunk_size,
                                                int render_distance, int lod_levels,
                                                float lod_threshold) {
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

// NOTE (2026-08-13): compute_render_mode_for_chunk removed as dead duplicate — see header. The
// live path uses VividTerrainManager::_compute_render_mode_for_chunk (respects full_voxel_distance
// / depth_aware_distance). This stale copy still hard-coded 1.5/8.0.