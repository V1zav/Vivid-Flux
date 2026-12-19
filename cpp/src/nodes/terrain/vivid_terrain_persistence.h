#ifndef VIVID_TERRAIN_PERSISTENCE_H
#define VIVID_TERRAIN_PERSISTENCE_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/list.hpp>
#include <mutex>

namespace godot {

class VividWorldSaveSystem;

// PROFESSIONAL NOTE: VividTerrainPersistence — deferred save/load via
// VividWorldSaveSystem. Processes save/cleanup jobs on main thread to
// avoid Godot API calls from worker threads.
// Lock hierarchy: deferred_job_queue_mutex (self), then heightmap_cache_mutex (caller).
class VividTerrainPersistence {
public:
    VividTerrainPersistence();

    void init(VividWorldSaveSystem *p_save_system);

    // === Deferred job queue ===
    struct DeferredJob {
        enum Type { SAVE_CHUNK, CLEANUP_CHUNK };
        Type type;
        Vector2i coords;
        PackedFloat32Array height_data;
    };

    void enqueue_save_job(const Vector2i &coords, const PackedFloat32Array &data);
    void enqueue_cleanup_job(const Vector2i &coords);
    // p_burst: drain the whole queue instead of the per-frame cap. Used while the world is
    // pregenerating, where there is no gameplay frame budget to protect and the cap was the
    // dominant cost (625 chunk writes at 4 per frame = 157 frames of pure throttle).
    void process_deferred_jobs(int seed, bool p_burst = false);

    // === Direct disk I/O (main thread) ===
    bool save_chunk_to_disk(VividWorldSaveSystem *save_system, int seed,
                            const Vector2i &coords, const PackedFloat32Array &data);
    bool load_chunk_from_disk(VividWorldSaveSystem *save_system, int seed,
                              int chunk_size, const Vector2i &coords,
                              PackedFloat32Array &out_data);

    // === World metadata ===
    bool save_world_metadata(VividWorldSaveSystem *save_system, int seed,
                             const Ref<class VividBiomeData> &biome_data,
                             int pregenerate_radius,
                             const HashMap<Vector2i, PackedFloat32Array> &heightmap_cache);
    bool load_world_metadata(VividWorldSaveSystem *save_system, int seed,
                             int chunk_size,
                             HashMap<Vector2i, PackedFloat32Array> &heightmap_cache);

    void ensure_world_directory(VividWorldSaveSystem *save_system, int seed);

    static const int MAX_DEFERRED_JOBS_PER_FRAME = 4;

private:
    VividWorldSaveSystem *save_system_ref = nullptr;
    List<DeferredJob> deferred_job_queue;
    std::mutex deferred_job_queue_mutex;
};

} // namespace godot

#endif // VIVID_TERRAIN_PERSISTENCE_H