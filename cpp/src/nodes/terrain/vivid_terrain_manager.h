#ifndef VIVID_TERRAIN_MANAGER_H
#define VIVID_TERRAIN_MANAGER_H

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/timer.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/list.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <atomic>
#include <mutex>
#include "vivid_terrain_chunk.h"
#include "vivid_world_save_system.h"
#include "vivid_sparse_voxel_chunk.h"
#include "vivid_voxel_modification.h"

namespace godot {

// PROFESSIONAL NOTE: Forward declarations
class VividBiomeData;

class VividTerrainManager : public Node3D {
    GDCLASS(VividTerrainManager, Node3D)

private:
    HashMap<Vector2i, VividTerrainChunk*> active_chunks;
    Ref<VividBiomeData> biome_data;
    
    int render_distance = 5;
    int collision_radius_chunks = 5;
    int hysteresis_chunks = 6;
    int seed = 0;
    int64_t _current_seed = -1;
    Vector2i last_player_chunk;
    mutable Vector3 last_valid_player_position;
    
    Timer *update_timer = nullptr;

    void _connect_biome_signals();
    void _on_noise_changed();
    void _on_biome_data_changed();
    
    void update_chunks(const Vector3 &player_position);
    void update_streaming(const Vector2i &current_chunk);
    void spawn_chunk(int x, int z, const Vector3 &player_pos); 
    void despawn_chunk(int x, int z);
    Vector2i world_to_chunk_coords(float world_x, float world_z);

    bool is_chunk_visible(int chunk_x, int chunk_z, int player_chunk_x, int player_chunk_z);
    bool update_pending = false;
    bool biome_setup_in_progress = false;
    bool is_editor_mode = false;
    bool properties_fully_applied = false;
    void _do_deferred_update();
    Ref<Material> terrain_material;
    
    // LOD system
    int lod_levels = 2;
    float lod_threshold = 0.6f;
    
    int calculate_lod_level(float distance);
    int get_lod_stride(int lod_level);
    
    // Пул неиспользуемых чанков
    List<VividTerrainChunk*> unused_chunks;
    
    VividTerrainChunk* get_unused_chunk();
    void return_chunk_to_pool(VividTerrainChunk *chunk);
    
    VividTerrainChunk* get_chunk_at(const Vector3 &world_pos);
    Vector2i _world_to_grid(const Vector3 &world_pos);
    
    void start_generation();
    void process_background_queue();
    void update_collisions();
    
    // ===== ГЛОБАЛЬНЫЙ КЭШ ВЫСОТ =====
    HashMap<Vector2i, PackedFloat32Array> heightmap_cache;
    std::mutex heightmap_cache_mutex;
    std::mutex cache_mutex;
    
    // FIX #1: Отдельный мьютекс для active_chunks и связанных структур
    std::mutex chunk_data_mutex;
    static const int MAX_CACHE_SIZE = 2000;
    List<Vector2i> heightmap_cache_lru;
    
    void _evict_old_cache_entries();
    
    // Предгенерация
    int pregenerate_radius = 12;
    bool world_pregenerated = false;
    bool world_pregeneration_scheduled = false;
    bool world_loaded_from_disk = false;
    bool generation_scheduled = false;
    bool _force_full_regeneration = false;
    
    void pregenerate_world(const Vector3 &player_pos);
    void generate_chunk_spiral(int center_x, int center_z, int radius);
    
    // Пошаговая предгенерация
    List<Vector2i> pregen_queue;
    int pregen_processed = 0;
    int pregen_total = 0;
    static const int CHUNKS_PER_FRAME = 8;
    void _pregen_process_chunk(const Vector2i &coords);
    
    // Система сохранения мира
    VividWorldSaveSystem *save_system = nullptr;
    
    // Сохранение/загрузка на диск
    String get_world_dir() const;
    String get_chunks_dir() const;
    bool save_chunk_to_disk(const Vector2i &coords, const PackedFloat32Array &data);
    bool load_chunk_from_disk(const Vector2i &coords, PackedFloat32Array &out_data);
    bool save_world_metadata();
    bool load_world_metadata();
    void ensure_world_directory();
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Three-level queue system with strict throttling
    // Level 1: instant_spawn — low LOD mesh, synchronous but very light
    // Level 2: voxelize — density grid + Marching Cubes, MAX=1 per frame
    // Level 3: upgrade_collision — LOD upgrade + collision, MAX=1 every 3 frames
    static const int MAX_FINALIZE_PER_FRAME = 2;
    static const int MAX_COLLISION_PER_FRAME = 2;  // Reduced from 4 to prevent Jolt crash
    static const int MAX_VOXELIZE_PER_FRAME = 1;   // STRICT: Only 1 voxelize task per frame
    static const int MAX_MESH_FINALIZE_PER_FRAME = 1;
    static const int MAX_LOD_UPGRADE_PER_FRAME = 1; // STRICT: Only 1 upgrade per frame
    static const int COLLISION_FRAME_INTERVAL = 3;  // Only process collision every 3 frames
    
    void set_lod_levels(int levels) { lod_levels = levels; }
    int get_lod_levels() const { return lod_levels; }
    void set_lod_threshold(float threshold) { lod_threshold = threshold; }
    float get_lod_threshold() const { return lod_threshold; }
    
    void _log_chunk_spawned(const Vector3 &chunk_pos);
    
    void _clear_all_chunks();
    void _reset_terrain_for_new_seed(int64_t new_seed);
    void force_editor_refresh();
    void regenerate_all_visible_chunks();
    
    void spawn_all_cached_chunks();
    void _spawn_batch();
    static const int CHUNKS_PER_BATCH = 35;
    List<Vector2i> spawn_queue;

public:
    void _process(double delta) override;
    void _ready() override;
    void _notification(int p_what);
    void _on_update_timer_timeout();
    static void _bind_methods();

    VividTerrainManager();
    ~VividTerrainManager();
    
    // ===== ОЧЕРЕДИ ГЕНЕРАЦИИ =====
    List<VividTerrainChunk*> generation_queue;
    std::mutex generation_queue_mutex;
    
    List<VividTerrainChunk::ChunkGenerationData> background_generation_queue;
    std::mutex background_generation_queue_mutex;

    void set_biome_data(const Ref<VividBiomeData> p_data);
    void set_render_distance(int distance);
    void set_chunk_size(float size);
    
    Ref<VividBiomeData> get_biome_data() const { return biome_data; }
    int get_render_distance() const { return render_distance; }
    float get_chunk_size() const { return chunk_size; }

    void set_terrain_material(const Ref<Material> p_material);
    Ref<Material> get_terrain_material() const { return terrain_material; }
    
    void set_seed(int p_seed);
    int get_seed() const { return seed; }
    
    void set_player_node_path(const NodePath &p_path);
    NodePath get_player_node_path() const;
    
    void set_collision_radius_chunks(int val);
    int get_collision_radius_chunks() const { return collision_radius_chunks; }
    
    void set_hysteresis_chunks(int val);
    int get_hysteresis_chunks() const { return hysteresis_chunks; }
    
    Vector3 get_player_position() const;
    
    // ===== ЕДИНАЯ ФУНКЦИЯ ГЕНЕРАЦИИ ДАННЫХ ЧАНКА =====
    PackedFloat32Array generate_chunk_data(const Vector2i &coords);
    
    // ===== RECONFIGURE =====
    void reconfigure_all_chunks();
    
    // ===== VOXEL MODE PUBLIC API =====
    void queue_voxelize_chunk(const Vector2i& coords);
    void set_use_voxel_mode(bool p_enabled);
    bool get_use_voxel_mode() const { return use_voxel_mode; }
    
    // ===== CHUNK SIZE CONFIGURATION =====
    int chunk_size = 32;
    int voxel_grid_resolution = 33;
    int get_voxel_grid_resolution() const { return voxel_grid_resolution; }
    
    // ===== BATCH JOB QUEUE (main-thread) =====
    // PROFESSIONAL NOTE: Batch cleanup/save jobs to avoid micro-freezes
    // Jobs are processed in _process() with a limit per frame
    struct DeferredJob {
        enum Type { SAVE_CHUNK, CLEANUP_CHUNK };
        Type type;
        Vector2i coords;
        PackedFloat32Array height_data; // For SAVE_CHUNK only
    };
    
    List<DeferredJob> deferred_job_queue;
    std::mutex deferred_job_queue_mutex;
    static const int MAX_DEFERRED_JOBS_PER_FRAME = 4;
    
    // PROFESSIONAL NOTE: Add save job (called from any thread, thread-safe)
    void enqueue_save_job(const Vector2i &coords, const PackedFloat32Array &data);
    
    // PROFESSIONAL NOTE: Add cleanup job (called from any thread, thread-safe)
    void enqueue_cleanup_job(const Vector2i &coords);
    
    // PROFESSIONAL NOTE: Process deferred jobs in main thread
    void process_deferred_jobs();
    
    // Кэш высот границ
    HashMap<Vector2i, VividTerrainChunk::EdgeHeights> edge_height_cache;
    std::mutex edge_cache_mutex;
    
private:
    NodePath player_node_path;
    bool verbose_logging = false;
    
    // ===== VOXEL MODE =====
    bool use_voxel_mode = false;
    
    List<Vector2i> voxelization_queue;
    std::mutex voxelization_queue_mutex;
    
    // PROFESSIONAL NOTE (pre-alpha-0.15 FINAL): Deduplication flags for queues
    // Prevents the same chunk from being queued multiple times
    HashMap<Vector2i, bool> is_queued_for_voxelize;
    HashMap<Vector2i, bool> is_queued_for_upgrade;
    std::mutex dedup_mutex;
    
    // PROFESSIONAL NOTE: Frame counter for collision throttling
    int collision_frame_counter = 0;
    
    // FIX #3: Передаём chunk_id для thread-safe доступа к chunk
    struct VoxelizationTaskData {
        ObjectID manager_id;
        ObjectID chunk_id;
        Vector2i coords;
    };
    
    static void _voxelize_chunk_task(void* p_userdata);
    
    // PROFESSIONAL NOTE (pre-alpha-0.15): Throttled per-frame voxelization dispatch
    // Processes up to MAX_VOXELIZE_PER_FRAME items from voxelization_queue
    void process_voxelization_queue();
    
    // ===== PROGRESSIVE VOXEL REFINEMENT (pre-alpha-0.15) =====
    // Queue for LOD upgrades — chunks that have been displayed at low LOD
    // and need to be upgraded to higher quality.
    List<Vector2i> lod_upgrade_queue;
    std::mutex lod_upgrade_queue_mutex;
    
    // PROFESSIONAL NOTE: Process LOD upgrades — throttled to MAX_LOD_UPGRADE_PER_FRAME
    void process_lod_upgrade_queue();
    
    // PROFESSIONAL NOTE: Queue a chunk for LOD upgrade
    void queue_lod_upgrade(const Vector2i &coords);
    
    // PROFESSIONAL NOTE: Background LOD upgrade task
    struct LodUpgradeTaskData {
        ObjectID manager_id;
        ObjectID chunk_id;
        Vector2i coords;
    };
    static void _lod_upgrade_task(void *p_userdata);
};

}

#endif