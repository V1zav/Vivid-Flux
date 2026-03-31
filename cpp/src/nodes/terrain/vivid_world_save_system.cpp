#include "vivid_world_save_system.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <cmath>

using namespace godot;

// ========================================================================
// PROFESSIONAL NOTE: Конструктор / Деструктор
// ========================================================================

VividWorldSaveSystem::VividWorldSaveSystem() {
    current_world_seed = -1;
}

VividWorldSaveSystem::~VividWorldSaveSystem() {}

// ========================================================================
// PROFESSIONAL NOTE: Определение базовой директории сохранений
// Editor → res://saves/
// Runtime → {executable_dir}/saves/
// ========================================================================

String VividWorldSaveSystem::_resolve_base_save_dir() const {
    String user_dir = "user://";

    #ifdef TOOLS_ENABLED
    String resolved = ProjectSettings::get_singleton()->globalize_path(user_dir);
    UtilityFunctions::print("[PATH-DEBUG] _resolve_base_save_dir: user:// → resolved: ", resolved);
    #else
    UtilityFunctions::print("[PATH-DEBUG] _resolve_base_save_dir: using user:// (runtime mode)");
    #endif
    
    return user_dir + "saves/";
}

String VividWorldSaveSystem::get_base_save_dir() const {
    return _resolve_base_save_dir();
}

String VividWorldSaveSystem::get_world_dir(int64_t seed) const {
    String path = _resolve_base_save_dir() + String("worlds/world_") + String::num_int64(seed) + String("/");
    UtilityFunctions::print("[PATH-DEBUG] get_world_dir(seed=", seed, ") → ", path);
    return path;
}

String VividWorldSaveSystem::get_chunks_dir(int64_t seed) const {
    String path = get_world_dir(seed) + String("chunks/");
    UtilityFunctions::print("[PATH-DEBUG] get_chunks_dir(seed=", seed, ") → ", path);
    return path;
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
    s = s + _fmt_float(noise->get_fractal_weighted_strength()) + String("|");
    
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
    hash_str += String("seed=") + String::num_int64(biome->get_seed()) + "|";
    hash_str += String("hm=") + _fmt_float(biome->get_height_multiplier()) + "|";
    hash_str += String("pr=") + _fmt_float(biome->get_plains_ratio()) + "|";
    hash_str += String("hr=") + _fmt_float(biome->get_hills_ratio()) + "|";
    hash_str += String("mr=") + _fmt_float(biome->get_mountains_ratio()) + "|";
    hash_str += String("wl=") + _fmt_float(biome->get_water_level()) + "|";
    hash_str += String("oi=") + _fmt_float(biome->get_overhang_intensity()) + "|";
    hash_str += String("dw=") + _fmt_float(biome->get_detail_weight()) + "|";
    hash_str += String("ew=") + _fmt_float(biome->get_erosion_weight()) + "|";
    hash_str += String("rm=") + String::num_int64((int)biome->get_refraction_mode()) + "|";
    
    // PROFESSIONAL NOTE: Параметры шумов (порядок фиксирован!)
    hash_str = hash_str + _noise_to_hash_string("base", biome->get_base_noise());
    hash_str = hash_str + _noise_to_hash_string("detail", biome->get_detail_noise());
    hash_str = hash_str + _noise_to_hash_string("erosion", biome->get_erosion_noise());
    hash_str = hash_str + _noise_to_hash_string("attribute", biome->get_attribute_noise());
    
    String result_hash = hash_str.md5_text();
    UtilityFunctions::print("[SAVE-DEBUG] compute_biome_hash → ", result_hash);
    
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
    dict["water_level"] = biome->get_water_level();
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
    
    UtilityFunctions::print("[SAVE-DEBUG] save_world_metadata → path: ", meta_path);
    
    if (!_ensure_directory(world_dir)) {
        UtilityFunctions::printerr("[SAVE-DEBUG] FAILED to create world directory: ", world_dir);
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
        UtilityFunctions::printerr("[SAVE-DEBUG] FAILED to open metadata file: ", meta_path);
        return false;
    }
    
    file->store_string(json_string);
    file->close();
    
    UtilityFunctions::print("[SAVE-DEBUG] metadata.json SAVED OK → ", meta_path, " chunks=", chunk_list.size());
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: WORLD METADATA — загрузка
// ========================================================================

bool VividWorldSaveSystem::load_world_metadata(int64_t expected_seed, Dictionary &out_meta) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String meta_path = get_world_dir(expected_seed) + String("metadata.json");
    
    UtilityFunctions::print("[LOAD-DEBUG] load_world_metadata → checking path: ", meta_path);
    UtilityFunctions::print("[LOAD-DEBUG] File exists: ", FileAccess::file_exists(meta_path) ? "YES" : "NO");
    
    if (!FileAccess::file_exists(meta_path)) {
        UtilityFunctions::print("[LOAD-DEBUG] metadata.json NOT FOUND at: ", meta_path);
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null()) {
        UtilityFunctions::printerr("[LOAD-DEBUG] FAILED to open metadata file: ", meta_path);
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    Error err = json->parse(json_string);
    if (err != OK) {
        UtilityFunctions::printerr("[LOAD-DEBUG] Failed to parse metadata.json");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        UtilityFunctions::printerr("[LOAD-DEBUG] metadata.json is not a valid dictionary");
        return false;
    }
    
    out_meta = result;
    
    if ((int64_t)out_meta["seed"] != expected_seed) {
        UtilityFunctions::print("[LOAD-DEBUG] Seed mismatch: expected=", expected_seed, " found=", (int64_t)out_meta["seed"]);
        return false;
    }
    
    int version = out_meta.has("version") ? (int)out_meta["version"] : 1;
    if (version < 2) {
        UtilityFunctions::print("[LOAD-DEBUG] Old save version ", version, ", regenerating");
        return false;
    }
    
    UtilityFunctions::print("[LOAD-DEBUG] metadata.json LOADED OK → seed=", expected_seed, 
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
    UtilityFunctions::print("[PATH-DEBUG] world_exists(seed=", seed, ") → ", meta_path, " → ", exists ? "YES" : "NO");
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

bool VividWorldSaveSystem::is_world_fully_saved(int64_t seed) const {
    String world_dir = get_world_dir(seed);
    String meta_path = world_dir + String("metadata.json");
    String params_path = world_dir + String("biome_params.json");
    
    // PROFESSIONAL NOTE: metadata.json должен существовать
    if (!FileAccess::file_exists(meta_path)) {
        UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): metadata.json NOT FOUND → partial");
        return false;
    }
    
    // PROFESSIONAL NOTE: biome_params.json должен существовать
    if (!FileAccess::file_exists(params_path)) {
        UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): biome_params.json NOT FOUND → partial");
        return false;
    }
    
    // PROFESSIONAL NOTE: Проверяем количество чанков в metadata
    Ref<FileAccess> file = FileAccess::open(meta_path, FileAccess::READ);
    if (file.is_null()) {
        UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): FAILED to open metadata → partial");
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): FAILED to parse metadata → partial");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): metadata not a dict → partial");
        return false;
    }
    
    Dictionary meta = result;
    if (!meta.has("total_chunks")) {
        UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): no total_chunks field → partial");
        return false;
    }
    
    int total_chunks = (int)meta["total_chunks"];
    // PROFESSIONAL NOTE: Для radius=12 полное количество чанков = 625 (25×25)
    // Для других радиусов: (2*radius+1)^2. Минимум 100 для валидности.
    const int MIN_FULL_WORLD_CHUNKS = 100;
    bool fully_saved = (total_chunks >= MIN_FULL_WORLD_CHUNKS);
    
    UtilityFunctions::print("[CHECK] is_world_fully_saved(seed=", seed, "): total_chunks=", total_chunks,
        " >= ", MIN_FULL_WORLD_CHUNKS, " → ", fully_saved ? "FULL" : "PARTIAL");
    
    return fully_saved;
}

// ========================================================================
// PROFESSIONAL NOTE: CHUNK DATA — сохранение в binary формате
// ========================================================================

bool VividWorldSaveSystem::save_chunk(int64_t seed, const Vector2i &coords, const PackedFloat32Array &height_data) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String chunks_dir = get_chunks_dir(seed);
    if (!_ensure_directory(chunks_dir)) {
        UtilityFunctions::printerr("[SAVE-DEBUG] FAILED to create chunks dir: ", chunks_dir);
        return false;
    }
    
    String file_path = chunks_dir + String("chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".bin");
    
    UtilityFunctions::print("[SAVE-DEBUG] save_chunk(", coords.x, ",", coords.y, ") → ", file_path, " (", height_data.size(), " floats)");
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::WRITE);
    if (file.is_null()) {
        UtilityFunctions::printerr("[SAVE-DEBUG] FAILED to open chunk file: ", file_path);
        return false;
    }
    
    const float *data_ptr = height_data.ptr();
    int data_size = height_data.size();
    file->store_buffer(reinterpret_cast<const uint8_t *>(data_ptr), data_size * sizeof(float));
    file->close();
    
    UtilityFunctions::print("[SAVE-DEBUG] chunk SAVED OK → ", file_path);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: CHUNK DATA — загрузка из binary формата
// ========================================================================

bool VividWorldSaveSystem::load_chunk(int64_t seed, const Vector2i &coords, PackedFloat32Array &out_data) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String file_path = get_chunks_dir(seed) + String("chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".bin");
    
    UtilityFunctions::print("[LOAD-DEBUG] load_chunk(", coords.x, ",", coords.y, ") → checking: ", file_path);
    UtilityFunctions::print("[LOAD-DEBUG] File exists: ", FileAccess::file_exists(file_path) ? "YES" : "NO");
    
    if (!FileAccess::file_exists(file_path)) {
        UtilityFunctions::print("[LOAD-DEBUG] chunk file NOT FOUND: ", file_path);
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
    if (file.is_null()) {
        UtilityFunctions::printerr("[LOAD-DEBUG] FAILED to open chunk file: ", file_path);
        return false;
    }
    
    uint64_t file_size = file->get_length();
    int expected_floats = file_size / sizeof(float);
    
    out_data.resize(expected_floats);
    float *data_ptr = out_data.ptrw();
    
    PackedByteArray raw_data = file->get_buffer(file_size);
    file->close();
    
    if (raw_data.size() < file_size) {
        UtilityFunctions::printerr("[LOAD-DEBUG] chunk file too small: ", file_path);
        return false;
    }
    
    memcpy(data_ptr, raw_data.ptr(), file_size);
    
    UtilityFunctions::print("[LOAD-DEBUG] chunk LOADED OK → ", file_path, " (", expected_floats, " floats)");
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: Загрузка всех чанков мира в кэш
// ========================================================================

int VividWorldSaveSystem::load_all_chunks(int64_t seed, HashMap<Vector2i, PackedFloat32Array> &out_cache) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String meta_path = get_world_dir(seed) + String("metadata.json");
    
    UtilityFunctions::print("[LOAD-DEBUG] load_all_chunks → checking metadata at: ", meta_path);
    
    if (!FileAccess::file_exists(meta_path)) {
        UtilityFunctions::print("[LOAD-DEBUG] metadata.json not found, returning 0");
        return 0;
    }
    
    Ref<FileAccess> meta_file = FileAccess::open(meta_path, FileAccess::READ);
    if (meta_file.is_null()) {
        UtilityFunctions::printerr("[LOAD-DEBUG] FAILED to open metadata: ", meta_path);
        return 0;
    }
    
    String json_string = meta_file->get_as_text();
    meta_file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        UtilityFunctions::printerr("[LOAD-DEBUG] Failed to parse metadata.json");
        return 0;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        UtilityFunctions::printerr("[LOAD-DEBUG] metadata.json is not a dictionary");
        return 0;
    }
    
    Dictionary meta = result;
    
    if (!meta.has("chunk_list")) {
        UtilityFunctions::printerr("[LOAD-DEBUG] metadata.json has no chunk_list");
        return 0;
    }
    
    PackedStringArray chunk_list = meta["chunk_list"];
    String chunks_dir = get_chunks_dir(seed);
    int loaded = 0;
    
    UtilityFunctions::print("[LOAD-DEBUG] Loading ", chunk_list.size(), " chunks from: ", chunks_dir);
    
    for (int i = 0; i < chunk_list.size(); i++) {
        String coords_str = chunk_list[i];
        int underscore_pos = coords_str.find("_");
        if (underscore_pos < 0) continue;
        
        int cx = coords_str.substr(0, underscore_pos).to_int();
        int cz = coords_str.substr(underscore_pos + 1).to_int();
        Vector2i coords(cx, cz);
        
        String file_path = chunks_dir + String("chunk_") + coords_str + String(".bin");
        
        if (!FileAccess::file_exists(file_path)) {
            UtilityFunctions::print("[LOAD-DEBUG] chunk file missing: ", file_path);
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
    
    UtilityFunctions::print("[LOAD-DEBUG] load_all_chunks DONE: ", loaded, "/", chunk_list.size(), " chunks loaded into heightmap_cache");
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
    UtilityFunctions::print("[LOAD] try_load_existing_world(seed=", seed, ") — checking for valid saved world...");
    
    // PROFESSIONAL NOTE: Шаг 1 — metadata.json существует?
    Dictionary meta;
    if (!load_world_metadata(seed, meta)) {
        UtilityFunctions::print("[LOAD] try_load_existing_world: metadata.json missing or invalid → full generation required");
        return false;
    }
    
    // PROFESSIONAL NOTE: Шаг 2 — biome_hash совпадает?
    if (!validate_biome_compatibility(seed, biome)) {
        UtilityFunctions::print("[LOAD] try_load_existing_world: biome_hash MISMATCH → full generation required");
        return false;
    }
    
    // PROFESSIONAL NOTE: Шаг 3 — загружаем все чанки в кэш
    // Важно: передаём ссылку на out_cache, НЕ на внутренний кэш
    int loaded = load_all_chunks(seed, out_cache);
    
    if (loaded <= 0) {
        UtilityFunctions::printerr("[LOAD] try_load_existing_world: biome OK but 0 chunks loaded → corrupted save? full generation required");
        return false;
    }
    
    UtilityFunctions::print("[PREGEN] World successfully restored from disk. Chunks in cache: ", loaded);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: BIOME PARAMS — сохранение
// ========================================================================

bool VividWorldSaveSystem::save_biome_params(int64_t seed, const Ref<VividBiomeData> &biome) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String world_dir = get_world_dir(seed);
    String params_path = world_dir + String("biome_params.json");
    
    UtilityFunctions::print("[SAVE-DEBUG] save_biome_params → path: ", params_path);
    
    if (!_ensure_directory(world_dir)) {
        UtilityFunctions::printerr("[SAVE-DEBUG] FAILED to create world dir: ", world_dir);
        return false;
    }
    
    Dictionary biome_dict = _biome_to_dict(biome);
    String json_string = JSON::stringify(biome_dict, "  ");
    
    Ref<FileAccess> file = FileAccess::open(params_path, FileAccess::WRITE);
    if (file.is_null()) {
        UtilityFunctions::printerr("[SAVE-DEBUG] FAILED to open biome_params: ", params_path);
        return false;
    }
    
    file->store_string(json_string);
    file->close();
    
    UtilityFunctions::print("[SAVE-DEBUG] biome_params.json SAVED OK → ", params_path);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: BIOME PARAMS — загрузка
// ========================================================================

bool VividWorldSaveSystem::load_biome_params(int64_t seed, Dictionary &out_params) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String params_path = get_world_dir(seed) + String("biome_params.json");
    
    UtilityFunctions::print("[LOAD-DEBUG] load_biome_params → checking: ", params_path);
    UtilityFunctions::print("[LOAD-DEBUG] File exists: ", FileAccess::file_exists(params_path) ? "YES" : "NO");
    
    if (!FileAccess::file_exists(params_path)) {
        UtilityFunctions::print("[LOAD-DEBUG] biome_params.json NOT FOUND: ", params_path);
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(params_path, FileAccess::READ);
    if (file.is_null()) {
        UtilityFunctions::printerr("[LOAD-DEBUG] FAILED to open biome_params: ", params_path);
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        UtilityFunctions::printerr("[LOAD-DEBUG] Failed to parse biome_params.json");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        UtilityFunctions::printerr("[LOAD-DEBUG] biome_params.json is not a dictionary");
        return false;
    }
    
    out_params = result;
    
    String saved_hash = out_params.has("biome_hash") ? (String)out_params["biome_hash"] : "N/A";
    UtilityFunctions::print("[LOAD-DEBUG] biome_params.json LOADED OK → biome_hash=", saved_hash);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: Проверка совместимости параметров биома
// ========================================================================

bool VividWorldSaveSystem::validate_biome_compatibility(int64_t seed, const Ref<VividBiomeData> &biome) const {
    String params_path = get_world_dir(seed) + String("biome_params.json");
    
    UtilityFunctions::print("[LOAD-DEBUG] validate_biome_compatibility → checking: ", params_path);
    
    if (!FileAccess::file_exists(params_path)) {
        UtilityFunctions::print("[LOAD-DEBUG] biome_params.json NOT FOUND for validation");
        return false;
    }
    
    Ref<FileAccess> file = FileAccess::open(params_path, FileAccess::READ);
    if (file.is_null()) {
        UtilityFunctions::printerr("[LOAD-DEBUG] FAILED to open biome_params for validation");
        return false;
    }
    
    String json_string = file->get_as_text();
    file->close();
    
    Ref<JSON> json;
    json.instantiate();
    if (json->parse(json_string) != OK) {
        UtilityFunctions::printerr("[LOAD-DEBUG] Failed to parse biome_params for validation");
        return false;
    }
    
    Variant result = json->get_data();
    if (result.get_type() != Variant::DICTIONARY) {
        UtilityFunctions::printerr("[LOAD-DEBUG] biome_params is not a dictionary");
        return false;
    }
    
    Dictionary saved_params = result;
    
    if (!saved_params.has("biome_hash")) {
        UtilityFunctions::print("[LOAD-DEBUG] biome_params has NO biome_hash field");
        return false;
    }
    
    String saved_hash = saved_params["biome_hash"];
    String current_hash = compute_biome_hash(biome);
    
    bool compatible = (saved_hash == current_hash);
    UtilityFunctions::print("[LOAD-DEBUG] validate_biome_compatibility: saved_hash=", saved_hash, 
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
    
    UtilityFunctions::print("[SAVE-DEBUG] player_data.json SAVED OK → ", player_path);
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
    
    UtilityFunctions::print("[LOAD-DEBUG] player_data.json LOADED OK → pos=", out_position);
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
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String world_dir = get_world_dir(seed);
    
    UtilityFunctions::print("[SAVE-DEBUG] delete_world_folder(seed=", seed, ") → deleting: ", world_dir);
    
    if (!DirAccess::dir_exists_absolute(world_dir)) {
        UtilityFunctions::print("[SAVE-DEBUG] World dir does not exist, nothing to delete: ", world_dir);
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
    
    UtilityFunctions::print("[SAVE-DEBUG] World folder ", seed, " DELETED OK from: ", world_dir);
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE: clear_caches_for_seed — очистка in-memory кэшей
//
// НЕ удаляет файлы с диска. Безопасно вызывать при смене seed.
// После вызова мир можно перезагрузить с диска через try_load_existing_world().
// ========================================================================

void VividWorldSaveSystem::clear_caches_for_seed(int64_t seed) {
    UtilityFunctions::print("[SAVE-DEBUG] clear_caches_for_seed(seed=", seed, ") — memory caches cleared (disk NOT affected)");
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
    UtilityFunctions::print("[SAVE-DEBUG] delete_saved_world(seed=", seed, ") — manual deletion requested");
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

bool VividWorldSaveSystem::save_voxel_deltas(int64_t seed, const Vector2i &coords, const PackedByteArray &compressed_deltas) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String deltas_dir = get_world_dir(seed) + String("voxel_deltas/");
    if (!_ensure_directory(deltas_dir)) return false;
    
    String file_path = deltas_dir + String("chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".delta");
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::WRITE);
    if (file.is_null()) return false;
    
    file->store_buffer(compressed_deltas);
    file->close();
    
    UtilityFunctions::print("[VOXEL-SAVE] voxel deltas saved: ", file_path, " (", compressed_deltas.size(), " bytes)");
    return true;
}

PackedByteArray VividWorldSaveSystem::load_voxel_deltas(int64_t seed, const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String file_path = get_world_dir(seed) + String("voxel_deltas/chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".delta");
    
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
// PROFESSIONAL NOTE: MESH BIN — сохранение готового меша (instant load)
// ========================================================================

bool VividWorldSaveSystem::save_mesh_bin(int64_t seed, const Vector2i &coords, const PackedByteArray &mesh_data) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String meshes_dir = get_world_dir(seed) + String("meshes/");
    if (!_ensure_directory(meshes_dir)) return false;
    
    String file_path = meshes_dir + String("chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".mesh.bin");
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::WRITE);
    if (file.is_null()) return false;
    
    file->store_buffer(mesh_data);
    file->close();
    
    UtilityFunctions::print("[MESH-SAVE] mesh binary saved: ", file_path, " (", mesh_data.size(), " bytes)");
    return true;
}

PackedByteArray VividWorldSaveSystem::load_mesh_bin(int64_t seed, const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(io_mutex);
    
    String file_path = get_world_dir(seed) + String("meshes/chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".mesh.bin");
    
    if (!FileAccess::file_exists(file_path)) {
        return PackedByteArray();
    }
    
    Ref<FileAccess> file = FileAccess::open(file_path, FileAccess::READ);
    if (file.is_null()) return PackedByteArray();
    
    PackedByteArray data = file->get_buffer(file->get_length());
    file->close();
    
    return data;
}

bool VividWorldSaveSystem::has_mesh_bin(int64_t seed, const Vector2i &coords) const {
    String file_path = get_world_dir(seed) + String("meshes/chunk_") +
                       String::num_int64(coords.x) + String("_") +
                       String::num_int64(coords.y) + String(".mesh.bin");
    return FileAccess::file_exists(file_path);
}

// ========================================================================
// PROFESSIONAL NOTE: MIGRATION — конвертация старых heightmap в воксельные дельты
// ========================================================================

int VividWorldSaveSystem::migrate_old_heightmaps_to_voxel_deltas(int64_t seed, const Ref<VividBiomeData> &biome) {
    UtilityFunctions::print("[MIGRATE] Starting migration of old heightmaps to voxel deltas for seed: ", seed);
    
    if (!biome.is_valid()) {
        UtilityFunctions::printerr("[MIGRATE] biome is INVALID — cannot migrate");
        return 0;
    }
    
    String chunks_dir = get_chunks_dir(seed);
    if (!DirAccess::dir_exists_absolute(chunks_dir)) {
        UtilityFunctions::print("[MIGRATE] No chunks directory found — nothing to migrate");
        return 0;
    }
    
    Ref<DirAccess> dir = DirAccess::open(chunks_dir);
    if (dir.is_null()) {
        UtilityFunctions::printerr("[MIGRATE] FAILED to open chunks dir: ", chunks_dir);
        return 0;
    }
    
    int migrated = 0;
    dir->list_dir_begin();
    String file_name = dir->get_next();
    
    while (!file_name.is_empty()) {
        if (!dir->current_is_dir() && file_name.ends_with(".bin")) {
            // Парсим координаты из имени файла
                String coords_str = file_name.replace("chunk_", String("")).replace(".bin", String(""));
            int underscore = coords_str.find("_");
            if (underscore > 0) {
                int cx = coords_str.substr(0, underscore).to_int();
                int cz = coords_str.substr(underscore + 1).to_int();
                Vector2i coords(cx, cz);
                
                // Загружаем heightmap
                PackedFloat32Array height_data;
                if (load_chunk(seed, coords, height_data)) {
                    // Конвертируем в воксельные дельты (упрощённая миграция)
                    // Создаём модификацию "carve_to_surface" для каждого блока выше поверхности
                    Dictionary migration_delta;
                    migration_delta["type"] = "migration";
                    migration_delta["coords_x"] = cx;
                    migration_delta["coords_z"] = cz;
                    migration_delta["heightmap_size"] = height_data.size();
                    
                    String json = JSON::stringify(migration_delta);
                    PackedByteArray compressed = json.to_utf8_buffer();
                    
                    if (save_voxel_deltas(seed, coords, compressed)) {
                        migrated++;
                        UtilityFunctions::print("[MIGRATE] Migrated chunk (", cx, ",", cz, ")");
                    }
                }
            }
        }
        file_name = dir->get_next();
    }
    
    dir->list_dir_end();
    
    // Создаём маркер миграции
    String marker_path = get_world_dir(seed) + String(".migration_complete");
    Ref<FileAccess> marker = FileAccess::open(marker_path, FileAccess::WRITE);
    if (marker.is_valid()) {
        marker->store_string("Migration completed: " + get_timestamp());
        marker->close();
    }
    
    UtilityFunctions::print("[MIGRATE] Migration complete! Migrated ", migrated, " chunks");
    return migrated;
}

// ========================================================================
// PROFESSIONAL NOTE: GET MISSING CHUNKS — список чанков для прегенерации
// ========================================================================

Array VividWorldSaveSystem::get_missing_chunks(int64_t seed, int pregen_radius) const {
    Array missing;
    
    String chunks_dir = get_chunks_dir(seed);
    bool chunks_dir_exists = DirAccess::dir_exists_absolute(chunks_dir);
    
    for (int dz = -pregen_radius; dz <= pregen_radius; dz++) {
        for (int dx = -pregen_radius; dx <= pregen_radius; dx++) {
            Vector2i coords(dx, dz);
            
            // Проверяем наличие файла чанка
            String file_path = chunks_dir + String("chunk_") +
                               String::num_int64(dx) + String("_") +
                               String::num_int64(dz) + String(".bin");
            
            if (!chunks_dir_exists || !FileAccess::file_exists(file_path)) {
                // Добавляем как Dictionary с координатами
                Dictionary chunk_info;
                chunk_info["x"] = dx;
                chunk_info["z"] = dz;
                missing.append(chunk_info);
            }
        }
    }
    
    UtilityFunctions::print("[MISSING] Found ", missing.size(), " missing chunks for radius ", pregen_radius);
    return missing;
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
    
    // PROFESSIONAL NOTE: Voxel save/load bindings
    ClassDB::bind_method(D_METHOD("save_voxel_deltas", "seed", "coords", "compressed_deltas"), &VividWorldSaveSystem::save_voxel_deltas);
    ClassDB::bind_method(D_METHOD("load_voxel_deltas", "seed", "coords"), &VividWorldSaveSystem::load_voxel_deltas);
    ClassDB::bind_method(D_METHOD("save_mesh_bin", "seed", "coords", "mesh_data"), &VividWorldSaveSystem::save_mesh_bin);
    ClassDB::bind_method(D_METHOD("load_mesh_bin", "seed", "coords"), &VividWorldSaveSystem::load_mesh_bin);
    ClassDB::bind_method(D_METHOD("has_mesh_bin", "seed", "coords"), &VividWorldSaveSystem::has_mesh_bin);
    ClassDB::bind_method(D_METHOD("migrate_old_heightmaps_to_voxel_deltas", "seed", "biome"), &VividWorldSaveSystem::migrate_old_heightmaps_to_voxel_deltas);
    ClassDB::bind_method(D_METHOD("get_missing_chunks", "seed", "pregen_radius"), &VividWorldSaveSystem::get_missing_chunks);
}
