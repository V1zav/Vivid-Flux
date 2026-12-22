#ifndef VIVID_TERRAIN_PERSISTENCE_H
#define VIVID_TERRAIN_PERSISTENCE_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/hash_set.hpp>
#include <godot_cpp/templates/list.hpp>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
#include "vivid_voxel_edits.h"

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

    // === Voxel edits (EDIT-PERSIST, EDIT-STORE, main thread) ===
    // One store per edited chunk, owned here whether or not the chunk has a node: the node, the
    // far shell and falling pieces share it. Loaded from disk on first use, kept until the world
    // is left. p_create: an empty one for a chunk without edits; otherwise null for it.
    // On disk: VividVoxelEdits::serialize(), zstd-compressed behind a u32 raw-size header
    // (voxel_deltas/chunk_X_Z.delta via VividWorldSaveSystem).
    std::shared_ptr<VividVoxelEdits> edits_of(int seed, const Vector2i &coords, bool p_create, int chunk_size);
    // Already in memory, or null.
    std::shared_ptr<VividVoxelEdits> loaded_edits_of(int seed, const Vector2i &coords) const;
    // Writes the store if it changed since it was last saved or loaded.
    void save_edits(int seed, const Vector2i &coords);
    void save_all_edits(int seed);
    // At most one changed store of a chunk nobody unloads: a cut far away must not wait for the exit.
    void save_some_edits(int seed);
    void forget_edits(); // the world is another one, or its folder changed behind us
    // Coordinates of every chunk with edits, on disk or in memory. One folder listing per seed.
    const HashSet<Vector2i> &edited_chunks_of(int seed);
    void mark_edited(int seed, const Vector2i &coords) { if (!has_voxel_edits(seed, coords)) edited_chunks.insert(coords); }
    bool has_voxel_edits(int seed, const Vector2i &coords) { return edited_chunks_of(seed).has(coords); }

    static const int MAX_DEFERRED_JOBS_PER_FRAME = 4;

private:
    VividWorldSaveSystem *save_system_ref = nullptr;
    struct Store {
        std::shared_ptr<VividVoxelEdits> edits;
        uint32_t saved_revision = 0;
    };
    HashMap<Vector2i, Store> stores;
    int stores_seed = 0;
    std::shared_ptr<VividVoxelEdits> _read(int seed, const Vector2i &coords, uint32_t &r_version);
    bool _write(int seed, const Vector2i &coords, Store &r_store);

    HashSet<Vector2i> edited_chunks;
    int edited_chunks_seed = 0;
    bool edited_chunks_loaded = false;
    List<DeferredJob> deferred_job_queue;
    std::mutex deferred_job_queue_mutex;
};

} // namespace godot

#endif // VIVID_TERRAIN_PERSISTENCE_H