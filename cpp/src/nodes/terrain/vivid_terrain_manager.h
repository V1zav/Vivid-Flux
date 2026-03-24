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

namespace godot {

class VividTerrainManager : public Node3D {
    GDCLASS(VividTerrainManager, Node3D)

private:
    HashMap<Vector2i, VividTerrainChunk*> active_chunks;
    Ref<VividBiomeData> biome_data;
    
    int render_distance = 5;
    int collision_radius_chunks = 5;
    int hysteresis_chunks = 6;
    int seed = 0;
    Vector2i last_player_chunk;
    float chunk_size = 32.0f;
    bool is_editor_mode = false;
    
    Timer *update_timer = nullptr;

    void _connect_biome_signals();
    void _on_noise_changed();
    void _on_biome_data_changed();
    
    static void _generate_chunk_task(void *p_userdata);
    
    void update_chunks(const Vector3 &player_position);
    void spawn_chunk(int x, int z, const Vector3 &player_pos); 
    void despawn_chunk(int x, int z);
    Vector2i world_to_chunk_coords(float world_x, float world_z);

    bool is_chunk_visible(int chunk_x, int chunk_z, int player_chunk_x, int player_chunk_z);
    bool update_pending = false;
    bool biome_setup_in_progress = false;
    void _do_deferred_update();
    Ref<Material> terrain_material;
    
    // LOD system
    int lod_levels = 2;
    float lod_threshold = 0.6f;
    
    int calculate_lod_level(float distance);
    int get_lod_stride(int lod_level);
    
    // Пул неиспользуемых чанков
    List<VividTerrainChunk*> unused_chunks;
    
    // Методы для пула чанков
    VividTerrainChunk* get_unused_chunk();
    void return_chunk_to_pool(VividTerrainChunk *chunk);
    
    // Метод для получения чанка по мировым координатам
    VividTerrainChunk* get_chunk_at(const Vector3 &world_pos);
    
    // Вспомогательный метод для преобразования мировых координат в сетку
    Vector2i _world_to_grid(const Vector3 &world_pos);
    
    void start_generation();
    
    // Обработка очереди фоновой генерации данных
    void process_background_queue();
    
    // Обновление коллизий с гистерезисом
    void update_collisions();
    
    // ===== ГЛОБАЛЬНЫЙ КЭШ ВЫСОТ (LOD 0) =====
    // Источник истины: все меши и коллизии строятся из этого кэша
    HashMap<Vector2i, PackedFloat32Array> heightmap_cache;
    std::mutex heightmap_cache_mutex;
    
    // Предгенерация
    int pregenerate_radius = 12;
    bool world_pregenerated = false;
    bool world_pregeneration_scheduled = false;
    bool world_loaded_from_disk = false;  // PROFESSIONAL NOTE: Флаг — мир загружен с диска, не генерировать заново
    void pregenerate_world(const Vector3 &player_pos);
    void generate_chunk_spiral(int center_x, int center_z, int radius);
    
    // PROFESSIONAL NOTE: _ready() вызывается ПОСЛЕ полной сборки дерева сцены — безопасный момент для инициализации
    
    // PROFESSIONAL NOTE: Пошаговая предгенерация (queued pregen)
    List<Vector2i> pregen_queue;
    int pregen_processed = 0;
    int pregen_total = 0;
    static const int CHUNKS_PER_FRAME = 8;
    void _pregen_process_chunk(const Vector2i &coords);
    
    // PROFESSIONAL NOTE: Система сохранения мира
    VividWorldSaveSystem *save_system = nullptr;
    
    // Сохранение/загрузка на диск
    String get_world_dir() const;
    String get_chunks_dir() const;
    bool save_chunk_to_disk(const Vector2i &coords, const PackedFloat32Array &data);
    bool load_chunk_from_disk(const Vector2i &coords, PackedFloat32Array &out_data);
    bool save_world_metadata();
    bool load_world_metadata();
    void ensure_world_directory();
    
    // Константы лимитов
    static const int MAX_FINALIZE_PER_FRAME = 3;
    static const int MAX_COLLISION_PER_FRAME = 4;
    
    void set_lod_levels(int levels) { lod_levels = levels; }
    int get_lod_levels() const { return lod_levels; }
    void set_lod_threshold(float threshold) { lod_threshold = threshold; }
    float get_lod_threshold() const { return lod_threshold; }
    
    void _log_chunk_spawned(const Vector3 &chunk_pos);
    
    // PROFESSIONAL NOTE: Принудительное обновление редактора после загрузки/генерации мира
    // Очищает active_chunks, сбрасывает last_player_chunk, пересоздаёт видимые чанки.
    // Критично для Editor mode: без этого старые чанки (MeshInstance3D) остаются в сцене
    // и мешают отображению нового мира.
    void force_editor_refresh();

public:
    void _process(double delta) override;
    void _ready() override;
    void _notification(int p_what);
    void _on_update_timer_timeout();
    static void _bind_methods();

    VividTerrainManager();
    ~VividTerrainManager();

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
    
    // Кэш высот границ (для бесшовной стыковки)
    HashMap<Vector2i, VividTerrainChunk::EdgeHeights> edge_height_cache;
    std::mutex edge_cache_mutex;
    
private:
    NodePath player_node_path;
};

}

#endif