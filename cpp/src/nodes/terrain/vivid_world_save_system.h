#ifndef VIVID_WORLD_SAVE_SYSTEM_H
#define VIVID_WORLD_SAVE_SYSTEM_H

// PROFESSIONAL NOTE: VividWorldSaveSystem — централизованная система сохранения мира.
// Editor: res://saves/, Runtime: {executable_dir}/saves/
// Формат: JSON metadata + binary chunks + compressed voxel deltas

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <mutex>

namespace godot {

// Forward declarations
class VividBiomeData;
class VividRune;

class VividWorldSaveSystem : public Node {
    GDCLASS(VividWorldSaveSystem, Node)

private:
    // PROFESSIONAL NOTE: Мьютекс для потокобезопасного доступа к файловой системе
    mutable std::mutex io_mutex;
    
    // PROFESSIONAL NOTE: Кэш текущего мира для быстрого доступа
    int64_t current_world_seed = -1;
    String current_world_dir;
    
    // PROFESSIONAL NOTE: Определяет базовую директорию сохранений
    // Editor → res://saves/
    // Runtime → {executable_dir}/saves/
    String _resolve_base_save_dir() const;
    
    // PROFESSIONAL NOTE: Создаёт директории рекурсивно
    bool _ensure_directory(const String &path) const;
    
    // PROFESSIONAL NOTE: Сериализует VividBiomeData в Dictionary
    Dictionary _biome_to_dict(const Ref<VividBiomeData> &biome) const;
    
    // PROFESSIONAL NOTE: Десериализует Dictionary в параметры биома
    bool _dict_to_biome_params(const Dictionary &dict, Dictionary &out_params) const;

protected:
    static void _bind_methods();

public:
    VividWorldSaveSystem();
    ~VividWorldSaveSystem();

    // ===== ПУБЛИЧНЫЕ МЕТОДЫ =====
    
    // PROFESSIONAL NOTE: Возвращает базовую директорию сохранений
    String get_base_save_dir() const;
    
    // PROFESSIONAL NOTE: Возвращает директорию конкретного мира
    String get_world_dir(int64_t seed) const;
    
    // PROFESSIONAL NOTE: Возвращает директорию чанков мира
    String get_chunks_dir(int64_t seed) const;
    
    // ===== WORLD METADATA =====
    
    // PROFESSIONAL NOTE: Сохраняет metadata.json мира
    // Структура: { version, seed, chunk_size, pregenerate_radius, generated_at, chunk_list[] }
    bool save_world_metadata(int64_t seed, const Ref<VividBiomeData> &biome, int pregen_radius, const HashMap<Vector2i, PackedFloat32Array> &heightmap_cache);
    
    // PROFESSIONAL NOTE: Загружает metadata.json, проверяет совпадение seed
    // Возвращает true если мир валиден и seed совпадает
    bool load_world_metadata(int64_t expected_seed, Dictionary &out_meta);
    
    // PROFESSIONAL NOTE: Проверяет существование валидного мира
    bool world_exists(int64_t seed) const;
    
    // PROFESSIONAL NOTE: Возвращает chunk_size из сохранённого мира (для миграции)
    int get_saved_chunk_size(int64_t seed) const;
    
    // PROFESSIONAL NOTE: Проверяет, полностью ли сохранён мир (metadata.json + biome_params.json + все чанки)
    // Возвращает true только если metadata.json существует, biome_params.json существует,
    // и количество чанков в metadata соответствует полному количеству (625 для радиуса 12).
    // Используется для отличия частичного мира (1-2 чанка без metadata) от полного.
    bool is_world_fully_saved(int64_t seed) const;
    
    // ===== CHUNK DATA =====
    
    // PROFESSIONAL NOTE: Сохраняет один чанк в binary формате
    // Формат: float32[full_res * full_res]
    bool save_chunk(int64_t seed, const Vector2i &coords, const PackedFloat32Array &height_data);
    
    // PROFESSIONAL NOTE: Загружает один чанк из binary файла
    bool load_chunk(int64_t seed, const Vector2i &coords, PackedFloat32Array &out_data);
    
    // PROFESSIONAL NOTE: Загружает все чанки мира в переданный кэш
    int load_all_chunks(int64_t seed, HashMap<Vector2i, PackedFloat32Array> &out_cache);
    
    // PROFESSIONAL NOTE: Попытка загрузить существующий мир из диска
    // Проверяет metadata.json, сравнивает biome_hash, загружает все чанки в out_cache
    // Возвращает true если мир успешно восстановлен
    bool try_load_existing_world(int64_t seed, const Ref<VividBiomeData> &biome, HashMap<Vector2i, PackedFloat32Array> &out_cache);
    
    // ===== BIOME PARAMS =====
    
    // PROFESSIONAL NOTE: Сохраняет biome_params.json для валидации мира
    // При изменении параметров биома мир будет сброшен
    bool save_biome_params(int64_t seed, const Ref<VividBiomeData> &biome);
    
    // PROFESSIONAL NOTE: Загружает и проверяет совместимость biome_params
    bool load_biome_params(int64_t seed, Dictionary &out_params);
    
    // PROFESSIONAL NOTE: Проверяет совпадение параметров биома с сохранёнными
    bool validate_biome_compatibility(int64_t seed, const Ref<VividBiomeData> &biome) const;
    
    // ===== PLAYER DATA =====
    
    // PROFESSIONAL NOTE: Сохраняет данные игрока (позиция, спектрум)
    // Формат: player_data.json
    bool save_player_data(int64_t seed, const Vector3 &position, int spectrum);
    
    // PROFESSIONAN NOTE: Загружает данные игрока
    bool load_player_data(int64_t seed, Vector3 &out_position, int &out_spectrum);
    
    // ===== INVALIDATION =====
    
    // PROFESSIONAL NOTE: Полностью удаляет папку мира с диска (chunks, metadata, biome_params, player_data)
    // Единственное место, где физически удаляются файлы.
    // Вызывается ТОЛЬКО при реальном изменении biome_hash (noise, ratios, refraction_mode и т.д.)
    // НИКОГДА при простой смене seed — каждый seed хранит свою папку навсегда.
    bool delete_world_folder(int64_t seed);
    
    // PROFESSIONAL NOTE: Очищает in-memory кэши менеджера (heightmap_cache, edge_height_cache)
    // НЕ удаляет файлы с диска. Безопасно вызывать при смене seed.
    // После вызова мир можно перезагрузить с диска через try_load_existing_world().
    void clear_caches_for_seed(int64_t seed);
    
    // PROFESSIONAL NOTE: Очищает кэш текущего мира
    void clear_current_world();
    
    // PROFESSIONAL NOTE: Публичный метод для ручного удаления мира из UI/инструментов
    void delete_saved_world(int64_t seed);
    
    // ===== UTILITY =====
    
    // PROFESSIONAL NOTE: Возвращает timestamp для metadata
    String get_timestamp() const;
    
    // PROFESSIONAL NOTE: Вычисляет hash параметров биома для сравнения
    String compute_biome_hash(const Ref<VividBiomeData> &biome) const;
    
    // ===== VOXEL SAVE/LOAD (binary + compression) =====
    
    // PROFESSIONAL NOTE: Сохраняет воксельные дельты (модификации) в сжатом PackedByteArray
    // Формат: voxel_deltas/{seed}/chunk_{x}_{z}.delta (compressed)
    // Содержит: массив VividVoxelModification (position, radius, operation)
    bool save_voxel_deltas(int64_t seed, const Vector2i &coords, const PackedByteArray &compressed_deltas);
    
    // PROFESSIONAL NOTE: Загружает воксельные дельты для чанка
    // Возвращает пустой PackedByteArray если файл не существует
    PackedByteArray load_voxel_deltas(int64_t seed, const Vector2i &coords);
    
    // PROFESSIONAL NOTE: Сохраняет готовый меш в binary формате (vertices + normals + indices + colors)
    // Формат: meshes/{seed}/chunk_{x}_{z}.mesh.bin (compressed)
    // Позволяет мгновенно загружать воксельные меши без перегенерации
    bool save_mesh_bin(int64_t seed, const Vector2i &coords, const PackedByteArray &mesh_data);
    
    // PROFESSIONAL NOTE: Загружает готовый меш из binary файла
    // Возвращает пустой PackedByteArray если файл не существует
    PackedByteArray load_mesh_bin(int64_t seed, const Vector2i &coords);
    
    // PROFESSIONAL NOTE: Проверяет наличие сохранённого меша для чанка
    bool has_mesh_bin(int64_t seed, const Vector2i &coords) const;

    // PROFESSIONAL NOTE: Возвращает seed текущего загруженного мира
    int64_t get_current_world_seed() const { return current_world_seed; }
    
    // FIX #17: Публичный сеттер для обновления seed текущего мира (вызывается из VividTerrainManager)
    void set_current_world_seed(int64_t p_seed) { current_world_seed = p_seed; }
    
    // PROFESSIONAL NOTE: Миграция старых heightmap-чанков в воксельные дельты
    // Конвертирует heightmap данные в модификации (carve_to_height) для совместимости
    int migrate_old_heightmaps_to_voxel_deltas(int64_t seed, const Ref<VividBiomeData> &biome);
    
    // PROFESSIONAL NOTE: Возвращает список чанков, которых нет в сохранении (для прегенерации)
    Array get_missing_chunks(int64_t seed, int pregen_radius) const;
};

}

#endif // VIVID_WORLD_SAVE_SYSTEM_H