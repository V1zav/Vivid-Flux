#ifndef VIVID_TERRAIN_GENERATOR_H
#define VIVID_TERRAIN_GENERATOR_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/list.hpp>
#include <mutex>
#include "vivid_terrain_chunk.h"

namespace godot {

class VividTerrainManager;
class VividBiomeData;

// PROFESSIONAL NOTE: VoxelRenderMode is defined in vivid_terrain_chunk.h
// (included above via VividTerrainChunk::ChunkGenerationData).

// ========================================================================
// VividTerrainGenerator — generation logic, pregeneration spiral, LOD calc.
//
// QUEUES OWNERSHIP: generation_queue and background_generation_queue
// are owned by the facade (VividTerrainManager). This subsystem receives
// references to them in process_* methods. The mutexes are also owned by
// the facade — caller must hold the lock before calling process_*.
//
// This avoids dual-copy bugs where chunks push to the facade's queue
// but the generator reads from its own empty copy.
// ========================================================================
class VividTerrainGenerator {
public:
    VividTerrainGenerator();

    void init(VividTerrainManager *p_manager);

    // === Core generation ===
    PackedFloat32Array generate_chunk_data(const Vector2i &coords, int chunk_size,
                                           const Ref<VividBiomeData> &biome_data);

    // === Queue processing (main thread) ===
    // Caller must hold the respective mutex before calling these.
    void process_generation_queue(
        int max_per_frame,
        List<VividTerrainChunk*> &queue);
    void process_background_queue(
        int max_per_frame,
        List<VividTerrainChunk::ChunkGenerationData> &queue);

    // === Pregeneration ===
    void pregenerate_world(const Vector3 &player_pos, bool is_editor_mode,
                           int seed, int hysteresis_chunks, int pregenerate_radius);
    void process_pregen_queue();
    void _pregen_process_chunk(const Vector2i &coords, int chunk_size, int seed);

    // === LOD helpers ===
    int calculate_lod_level(float distance, int chunk_size, int render_distance,
                            int lod_levels, float lod_threshold);
    // NOTE (2026-08-13): removed dead duplicate compute_render_mode_for_chunk — the single source
    // of truth is VividTerrainManager::_compute_render_mode_for_chunk (uses the tunable distances).

    // === Pregeneration state (generator-owned, no external access needed) ===
    List<Vector2i> pregen_queue;
    int pregen_processed = 0;
    int pregen_total = 0;
    bool world_pregenerated = false;
    bool world_pregeneration_scheduled = false;
    bool world_loaded_from_disk = false;
    bool generation_scheduled = false;
    bool _force_full_regeneration = false;

    static const int MAX_FINALIZE_PER_FRAME = 1;
    static const int CHUNKS_PER_FRAME = 8;

    // Chunks whose raw heightmaps are computed in parallel per pregeneration frame.
    // Sized so one batch is a bounded frame of work (~64 x full_res^2 height samples spread
    // over the worker pool), not so the queue drains in one blocking gulp.
    static const int PREGEN_PARALLEL_BATCH = 64;

    // Raw analytic heightmap for one chunk, straight into `out` (must hold (chunk_size+1)^2
    // floats). No edge sync, no caches, no scene tree — safe to call from WorkerThreadPool.
    static void fill_raw_heightmap(const Vector2i &coords, int chunk_size,
                                   const VividBiomeData *biome_data, float *out);

    // Main-thread half: neighbour edge sync + publishing this chunk's edges. Order-dependent.
    void sync_and_publish_edges(const Vector2i &coords, int chunk_size, PackedFloat32Array &data);
    // Serial tail of a pregenerated chunk (edge sync, caches, save job) over a raw heightmap.
    void _pregen_store_chunk(const Vector2i &coords, int chunk_size, PackedFloat32Array &data);

private:
    VividTerrainManager *manager = nullptr;
};

} // namespace godot

#endif // VIVID_TERRAIN_GENERATOR_H
