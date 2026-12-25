#ifndef VIVID_TERRAIN_PERSISTENCE_H
#define VIVID_TERRAIN_PERSISTENCE_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/hash_set.hpp>
#include <godot_cpp/templates/list.hpp>
#include <cstdint>
#include <map>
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
    ~VividTerrainPersistence();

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
    // EDITS-AHEAD: files of the edited chunks around are read and unpacked on workers before anybody asks for
    // them. edits_of() takes what is ready, waits for the one it needs, reads itself what nobody began.
    void read_ahead(int seed, const Vector2i &p_center, int p_radius);
    bool is_reading(const Vector2i &coords) const; // asked now it would have to wait
    bool is_reading() const; // any of them
    // SAVE-WORKER: one write at a time, on a worker, from a snapshot. One writer is what keeps the
    // order: an older state of a chunk cannot land on top of a newer one. The write carries its own
    // path, so it belongs to its world whatever happens to the seed meanwhile; and nothing below
    // drops the stores before the write is over, so its result always finds the store it came from.
    // Unloading a chunk writes nothing: the store stays here and its turn comes.
    //
    // Takes in the finished write and starts the next one: of the changed stores, the one written
    // longest ago, and none more often than REWRITE_PERIOD (rolling stones change a chunk several
    // times a second, and every write is the whole chunk).
    void save_some_edits(int seed);
    void save_all_edits(int seed); // everything that changed, before it returns: exit, change of seed
    // The world is another one, or its folder changed behind us. What was not written is dropped;
    // no write is running afterwards, so a folder deleted after this call stays deleted.
    void forget_edits();
    static constexpr uint64_t REWRITE_PERIOD_USEC = 10000000; // as often as the world clock is saved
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
        uint64_t written_usec = 0; // when it was last tried, 0 = never
    };
    HashMap<Vector2i, Store> stores;
    int stores_seed = 0;
    struct Read {
        Vector2i coords;
        String path;
        std::shared_ptr<VividVoxelEdits> edits; // null: not a valid file
        uint32_t version = 0;
        int64_t task = 0;
    };
    std::map<std::pair<int, int>, std::unique_ptr<Read>> reads; // the workers' until their tasks are over
    static void _run_read(void *p_read); // on a worker, or right here
    void _finish_reads(); // of a world that is left
    std::shared_ptr<VividVoxelEdits> _read(int seed, const Vector2i &coords, uint32_t &r_version);

    struct Write {
        Vector2i coords;
        String path;
        VividVoxelEdits edits; // snapshot
        uint32_t revision = 0;
        bool ok = false;
    };
    std::unique_ptr<Write> writing; // the worker's until its task is over
    int64_t writing_task = 0;
    std::unique_ptr<Write> _snapshot(int seed, const Vector2i &coords, Store &r_store) const;
    static void _run_write(void *p_write); // on a worker, or right here
    void _finish_write(bool p_wait);
    void _accept_write(const Write &p_write);

    HashSet<Vector2i> edited_chunks;
    int edited_chunks_seed = 0;
    bool edited_chunks_loaded = false;
    List<DeferredJob> deferred_job_queue;
    std::mutex deferred_job_queue_mutex;
};

} // namespace godot

#endif // VIVID_TERRAIN_PERSISTENCE_H