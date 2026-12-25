#include "vivid_world_save_system.h"
#include "../../core/vivid_log.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace godot;

// ========================================================================
// PROFESSIONAL NOTE: Конструктор / Деструктор
// ========================================================================

VividWorldSaveSystem::VividWorldSaveSystem() {
    current_world_seed = -1;
}

VividWorldSaveSystem::~VividWorldSaveSystem() { finish_writes(); }

// ========================================================================
// PROFESSIONAL NOTE: Определение базовой директории сохранений
// Editor → res://saves/
// Runtime → {executable_dir}/saves/
// ========================================================================

String VividWorldSaveSystem::_resolve_base_save_dir() const {
    String user_dir = "user://";

    #ifdef TOOLS_ENABLED
    String resolved = ProjectSettings::get_singleton()->globalize_path(user_dir);
    VIVID_LOG_HOT("[PATH-DEBUG] _resolve_base_save_dir: user:// → resolved: ", resolved);
    #endif
    
    return user_dir + "saves/";
}

String VividWorldSaveSystem::get_base_save_dir() const {
    return _resolve_base_save_dir();
}

String VividWorldSaveSystem::get_world_dir(int64_t seed) const {
    return _resolve_base_save_dir() + String("worlds/world_") + String::num_int64(seed) + String("/");
}

String VividWorldSaveSystem::get_chunks_dir(int64_t seed) const {
    return get_world_dir(seed) + String("chunks/");
}

// ========================================================================
// PROFESSIONAL NOTE: Утилиты для работы с директориями
// ========================================================================

bool VividWorldSaveSystem::_ensure_directory(const String &path) const {
    // PROFESSIONAL NOTE: make_dir_recursive_absolute возвращает Error, а не bool
    if (DirAccess::dir_exists_absolute(path)) {
        return true;
    }
    Error err = DirAccess::make_dir_recursive_absolute(path);
    return err == OK;
}

// ========================================================================
// PROFESSIONAL NOTE: Timestamp для metadata
// ========================================================================

String VividWorldSaveSystem::get_timestamp() const {
    Dictionary dt = Time::get_singleton()->get_datetime_dict_from_system();
    String ts = String::num_int64(dt["year"]) + String("-") +
                String::num_int64(dt["month"]).lpad(2, "0") + String("-") +
                String::num_int64(dt["day"]).lpad(2, "0") + String(" ") +
                String::num_int64(dt["hour"]).lpad(2, "0") + String(":") +
                String::num_int64(dt["minute"]).lpad(2, "0") + String(":") +
                String::num_int64(dt["second"]).lpad(2, "0");
    return ts;
}

// ========================================================================
// PROFESSIONAL NOTE: Вспомогательная функция для форматирования float с контролируемой точностью
// Используем 6 знаков после запятой — достаточно для идентификации параметров,
// но избегаем проблем с float precision при сравнении
// ========================================================================

static String _fmt_float(float val) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.6f", val);
    return String(buf);
}

// ========================================================================
// PROFESSIONAL NOTE: Вспомогательная функция для сериализации одного шума в строку хеша
// Включает ВСЕ параметры, реально влияющие на генерацию высот
// ========================================================================

static String _noise_to_hash_string(const String &name, const Ref<FastNoiseLite> &noise) {
    if (noise.is_null()) {
        return String(name) + String(":null|");
    }
    
    // PROFESSIONAL NOTE: Порядок полей фиксирован для воспроизводимости
    String s = String(name) + String(":");
    s = s + String::num_int64((int)noise->get_noise_type()) + String(",");
    s = s + String::num_int64(noise->get_seed()) + String(",");
    s = s + _fmt_float(noise->get_frequency()) + String(",");
    s = s + String::num_int64((int)noise->get_fractal_type()) + String(",");
    s = s + String::num_int64(noise->get_fractal_octaves()) + String(",");
    s = s + _fmt_float(noise->get_fractal_lacunarity()) + String(",");
    s = s + _fmt_float(noise->get_fractal_gain()) + String(",");
    s = s + _fmt_float(noise->get_fractal_weighted_strength()) + String(",");
    s = s + _fmt_float(noise->get_fractal_ping_pong_strength()) + String(",");

    // HASH COVERAGE FIX (2026-09-08): domain-warp and cellular settings were not hashed, so
    // retuning them left the hash unchanged, the saved world loaded from disk, and the edits
    // silently did nothing. Anything calculate_height() can see must be in here.
    s = s + String::num_int64((int)noise->get_cellular_distance_function()) + String(",");
    s = s + String::num_int64((int)noise->get_cellular_return_type()) + String(",");
    s = s + _fmt_float(noise->get_cellular_jitter()) + String(",");
    s = s + String::num_int64(noise->is_domain_warp_enabled() ? 1 : 0) + String(",");
    s = s + String::num_int64((int)noise->get_domain_warp_type()) + String(",");
    s = s + _fmt_float(noise->get_domain_warp_amplitude()) + String(",");
    s = s + _fmt_float(noise->get_domain_warp_frequency()) + String(",");
    s = s + String::num_int64((int)noise->get_domain_warp_fractal_type()) + String(",");
    s = s + String::num_int64(noise->get_domain_warp_fractal_octaves()) + String(",");
    s = s + _fmt_float(noise->get_domain_warp_fractal_lacunarity()) + String(",");
    s = s + _fmt_float(noise->get_domain_warp_fractal_gain()) + String("|");

    return s;
}

// ========================================================================
// PROFESSIONAL NOTE: Вычисление hash параметров биома
// Включает ВСЕ параметры, реально влияющие на calculate_height():
//   - Все скалярные параметры (seed, ratios, multipliers, weights)
//   - Все значимые поля ВСЕХ FastNoiseLite (noise_type, seed, frequency, fractal_*)
//   - refraction_mode (влияет на _update_thresholds → plains_edge, hills_edge)
// 
// PROFESSIONAL NOTE: Порядок конкатенации строго фиксирован.
// Любое изменение порядка приведёт к другому хешу → инвалидация мира.
// ========================================================================

String VividWorldSaveSystem::compute_biome_hash(const Ref<VividBiomeData> &biome) const {
    if (biome.is_null()) return String("null");
    
    // PROFESSIONAL NOTE: Скалярные параметры (порядок фиксирован!)
    String hash_str;
    // GEN-VERSION: a changed height function must not load heights cached by the old one.
    hash_str += String("gen=") + String::num_int64(vivid_landform::GENERATOR_VERSION) + "|";
    hash_str += String("seed=") + String::num_int64(biome->get_seed()) + "|";
    hash_str += String("hm=") + _fmt_float(biome->get_height_multiplier()) + "|";
    hash_str += String("pr=") + _fmt_float(biome->get_plains_ratio()) + "|";
    hash_str += String("hr=") + _fmt_float(biome->get_hills_ratio()) + "|";
    hash_str += String("mr=") + _fmt_float(biome->get_mountains_ratio()) + "|";
    hash_str += String("wa=") + _fmt_float(biome->get_water_amount()) + "|";
    hash_str += String("oi=") + _fmt_float(biome->get_overhang_intensity()) + "|";
    hash_str += String("dw=") + _fmt_float(biome->get_detail_weight()) + "|";
    hash_str += String("ew=") + _fmt_float(biome->get_erosion_weight()) + "|";
    hash_str += String("rm=") + String::num_int64((int)biome->get_refraction_mode()) + "|";
    // FANTASY SHAPING (2026-08-12): include the new shaping knobs so changing them in the Inspector
    // invalidates the saved world and regenerates terrain (otherwise the world loads from disk and
    // the sliders appear to do nothing).
    hash_str += String("tr=") + _fmt_float(biome->get_terrace_ratio()) + "|";
    hash_str += String("plr=") + _fmt_float(biome->get_plateau_ratio()) + "|";
    hash_str += String("cr=") + _fmt_float(biome->get_canyon_ratio()) + "|";
    hash_str += String("ts=") + _fmt_float(biome->get_terrace_strength()) + "|";
    hash_str += String("th=") + _fmt_float(biome->get_terrace_height()) + "|";
    hash_str += String("pa=") + _fmt_float(biome->get_plateau_amount()) + "|";
    hash_str += String("ph=") + _fmt_float(biome->get_plateau_height()) + "|";
    hash_str += String("cd=") + _fmt_float(biome->get_canyon_depth()) + "|";
    hash_str += String("cw=") + _fmt_float(biome->get_canyon_width()) + "|";
    hash_str += String("br=") + _fmt_float(biome->get_basin_ratio()) + "|";
    hash_str += String("bd=") + _fmt_float(biome->get_basin_depth()) + "|";
    hash_str += String("blr=") + _fmt_float(biome->get_badlands_ratio()) + "|";
    hash_str += String("bls=") + _fmt_float(biome->get_badlands_strength()) + "|";
    hash_str += String("bar=") + _fmt_float(biome->get_basalt_ratio()) + "|";
    hash_str += String("bah=") + _fmt_float(biome->get_basalt_height()) + "|";
    hash_str += String("glr=") + _fmt_float(biome->get_glacier_ratio()) + "|";
    hash_str += String("gld=") + _fmt_float(biome->get_glacier_depth()) + "|";
    hash_str += String("far=") + _fmt_float(biome->get_facets_ratio()) + "|";
    hash_str += String("fah=") + _fmt_float(biome->get_facets_height()) + "|";

    // PROFESSIONAL NOTE: Параметры шумов (порядок фиксирован!)
    hash_str = hash_str + _noise_to_hash_string("base", biome->get_base_noise());
    hash_str = hash_str + _noise_to_hash_string("detail", biome->get_detail_noise());
    hash_str = hash_str + _noise_to_hash_string("erosion", biome->get_erosion_noise());
    hash_str = hash_str + _noise_to_hash_string("attribute", biome->get_attribute_noise());
    hash_str = hash_str + _noise_to_hash_string("overhang", biome->get_overhang_noise());
    
    String result_hash = hash_str.md5_text();
    VIVID_LOG_HOT("[SAVE-DEBUG] compute_biome_hash → ", result_hash);
    
    return result_hash;
}

// ========================================================================
// PROFESSIONAL NOTE: Сериализация VividBiomeData → Dictionary
// ========================================================================

Dictionary VividWorldSaveSystem::_biome_to_dict(const Ref<VividBiomeData> &biome) const {
    Dictionary dict;
    if (biome.is_null()) return dict;
    
    dict["seed"] = biome->get_seed();
    dict["height_multiplier"] = biome->get_height_multiplier();
    dict["overhang_intensity"] = biome->get_overhang_intensity();
    dict["plains_ratio"] = biome->get_plains_ratio();
    dict["hills_ratio"] = biome->get_hills_ratio();
    dict["mountains_ratio"] = biome->get_mountains_ratio();
    dict["water_amount"] = biome->get_water_amount();
    dict["detail_weight"] = biome->get_detail_weight();
    dict["erosion_weight"] = biome->get_erosion_weight();
    dict["refraction_mode"] = (int)biome->get_refraction_mode();
    dict["biome_hash"] = compute_biome_hash(biome);
    
    // PROFESSIONAL NOTE: Сохраняем параметры noise генераторов
    Ref<FastNoiseLite> base_noise = biome->get_base_noise();
    if (base_noise.is_valid()) {
        Dictionary noise_dict;
        noise_dict["noise_type"] = (int)base_noise->get_noise_type();
        noise_dict["frequency"] = base_noise->get_frequency();
        noise_dict["octaves"] = base_noise->get_fractal_octaves();
        noise_dict["lacunarity"] = base_noise->get_fractal_lacunarity();
        noise_dict["persistence"] = base_noise->get_fractal_gain();
        noise_dict["seed"] = base_noise->get_seed();
        dict["base_noise"] = noise_dict;
    }
    
    return dict;
}

bool VividWorldSaveSystem::_dict_to_biome_params(const Dictionary &dict, Dictionary &out_params) const {
    if (!dict.has("seed")) return false;
    out_params = dict;
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: WORLD METADATA — сохранение
// ========================================================================

bool VividWorldSaveSystem::save_world_metadata(
    int64_t seed,
    const Ref<VividBiomeData> &biome,
    int pregen_radius,
    const HashMap<Vector2i, PackedFloat32Array> &heightmap_cache
) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String world_dir = get_world_dir(seed);
    String meta_path = world_dir + String("metadata.json");
    
    VIVID_LOG_HOT("[SAVE-DEBUG] save_world_metadata → path: ", meta_path);
    
    if (!_ensure_directory(world_dir)) {
        VIVID_ERR("[SAVE-DEBUG] FAILED to create world directory: ", world_dir);
        return false;
    }
    
    Dictionary meta;
    meta["version"] = 2;
    meta["seed"] = seed;
    // PROFESSIONAL NOTE: Сохраняем реальный chunk_size из кэша (может отличаться от 32)
    meta["chunk_size"] = heightmap_cache.size() > 0 ? 
        (int)sqrt((double)heightmap_cache.begin()->value.size()) - 1 : 32;
    meta["pregenerate_radius"] = pregen_radius;
    meta["generated_at"] = get_timestamp();
    meta["biome_hash"] = compute_biome_hash(biome);
    
    PackedStringArray chunk_list;
    for (const KeyValue<Vector2i, PackedFloat32Array> &pair : heightmap_cache) {
        chunk_list.append(String::num_int64(pair.key.x) + String("_") + String::num_int64(pair.key.y));
    }
    meta["total_chunks"] = chunk_list.size();
    meta["chunk_list"] = chunk_list;
    
    String json_string = JSON::stringify(meta, "  ");
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::WRITE);
    if (file.is_null()) {
        VIVID_ERR("[SAVE-DEBUG] FAILED to open metadata file: ", meta_path);
        return false;
    }
    
    file->store_string(json_string);
    file->close();
    
    VIVID_LOG_HOT("[SAVE-DEBUG] metadata.json SAVED OK → ", meta_path, " chunks=", chunk_list.size());
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: WORLD METADATA — загрузка
// ========================================================================

bool VividWorldSaveSystem::load_world_metadata(int64_t expected_seed, Dictionary &out_meta) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String meta_path = get_world_dir(expected_seed) + String("metadata.json");
    
    VIVID_LOG_HOT("[LOAD-DEBUG] load_world_metadata → checking path: ", meta_path);
    VIVID_LOG_HOT("[LOAD-DEBUG] File exists: ", FileAccess::file_exists(meta_path) ? "YES" : "NO");
    
    if (!FileAccess::file_exists(meta_path)) {
        VIVID_LOG_HOT("[LOAD-DEBUG] metadata.json NOT FOUND at: ", meta_path);
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null()) {
        VIVID_ERR("[LOAD-DEBUG] FAILED to open metadata file: ", meta_path);
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    Error err = json->parse(json_string);
    if (err != OK) {
        VIVID_ERR("[LOAD-DEBUG] Failed to parse metadata.json");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        VIVID_ERR("[LOAD-DEBUG] metadata.json is not a valid dictionary");
        return false;
    }
    
    out_meta = result;
    
    if ((int64_t)out_meta["seed"] != expected_seed) {
        VIVID_LOG_HOT("[LOAD-DEBUG] Seed mismatch: expected=", expected_seed, " found=", (int64_t)out_meta["seed"]);
        return false;
    }
    
    int version = out_meta.has("version") ? (int)out_meta["version"] : 1;
    if (version < 2) {
        VIVID_LOG_HOT("[LOAD-DEBUG] Old save version ", version, ", regenerating");
        return false;
    }
    
    VIVID_LOG_HOT("[LOAD-DEBUG] metadata.json LOADED OK → seed=", expected_seed, 
        " chunks=", (int)out_meta["total_chunks"],
        " biome_hash=", (String)out_meta["biome_hash"]);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: Проверка существования мира
// ========================================================================

bool VividWorldSaveSystem::world_exists(int64_t seed) const {
    String meta_path = get_world_dir(seed) + String("metadata.json");
    bool exists = FileAccess::file_exists(meta_path);
    VIVID_LOG_HOT("[PATH-DEBUG] world_exists(seed=", seed, ") → ", meta_path, " → ", exists ? "YES" : "NO");
    return exists;
}

// ========================================================================
// PROFESSIONAL NOTE: get_saved_chunk_size — возвращает chunk_size из metadata
// Используется для миграции при изменении chunk_size
// ========================================================================

int VividWorldSaveSystem::get_saved_chunk_size(int64_t seed) const {
    String meta_path = get_world_dir(seed) + String("metadata.json");
    
    if (!FileAccess::file_exists(meta_path)) {
        return 32; // Default
    }
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null()) {
        return 32;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        return 32;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        return 32;
    }
    
    Dictionary meta = result;
    if (meta.has("chunk_size")) {
        return (int)meta["chunk_size"];
    }
    
    return 32;
}

// ========================================================================
// PROFESSIONAL NOTE: is_world_fully_saved — проверяет полноту сохранения мира
//
// Возвращает true ТОЛЬКО если:
//   1. metadata.json существует
//   2. biome_params.json существует
//   3. total_chunks в metadata >= 625 (полное прегенерация для радиуса 12)
//
// Это различает:
//   - Частичный мир (1-2 чанка без metadata) → возвращает false → полная генерация
//   - Полный мир (625 чанков + metadata + biome_params) → возвращает true → загрузка с диска
// ========================================================================

// PROFESSIONAL NOTE (CRITICAL FIX): is_world_fully_saved — проверяет РЕАЛЬНОЕ количество файлов
//
// Старая версия проверяла только total_chunks в metadata.json, что приводило к ложному
// положительному результату когда metadata показывала 625 чанков, но на диске было только 309.
//
// Новая версия проверяет:
//   1. metadata.json существует
//   2. biome_params.json существует
//   3. РЕАЛЬНОЕ количество .bin файлов в chunks/ директории
//   4. Количество файлов >= 90% от expected_chunks (допускаем небольшие потери)
bool VividWorldSaveSystem::is_world_fully_saved(int64_t seed) const {
    String world_dir = get_world_dir(seed);
    String meta_path = world_dir + String("metadata.json");
    String params_path = world_dir + String("biome_params.json");
    String chunks_dir = get_chunks_dir(seed);
    
    // PROFESSIONAL NOTE: metadata.json должен существовать
    if (!FileAccess::file_exists(meta_path)) {
        VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): metadata.json NOT FOUND → partial");
        return false;
    }
    
    // PROFESSIONAL NOTE: biome_params.json должен существовать
    if (!FileAccess::file_exists(params_path)) {
        VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): biome_params.json NOT FOUND → partial");
        return false;
    }
    
    // PROFESSIONAL NOTE: Читаем metadata для получения expected_chunks
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null()) {
        VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): FAILED to open metadata → partial");
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): FAILED to parse metadata → partial");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): metadata not a dict → partial");
        return false;
    }
    
    Dictionary meta = result;
    if (!meta.has("total_chunks")) {
        VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): no total_chunks field → partial");
        return false;
    }
    
    int expected_chunks = (int)meta["total_chunks"];
    
    // ===== PROFESSIONAL NOTE: РЕАЛЬНАЯ ПРОВЕРКА ФАЙЛОВ НА ДИСКЕ =====
    // Считаем .bin файлы в chunks/ директории
    int actual_bin_count = 0;
    
    if (DirAccess::dir_exists_absolute(chunks_dir)) {
        Ref<DirAccess> dir = DirAccess::open(chunks_dir);
        if (dir.is_valid()) {
            dir->list_dir_begin();
            String file_name = dir->get_next();
            while (!file_name.is_empty()) {
                if (!dir->current_is_dir() && file_name.ends_with(".bin")) {
                    actual_bin_count++;
                }
                file_name = dir->get_next();
            }
            dir->list_dir_end();
        }
    }
    
    // PROFESSIONAL NOTE: Требуем минимум 90% чанков для валидности
    // Это допускает небольшие потери из-за прерывания сохранения
    const float MIN_COMPLETION_RATIO = 0.9f;
    int min_required = (int)(expected_chunks * MIN_COMPLETION_RATIO);
    bool fully_saved = (actual_bin_count >= min_required);
    
    VIVID_LOG("[CHECK] is_world_fully_saved(seed=", seed, "): actual=", actual_bin_count,
        " expected=", expected_chunks, " min_required=", min_required,
        " ratio=", (float)actual_bin_count / (float)expected_chunks,
        " → ", fully_saved ? "FULL" : "PARTIAL");
    
    return fully_saved;
}

// ========================================================================
// PROFESSIONAL NOTE: CHUNK DATA — сохранение в binary формате
// ========================================================================

// Caller must hold io_mutex.
String VividWorldSaveSystem::_chunks_dir_ensured(int64_t seed) const {
    if (cached_dir_seed != seed) {
        cached_chunks_dir = get_chunks_dir(seed);
        cached_dir_seed = seed;
        cached_chunks_dir_ensured = false;
    }
    if (!cached_chunks_dir_ensured) {
        cached_chunks_dir_ensured = _ensure_directory(cached_chunks_dir);
    }
    return cached_chunks_dir;
}

bool VividWorldSaveSystem::save_chunk(int64_t seed, const Vector2i &coords, const PackedFloat32Array &height_data) {
    std::lock_guard<std::mutex> lock(io_mutex);

    String chunks_dir = _chunks_dir_ensured(seed);
    if (!cached_chunks_dir_ensured) {
        VIVID_ERR("[SAVE-DEBUG] FAILED to create chunks dir: ", chunks_dir);
        return false;
    }

    String file_path = chunks_dir + String("chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".bin");

    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::WRITE);
    if (file.is_null()) {
        VIVID_ERR("[SAVE-DEBUG] FAILED to open chunk file: ", file_path);
        return false;
    }
    
    const float *data_ptr = height_data.ptr();
    int data_size = height_data.size();
    file->store_buffer(reinterpret_cast<const uint8_t *>(data_ptr), data_size * sizeof(float));
    file->close();

    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: CHUNK DATA — загрузка из binary формата
// ========================================================================

bool VividWorldSaveSystem::load_chunk(int64_t seed, const Vector2i &coords, PackedFloat32Array &out_data) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String file_path = _chunks_dir_ensured(seed) + String("chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".bin");
    
    if (!FileAccess::file_exists(file_path)) {
        VIVID_LOG_HOT("[LOAD-DEBUG] chunk file NOT FOUND: ", file_path);
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
    if (file.is_null()) {
        VIVID_ERR("[LOAD-DEBUG] FAILED to open chunk file: ", file_path);
        return false;
    }
    
    uint64_t file_size = file->get_length();
    int expected_floats = file_size / sizeof(float);
    
    out_data.resize(expected_floats);
    float *data_ptr = out_data.ptrw();
    
    PackedByteArray raw_data = file->get_buffer(file_size);
    file->close();
    
    if (raw_data.size() < file_size) {
        VIVID_ERR("[LOAD-DEBUG] chunk file too small: ", file_path);
        return false;
    }
    
    memcpy(data_ptr, raw_data.ptr(), file_size);
    
    VIVID_LOG_HOT("[LOAD-DEBUG] chunk LOADED OK → ", file_path, " (", expected_floats, " floats)");
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: Загрузка всех чанков мира в кэш
// ========================================================================

int VividWorldSaveSystem::load_all_chunks(int64_t seed, HashMap<Vector2i, PackedFloat32Array> &out_cache) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String meta_path = get_world_dir(seed) + String("metadata.json");
    
    VIVID_LOG_HOT("[LOAD-DEBUG] load_all_chunks → checking metadata at: ", meta_path);
    
    if (!FileAccess::file_exists(meta_path)) {
        VIVID_LOG_HOT("[LOAD-DEBUG] metadata.json not found, returning 0");
        return 0;
    }
    
    Ref<FileAccess> meta_file = FileAccess::open(meta_path, FileAccess::READ);
    if (meta_file.is_null()) {
        VIVID_ERR("[LOAD-DEBUG] FAILED to open metadata: ", meta_path);
        return 0;
    }
    
    String json_string = meta_file->get_as_text();
    meta_file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        VIVID_ERR("[LOAD-DEBUG] Failed to parse metadata.json");
        return 0;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        VIVID_ERR("[LOAD-DEBUG] metadata.json is not a dictionary");
        return 0;
    }
    
    Dictionary meta = result;
    
    if (!meta.has("chunk_list")) {
        VIVID_ERR("[LOAD-DEBUG] metadata.json has no chunk_list");
        return 0;
    }
    
    PackedStringArray chunk_list = meta["chunk_list"];
    String chunks_dir = get_chunks_dir(seed);
    int loaded = 0;
    
    VIVID_LOG_HOT("[LOAD-DEBUG] Loading ", chunk_list.size(), " chunks from: ", chunks_dir);
    
    for (int i = 0; i < chunk_list.size(); i++) {
        String coords_str = chunk_list[i];
        int underscore_pos = coords_str.find("_");
        if (underscore_pos < 0) continue;
        
        int cx = coords_str.substr(0, underscore_pos).to_int();
        int cz = coords_str.substr(underscore_pos + 1).to_int();
        Vector2i coords(cx, cz);
        
        String file_path = chunks_dir + String("chunk_") + coords_str + String(".bin");
        
        if (!FileAccess::file_exists(file_path)) {
            VIVID_LOG_HOT("[LOAD-DEBUG] chunk file missing: ", file_path);
            continue;
        }
        
        Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
        if (file.is_null()) continue;
        
        uint64_t file_size = file->get_length();
        int expected_floats = file_size / sizeof(float);
        
        PackedFloat32Array data;
        data.resize(expected_floats);
        float *data_ptr = data.ptrw();
        
        PackedByteArray raw_data = file->get_buffer(file_size);
        file->close();
        
        if (raw_data.size() < file_size) continue;
        
        memcpy(data_ptr, raw_data.ptr(), file_size);
        out_cache[coords] = data;
        loaded++;
    }
    
    VIVID_LOG_HOT("[LOAD-DEBUG] load_all_chunks DONE: ", loaded, "/", chunk_list.size(), " chunks loaded into heightmap_cache");
    return loaded;
}

// ========================================================================
// PROFESSIONAL NOTE: try_load_existing_world — попытка загрузить существующий мир
//
// Порядок проверки:
//   1. metadata.json существует?
//   2. seed совпадает?
//   3. biome_hash совпадает? (через validate_biome_compatibility)
//   4. Загружаем все чанки в out_cache через load_all_chunks()
//
// При успехе → true, out_cache полностью заполнен
// При неудаче → false, out_cache НЕ изменён (caller может генерировать заново)
// ========================================================================

bool VividWorldSaveSystem::try_load_existing_world(
    int64_t seed,
    const Ref<VividBiomeData> &biome,
    HashMap<Vector2i, PackedFloat32Array> &out_cache
) {
    VIVID_LOG("[LOAD] try_load_existing_world(seed=", seed, ") — checking for valid saved world...");
    
    // PROFESSIONAL NOTE: Шаг 1 — metadata.json существует?
    Dictionary meta;
    if (!load_world_metadata(seed, meta)) {
        VIVID_LOG("[LOAD] try_load_existing_world: metadata.json missing or invalid → full generation required");
        return false;
    }
    
    // PROFESSIONAL NOTE: Шаг 2 — biome_hash совпадает?
    if (!validate_biome_compatibility(seed, biome)) {
        VIVID_LOG("[LOAD] try_load_existing_world: biome_hash MISMATCH → full generation required");
        return false;
    }
    
    // PROFESSIONAL NOTE: Шаг 3 — загружаем все чанки в кэш
    // Важно: передаём ссылку на out_cache, НЕ на внутренний кэш
    int loaded = load_all_chunks(seed, out_cache);
    
    if (loaded <= 0) {
        VIVID_ERR("[LOAD] try_load_existing_world: biome OK but 0 chunks loaded → corrupted save? full generation required");
        return false;
    }
    
    VIVID_LOG_HOT("[PREGEN] World successfully restored from disk. Chunks in cache: ", loaded);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: BIOME PARAMS — сохранение
// ========================================================================

bool VividWorldSaveSystem::save_biome_params(int64_t seed, const Ref<VividBiomeData> &biome) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String world_dir = get_world_dir(seed);
    String params_path = world_dir + String("biome_params.json");
    
    VIVID_LOG_HOT("[SAVE-DEBUG] save_biome_params → path: ", params_path);
    
    if (!_ensure_directory(world_dir)) {
        VIVID_ERR("[SAVE-DEBUG] FAILED to create world dir: ", world_dir);
        return false;
    }
    
    Dictionary biome_dict = _biome_to_dict(biome);
    String json_string = JSON::stringify(biome_dict, "  ");
    
    Ref<FileAccess> file = FileAccess::open(params_path, FileAccess::WRITE);
    if (file.is_null()) {
        VIVID_ERR("[SAVE-DEBUG] FAILED to open biome_params: ", params_path);
        return false;
    }
    
    file->store_string(json_string);
    file->close();
    
    VIVID_LOG_HOT("[SAVE-DEBUG] biome_params.json SAVED OK → ", params_path);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: BIOME PARAMS — загрузка
// ========================================================================

bool VividWorldSaveSystem::load_biome_params(int64_t seed, Dictionary &out_params) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String params_path = get_world_dir(seed) + String("biome_params.json");
    
    VIVID_LOG_HOT("[LOAD-DEBUG] load_biome_params → checking: ", params_path);
    VIVID_LOG_HOT("[LOAD-DEBUG] File exists: ", FileAccess::file_exists(params_path) ? "YES" : "NO");
    
    if (!FileAccess::file_exists(params_path)) {
        VIVID_LOG_HOT("[LOAD-DEBUG] biome_params.json NOT FOUND: ", params_path);
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(params_path, FileAccess::READ);
    if (file.is_null()) {
        VIVID_ERR("[LOAD-DEBUG] FAILED to open biome_params: ", params_path);
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        VIVID_ERR("[LOAD-DEBUG] Failed to parse biome_params.json");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        VIVID_ERR("[LOAD-DEBUG] biome_params.json is not a dictionary");
        return false;
    }
    
    out_params = result;
    
    String saved_hash = out_params.has("biome_hash") ? (String)out_params["biome_hash"] : "N/A";
    VIVID_LOG_HOT("[LOAD-DEBUG] biome_params.json LOADED OK → biome_hash=", saved_hash);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: Проверка совместимости параметров биома
// ========================================================================

bool VividWorldSaveSystem::validate_biome_compatibility(int64_t seed, const Ref<VividBiomeData> &biome) const {
    String params_path = get_world_dir(seed) + String("biome_params.json");
    
    VIVID_LOG_HOT("[LOAD-DEBUG] validate_biome_compatibility → checking: ", params_path);
    
    if (!FileAccess::file_exists(params_path)) {
        VIVID_LOG_HOT("[LOAD-DEBUG] biome_params.json NOT FOUND for validation");
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(params_path, FileAccess::READ);
    if (file.is_null()) {
        VIVID_ERR("[LOAD-DEBUG] FAILED to open biome_params for validation");
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        VIVID_ERR("[LOAD-DEBUG] Failed to parse biome_params for validation");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        VIVID_ERR("[LOAD-DEBUG] biome_params is not a dictionary");
        return false;
    }
    
    Dictionary saved_params = result;
    
    if (!saved_params.has("biome_hash")) {
        VIVID_LOG_HOT("[LOAD-DEBUG] biome_params has NO biome_hash field");
        return false;
    }
    
    String saved_hash = saved_params["biome_hash"];
    String current_hash = compute_biome_hash(biome);
    
    bool compatible = (saved_hash == current_hash);
    VIVID_LOG_HOT("[LOAD-DEBUG] validate_biome_compatibility: saved_hash=", saved_hash, 
        " current_hash=", current_hash, " → ", compatible ? "MATCH" : "MISMATCH");
    
    return compatible;
}

// ========================================================================
// PROFESSIONAL NOTE: PLAYER DATA — сохранение
// ========================================================================

bool VividWorldSaveSystem::save_player_data(int64_t seed, const Vector3 &position, int spectrum) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String world_dir = get_world_dir(seed);
    if (!_ensure_directory(world_dir)) return false;
    
    Dictionary player_dict;
    
    Dictionary pos_dict;
    pos_dict["x"] = position.x;
    pos_dict["y"] = position.y;
    pos_dict["z"] = position.z;
    player_dict["position"] = pos_dict;
    
    player_dict["spectrum"] = spectrum;
    player_dict["saved_at"] = get_timestamp();
    
    String json_string = JSON::stringify(player_dict, "  ");
    
    String player_path = world_dir + String("player_data.json");
    Ref<FileAccess> file = FileAccess::open(player_path, FileAccess::WRITE);
    if (file.is_null()) return false;
    
    file->store_string(json_string);
    file->close();
    
    VIVID_LOG_HOT("[SAVE-DEBUG] player_data.json SAVED OK → ", player_path);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: PLAYER DATA — загрузка
// ========================================================================

bool VividWorldSaveSystem::load_player_data(int64_t seed, Vector3 &out_position, int &out_spectrum) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String player_path = get_world_dir(seed) + String("player_data.json");
    
    if (!FileAccess::file_exists(player_path)) return false;
    
    Ref<FileAccess> file = FileAccess::open(player_path, FileAccess::READ);
    if (file.is_null()) return false;
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) return false;
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) return false;
    
    Dictionary player_dict = result;
    
    if (!player_dict.has("position") || !player_dict.has("spectrum")) return false;
    
    Dictionary pos_dict = player_dict["position"];
    out_position = Vector3(pos_dict["x"], pos_dict["y"], pos_dict["z"]);
    out_spectrum = player_dict["spectrum"];
    
    VIVID_LOG_HOT("[LOAD-DEBUG] player_data.json LOADED OK → pos=", out_position);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: delete_world_folder — физическое удаление папки мира с диска
//
// Единственное место, где удаляются файлы с диска.
// Вызывается ТОЛЬКО при реальном изменении biome_hash (noise, ratios, refraction_mode).
// НИКОГДА при простой смене seed — каждый seed хранит свою папку навсегда.
// ========================================================================

bool VividWorldSaveSystem::delete_world_folder(int64_t seed) {
    finish_writes();
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String world_dir = get_world_dir(seed);
    
    VIVID_LOG_HOT("[SAVE-DEBUG] delete_world_folder(seed=", seed, ") → deleting: ", world_dir);
    
    if (!DirAccess::dir_exists_absolute(world_dir)) {
        VIVID_LOG_HOT("[SAVE-DEBUG] World dir does not exist, nothing to delete: ", world_dir);
        return true;
    }
    
    // PROFESSIONAL NOTE: Удаляем файлы чанков
    String chunks_dir = get_chunks_dir(seed);
    if (DirAccess::dir_exists_absolute(chunks_dir)) {
        Ref<DirAccess> dir = DirAccess::open(chunks_dir);
        if (dir.is_valid()) {
            dir->list_dir_begin();
            String file_name = dir->get_next();
            while (!file_name.is_empty()) {
                if (!dir->current_is_dir()) {
                    dir->remove(file_name);
                }
                file_name = dir->get_next();
            }
            dir->list_dir_end();
            DirAccess::remove_absolute(chunks_dir);
        }
    }
    
    // PROFESSIONAL NOTE: Удаляем метаданные и параметры
    DirAccess::remove_absolute(world_dir + String("metadata.json"));
    DirAccess::remove_absolute(world_dir + String("biome_params.json"));
    DirAccess::remove_absolute(world_dir + String("player_data.json"));
    DirAccess::remove_absolute(world_dir);
    
    VIVID_LOG_HOT("[SAVE-DEBUG] World folder ", seed, " DELETED OK from: ", world_dir);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: clear_caches_for_seed — очистка in-memory кэшей
//
// НЕ удаляет файлы с диска. Безопасно вызывать при смене seed.
// После вызова мир можно перезагрузить с диска через try_load_existing_world().
// ========================================================================

void VividWorldSaveSystem::clear_caches_for_seed(int64_t seed) {
    VIVID_LOG_HOT("[SAVE-DEBUG] clear_caches_for_seed(seed=", seed, ") — memory caches cleared (disk NOT affected)");
    // PROFESSIONAL NOTE: Метод вызывается из VividTerrainManager, который чистит
    // heightmap_cache и edge_height_cache. Здесь мы только логируем.
    // При необходимости можно расширить для очистки внутренних кэшей save_system.
}

// ========================================================================
// PROFESSIONAL NOTE: delete_saved_world — публичный метод для ручного удаления мира
//
// Используется из UI/инструментов для явного удаления сохранённого мира.
// ========================================================================

void VividWorldSaveSystem::delete_saved_world(int64_t seed) {
    VIVID_LOG_HOT("[SAVE-DEBUG] delete_saved_world(seed=", seed, ") — manual deletion requested");
    delete_world_folder(seed);
}

// ========================================================================
// PROFESSIONAL NOTE: Очистка кэша текущего мира
// ========================================================================

void VividWorldSaveSystem::clear_current_world() {
    current_world_seed = -1;
    current_world_dir = String();
}

// ========================================================================
// PROFESSIONAL NOTE: VOXEL DELTAS — сохранение сжатых модификаций
// ========================================================================

String VividWorldSaveSystem::voxel_deltas_path(int64_t seed, const Vector2i &coords) const {
    return ProjectSettings::get_singleton()->globalize_path(get_world_dir(seed) + String("voxel_deltas/chunk_") +
                                                            String::num_int64(coords.x) + String("_") +
                                                            String::num_int64(coords.y) + String(".delta"));
}

bool VividWorldSaveSystem::replace_file(const String &p_path, const PackedByteArray &p_data) {
    namespace fs = std::filesystem;
    const fs::path target = fs::u8path(p_path.utf8().get_data());
    fs::path part = target;
    part += ".tmp";
    std::error_code err;
    fs::create_directories(target.parent_path(), err);
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(p_data.ptr()), (std::streamsize)p_data.size());
        out.close();
        if (!out) { // the disk is full: what was there before stays
            fs::remove(part, err);
            return false;
        }
    }
    for (int attempt = 0; attempt < 5; attempt++) { // Windows: a scanner or the editor may hold the old one for a moment
        if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        fs::rename(part, target, err);
        if (!err) return true;
    }
    fs::remove(part, err);
    return false;
}

void VividWorldSaveSystem::_write_later(const String &p_path, const PackedByteArray &p_data, bool p_append) {
    bool start = false;
    {
        std::lock_guard<std::mutex> lock(small_mutex);
        small_writes.push_back({ ProjectSettings::get_singleton()->globalize_path(p_path), p_data, p_append });
        start = !small_busy;
        small_busy = true;
    }
    if (!start) return;
    WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
    if (small_task >= 0) pool->wait_for_task_completion(small_task); // it has nothing left to do
    small_task = pool->add_native_task(&VividWorldSaveSystem::_run_small_writes, this);
}

void VividWorldSaveSystem::_run_small_writes(void *p_self) {
    VividWorldSaveSystem &s = *static_cast<VividWorldSaveSystem *>(p_self);
    while (true) {
        SmallWrite w;
        {
            std::lock_guard<std::mutex> lock(s.small_mutex);
            if (s.small_writes.empty()) { s.small_busy = false; return; }
            w = s.small_writes.front();
            s.small_writes.erase(s.small_writes.begin());
        }
        bool ok = false;
        if (w.append) {
            const std::filesystem::path path = std::filesystem::u8path(w.path.utf8().get_data());
            std::error_code err;
            std::filesystem::create_directories(path.parent_path(), err);
            std::ofstream out(path, std::ios::binary | std::ios::app);
            out.write(reinterpret_cast<const char *>(w.data.ptr()), (std::streamsize)w.data.size());
            out.close();
            ok = !out.fail();
        } else {
            ok = replace_file(w.path, w.data);
        }
        if (!ok) VIVID_ERR_WORKER("[SAVE] cannot write %s", w.path.utf8().get_data());
    }
}

void VividWorldSaveSystem::finish_writes() {
    if (small_task < 0) return;
    WorkerThreadPool::get_singleton()->wait_for_task_completion(small_task);
    small_task = -1;
}

bool VividWorldSaveSystem::save_world_clock(int64_t seed, double p_world_time) {
    std::lock_guard<std::mutex> lock(io_mutex);
    const String dir = get_world_dir(seed);
    Dictionary d;
    d["version"] = 1;
    d["world_time"] = p_world_time;
    _write_later(dir + String("world_clock.json"), JSON::stringify(d).to_utf8_buffer(), false);
    return true;
}

bool VividWorldSaveSystem::load_world_clock(int64_t seed, double &r_world_time) {
    finish_writes();
    std::lock_guard<std::mutex> lock(io_mutex);
    const String path = get_world_dir(seed) + String("world_clock.json");
    if (!FileAccess::file_exists(path)) return false;
    const Variant v = JSON::parse_string(FileAccess::get_file_as_string(path));
    if (v.get_type() != Variant::DICTIONARY) return false;
    const Dictionary d = v;
    if (!d.has("world_time")) return false;
    const double t = d["world_time"];
    if (!std::isfinite(t) || t < 0.0) return false;
    r_world_time = t;
    return true;
}

bool VividWorldSaveSystem::save_water(int64_t seed, const Array &p_pits) {
    std::lock_guard<std::mutex> lock(io_mutex);
    const String path = get_world_dir(seed) + String("water.json");
    if (p_pits.is_empty() && !FileAccess::file_exists(path)) return true;
    Dictionary d;
    d["version"] = 1;
    d["pits"] = p_pits;
    _write_later(path, JSON::stringify(d).to_utf8_buffer(), false);
    return true;
}

Array VividWorldSaveSystem::load_water(int64_t seed) {
    finish_writes();
    std::lock_guard<std::mutex> lock(io_mutex);
    const String path = get_world_dir(seed) + String("water.json");
    if (!FileAccess::file_exists(path)) return Array();
    const Variant v = JSON::parse_string(FileAccess::get_file_as_string(path));
    if (v.get_type() != Variant::DICTIONARY) return Array();
    const Variant pits = ((Dictionary)v).get("pits", Array());
    return pits.get_type() == Variant::ARRAY ? (Array)pits : Array();
}

bool VividWorldSaveSystem::save_blows(int64_t seed, const std::vector<uint8_t> &p_records, bool p_append) {
    std::lock_guard<std::mutex> lock(io_mutex);
    const String dir = get_world_dir(seed), path = dir + String("blows.log");
    PackedByteArray data;
    data.resize((int64_t)p_records.size());
    if (!p_records.empty()) std::memcpy(data.ptrw(), p_records.data(), p_records.size());
    _write_later(path, data, p_append);
    return true;
}

PackedByteArray VividWorldSaveSystem::load_blows(int64_t seed) {
    finish_writes();
    std::lock_guard<std::mutex> lock(io_mutex);
    const String path = get_world_dir(seed) + String("blows.log");
    return FileAccess::file_exists(path) ? FileAccess::get_file_as_bytes(path) : PackedByteArray();
}

std::vector<Vector2i> VividWorldSaveSystem::list_voxel_delta_chunks(int64_t seed) {
    std::lock_guard<std::mutex> lock(io_mutex);
    std::vector<Vector2i> out;
    const String dir = get_world_dir(seed) + String("voxel_deltas/");
    if (!DirAccess::dir_exists_absolute(dir)) return out; // no edits saved yet
    const PackedStringArray files = DirAccess::get_files_at(dir);
    for (int64_t i = 0; i < files.size(); i++) {
        const String f = files[i];
        if (!f.begins_with("chunk_") || !f.ends_with(".delta")) continue;
        const PackedStringArray parts = f.trim_prefix("chunk_").trim_suffix(".delta").split("_");
        if (parts.size() != 2 || !parts[0].is_valid_int() || !parts[1].is_valid_int()) continue;
        out.push_back(Vector2i((int)parts[0].to_int(), (int)parts[1].to_int()));
    }
    return out;
}

PackedByteArray VividWorldSaveSystem::load_voxel_deltas(int64_t seed, const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    const String file_path = voxel_deltas_path(seed, coords);
    if (!FileAccess::file_exists(file_path)) {
        return PackedByteArray();
    }
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
    if (file.is_null()) return PackedByteArray();
    
    PackedByteArray data = file->get_buffer(file->get_length());
    file->close();
    
    return data;
}

// ========================================================================
// PROFESSIONAL NOTE: Bindings для GDScript
// ========================================================================

void VividWorldSaveSystem::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_base_save_dir"), &VividWorldSaveSystem::get_base_save_dir);
    ClassDB::bind_method(D_METHOD("get_world_dir", "seed"), &VividWorldSaveSystem::get_world_dir);
    ClassDB::bind_method(D_METHOD("get_chunks_dir", "seed"), &VividWorldSaveSystem::get_chunks_dir);
    ClassDB::bind_method(D_METHOD("world_exists", "seed"), &VividWorldSaveSystem::world_exists);
    ClassDB::bind_method(D_METHOD("get_saved_chunk_size", "seed"), &VividWorldSaveSystem::get_saved_chunk_size);
    ClassDB::bind_method(D_METHOD("save_player_data", "seed", "position", "spectrum"), &VividWorldSaveSystem::save_player_data);
    ClassDB::bind_method(D_METHOD("delete_world_folder", "seed"), &VividWorldSaveSystem::delete_world_folder);
    ClassDB::bind_method(D_METHOD("delete_saved_world", "seed"), &VividWorldSaveSystem::delete_saved_world);
    ClassDB::bind_method(D_METHOD("clear_caches_for_seed", "seed"), &VividWorldSaveSystem::clear_caches_for_seed);
    ClassDB::bind_method(D_METHOD("clear_current_world"), &VividWorldSaveSystem::clear_current_world);
    
    ClassDB::bind_method(D_METHOD("load_voxel_deltas", "seed", "coords"), &VividWorldSaveSystem::load_voxel_deltas);
}
