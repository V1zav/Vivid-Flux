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
#include <vector>

namespace godot {

// Forward declarations
class VividBiomeData;
class VividRune;

class VividWorldSaveSystem : public Node {
    GDCLASS(VividWorldSaveSystem, Node)

private:
    // PROFESSIONAL NOTE: Мьютекс для потокобезопасного доступа к файловой системе
    mutable std::mutex io_mutex;

    // SAVE-PATH MEMO (2026-09-08): get_chunks_dir() rebuilt three Strings (and logged two
    // lines) on every single chunk write, and save_chunk() then stat'ed the directory each
    // time. Pregenerating a radius-12 world is 625 writes, so that was ~1900 String builds
    // and 625 filesystem stats for one constant path. Cached per seed; -1 = nothing cached.
    mutable int64_t cached_dir_seed = -1;
    mutable String cached_chunks_dir;
    mutable bool cached_chunks_dir_ensured = false;
    // Returns the chunks dir for `seed`, creating it on first use for that seed.
    // Caller must hold io_mutex.
    String _chunks_dir_ensured(int64_t seed) const;
    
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
    
    // Правки игрока (EDIT-PERSIST): world_dir/voxel_deltas/chunk_{x}_{z}.delta.
    // Байты непрозрачны для save system: формат, сжатие и очередь записи — VividTerrainPersistence.
    // Абсолютный путь: его же берёт воркер, который пишет файл.
    String voxel_deltas_path(int64_t seed, const Vector2i &coords) const;
    // The file is either the old one or the new one, never a half of it: written next to it and
    // renamed over it. (A power cut may still lose it: nothing forces the disk's own cache out.)
    // Plain C++ and no io_mutex, so a worker may call it; one writer per file is the caller's job.
    static bool replace_file(const String &p_path, const PackedByteArray &p_data);
    
    // PROFESSIONAL NOTE: Загружает воксельные дельты для чанка
    // Возвращает пустой PackedByteArray если файл не существует
    PackedByteArray load_voxel_deltas(int64_t seed, const Vector2i &coords);
    // SMALL-SAVES: the clock, the pits and the journal of blows are written every ten seconds, and a file costs
    // the disk and the virus scanner some milliseconds: a worker writes them, one after another in the order they
    // came. Whoever reads them or removes the folder calls this first (the loads below do it themselves).
    void finish_writes();
    // WORLD-CLOCK: world_clock.json {"version":1,"world_time":seconds}. Not bound.
    bool save_world_clock(int64_t seed, double p_world_time);
    bool load_world_clock(int64_t seed, double &r_world_time);
    // OPEN-WAY: water.json {"pits":[{"x","z","volume"}]}, water in pits closed off since. Not bound.
    bool save_water(int64_t seed, const Array &p_pits);
    Array load_water(int64_t seed);
    // HISTORY: blows.log, records of vivid_history::Journal one after another. Not bound.
    bool save_blows(int64_t seed, const std::vector<uint8_t> &p_records, bool p_append);
    PackedByteArray load_blows(int64_t seed);
    // Chunk coords that have a voxel_deltas file (one directory listing). Not bound.
    std::vector<Vector2i> list_voxel_delta_chunks(int64_t seed);
    
    // PROFESSIONAL NOTE: Возвращает seed текущего загруженного мира
    int64_t get_current_world_seed() const { return current_world_seed; }
    
    // FIX #17: Публичный сеттер для обновления seed текущего мира (вызывается из VividTerrainManager)
    void set_current_world_seed(int64_t p_seed) { current_world_seed = p_seed; }

private:
    struct SmallWrite { String path; PackedByteArray data; bool append; };
    std::vector<SmallWrite> small_writes; // still to do
    std::mutex small_mutex;
    bool small_busy = false;   // a worker goes through them
    int64_t small_task = -1;   // the last one, not waited for yet; main thread
    void _write_later(const String &p_path, const PackedByteArray &p_data, bool p_append);
    static void _run_small_writes(void *p_self);
};

}

#endif // VIVID_WORLD_SAVE_SYSTEM_H