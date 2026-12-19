#ifndef VIVID_CHUNK_STREAMER_H
#define VIVID_CHUNK_STREAMER_H

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/list.hpp>

namespace godot {

class VividTerrainChunk;
class VividTerrainManager;
class VividBiomeData;

// PROFESSIONAL NOTE: VividChunkStreamer — owns active_chunks lifecycle,
// unused_chunks pool, spawn/despawn, and visibility radius logic.
// Main-thread only: no Godot API calls from workers.
// Lock hierarchy: none internal; caller must not hold worker-thread mutexes.
class VividChunkStreamer {
public:
    VividChunkStreamer();

    void init(VividTerrainManager *p_manager);

    // === Pool ===
    VividTerrainChunk* get_unused_chunk();
    void return_chunk_to_pool(VividTerrainChunk *chunk);

    // === Streaming ===
    void update_streaming(
        const Vector2i &current_chunk,
        bool is_editor_mode,
        int render_distance,
        int hysteresis_chunks,
        int chunk_size,
        int seed,
        int voxel_mode,
        int collision_radius_chunks
    );

    void update_chunks(
        const Vector3 &player_position,
        bool is_editor_mode,
        int render_distance,
        int hysteresis_chunks,
        int chunk_size
    );

    // === Spawn/despawn ===
    VividTerrainChunk* spawn_chunk(
        int x, int z,
        const Vector3 &player_pos,
        int chunk_size,
        int seed,
        bool is_editor_mode,
        int voxel_mode
    );
    void despawn_chunk(int x, int z, int chunk_size);

    // === Visibility ===
    bool is_chunk_visible(int chunk_x, int chunk_z, int player_chunk_x, int player_chunk_z,
                          bool is_editor_mode, int hysteresis_chunks, int render_distance);

    // === Clear ===
    void clear_all();

    // Shutdown step: null the manager back-pointer on every POOLED chunk. Pooled chunks are out
    // of the tree but still alive, so they would otherwise call into a dying manager from their
    // own destructor path. See VividTerrainManager::begin_shutdown().
    void detach_pool_from_manager();

    // === Accessors ===
    // PROFESSIONAL NOTE (P0 fix): active_chunks lives on VividTerrainManager (shared state).
    // Streamer mutates manager->active_chunks; never keep a second independent map.
    HashMap<Vector2i, VividTerrainChunk*>& get_active_chunks();
    const HashMap<Vector2i, VividTerrainChunk*>& get_active_chunks() const;
    int get_active_count() const;

    // === Batch spawn (editor) ===
    void spawn_all_cached_chunks(
        const HashMap<Vector2i, PackedFloat32Array> &heightmap_cache,
        int chunk_size, int seed, bool is_editor_mode
    );
    void spawn_batch(int chunk_size, int seed, bool is_editor_mode);
    bool has_spawn_queue() const { return !spawn_queue.is_empty(); }

    static const int MAX_UNUSED_CHUNKS = 64;
    static const int CHUNKS_PER_BATCH = 35;

private:
    VividTerrainManager *manager = nullptr;
    // active_chunks intentionally NOT stored here — single source of truth is manager->active_chunks
    List<VividTerrainChunk*> unused_chunks;
    List<Vector2i> spawn_queue;

    // Heightmap cache ref — managed externally (manager owns the canonical cache)
    // Streamer reads from it during spawn, does NOT own the cache.
};

} // namespace godot

#endif // VIVID_CHUNK_STREAMER_H