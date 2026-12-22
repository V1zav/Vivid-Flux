#ifndef VIVID_TERRAIN_PERSISTENCE_H
#define VIVID_TERRAIN_PERSISTENCE_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/hash_set.hpp>
#include <godot_cpp/templates/list.hpp>
#include <cstdint>
#include <mutex>
#include <vector>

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
        int seed = 0; // SAVE-SEED: the world the data belongs to; the queue outlives a seed switch
        Vector2i coords;
        PackedFloat32Array height_data;
    };

    void enqueue_save_job(int seed, const Vector2i &coords, const PackedFloat32Array &data);
    void drop_save_jobs(int seed); // the world's folder is gone, and so is what waited for it
    void enqueue_cleanup_job(const Vector2i &coords);
    // p_burst: drain the whole queue instead of the per-frame cap. Used while the world is
    // pregenerating, where there is no gameplay frame budget to protect and the cap was the
    // dominant cost (625 chunk writes at 4 per frame = 157 frames of pure throttle).
    void process_deferred_jobs(bool p_burst = false);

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

    // === Voxel edits (EDIT-PERSIST, main thread) ===
    // Raw blob = VividVoxelEdits::serialize(). On disk it is zstd-compressed behind a u32
    // raw-size header (voxel_deltas/chunk_X_Z.delta via VividWorldSaveSystem). Synchronous:
    // only chunks that actually carry unsaved cuts ever write, and a crater compresses to a few
    // KB. load returns false when there is no file or it is not a valid edit blob.
    bool save_voxel_edits(int seed, const Vector2i &coords, const std::vector<uint8_t> &raw);
    bool load_voxel_edits(int seed, const Vector2i &coords, std::vector<uint8_t> &out_raw);
    // EDIT-HM: whether this chunk has saved edits, without touching its file. Backed by one
    // listing of voxel_deltas/ per seed, kept current by save_voxel_edits. Lets a far chunk
    // that renders only a heightmap still load its edits and show its craters after a reload.
    bool has_voxel_edits(int seed, const Vector2i &coords);

    void forget_edit_listing() { edited_chunks_loaded = false; } // the folder changed behind us

    static const int MAX_DEFERRED_JOBS_PER_FRAME = 4;

private:
    VividWorldSaveSystem *save_system_ref = nullptr;
    HashSet<Vector2i> edited_chunks;
    int edited_chunks_seed = 0;
    bool edited_chunks_loaded = false;
    List<DeferredJob> deferred_job_queue;
    std::mutex deferred_job_queue_mutex;
};

} // namespace godot

#endif // VIVID_TERRAIN_PERSISTENCE_H