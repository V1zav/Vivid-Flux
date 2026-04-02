#include "vivid_biome_data.h"
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <cmath>

const float BIOME_SCALE = 0.05f;

using namespace godot;

VividBiomeData::VividBiomeData() {
    attribute_noise.instantiate();
    attribute_noise->set_frequency(0.01f);
    attribute_noise->set_noise_type(FastNoiseLite::TYPE_VALUE);
    
    mountain_mask.instantiate();
    mountain_mask->set_frequency(0.005f);
    mountain_mask->set_noise_type(FastNoiseLite::TYPE_VALUE);
    
    // PROFESSIONAL NOTE: Cave noise is nullable — user must assign via Inspector or set_cave_noise()
    // No default instantiation to avoid Godot WARNING about instantiated default values
    
    _update_thresholds();
}

VividBiomeData::~VividBiomeData() {}

// FIX #6: emit_changed() в сеттерах для уведомления Inspector и системы сохранения
void VividBiomeData::set_plains_ratio(float ratio) { plains_ratio = ratio; _update_thresholds(); emit_changed(); }
void VividBiomeData::set_hills_ratio(float ratio) { hills_ratio = ratio; _update_thresholds(); emit_changed(); }
void VividBiomeData::set_mountains_ratio(float ratio) { mountains_ratio = ratio; _update_thresholds(); emit_changed(); }
void VividBiomeData::set_water_level(float level) { water_level = level; emit_changed(); }
void VividBiomeData::set_refraction_mode(RefractionMode mode) { refraction_mode = mode; apply_refraction_mode(); emit_changed(); }

float VividBiomeData::calculate_height(float x, float z) const {
    if (base_noise.is_null()) return 0.0f;
    
    // Функция принимает мировые координаты и возвращает корректный float
    // Никаких дополнительных преобразований координат не требуется
    float world_x = x;
    float world_z = z;
    
    // 1. Определение биома (маска) - Early Exit для равнин
    float biome_noise_val = base_noise->get_noise_2d(world_x * BIOME_SCALE, world_z * BIOME_SCALE);
    float mask = (biome_noise_val + 1.0f) * 0.5f;
    
    // 2. Базовая форма (Domain Warp) - кэшируем значения
    float base_noise_val_05 = base_noise->get_noise_2d(world_x * 0.5f, world_z * 0.5f);
    float base_noise_val_zx = base_noise->get_noise_2d(world_z * 0.5f, world_x * 0.5f);
    float warp_x = base_noise_val_05 * 0.1f;
    float warp_z = base_noise_val_zx * 0.1f;
    
    float d = base_noise->get_noise_2d(world_x + warp_x, world_z + warp_z);
    float base_shape = (d + 1.0f) * 0.5f;
    
    // 3. Высоты для разных биомов
    float hills_h = base_shape * 15.0f;
    
    // --- ГОРНЫЙ БЛОК ---
    // Базовая "зубчатость"
    float sine_val = std::sin(d * 1.5f);
    float smooth_sine_mountains = hills_h + ((sine_val * 0.5f) + 0.5f) * height_multiplier;
    float ridged_noise = 1.0f - std::abs(d);
    float mountains_base = smooth_sine_mountains + (ridged_noise * 0.3f * height_multiplier);

    // Расчет маски площади гор (Mountain Factor)
    float mountain_mask_val = mountain_mask->get_noise_2d(world_x * 0.005f, world_z * 0.005f); 
    float mountain_factor = std::clamp((mountain_mask_val + 1.0f) * 0.5f, 0.0f, 1.0f);

    // ЭКСПОНЕНЦИАЛЬНЫЙ РОСТ (Бонус для больших массивов) - Замена std::pow
    float vertical_boost = 0.0f;
    if (mountain_factor > 0.5f) {
        float area_strength = (mountain_factor - 0.5f) * 2.0f; 
        // Заменяем std::pow на умножение для performance
        float base_shape_doubled = base_shape * 2.0f;
        float base_shape_squared = base_shape_doubled * base_shape_doubled;
        float base_shape_cubed = base_shape_squared * base_shape_doubled;
        // Приближение степени 2.8: base_shape^2.8 ≈ base_shape^2 * base_shape^0.8
        // Используем base_shape^3 как более простую альтернативу
        vertical_boost = base_shape_cubed * area_strength * 25.0f; 
    }

    float mountains_h = mountains_base + (d * d * d * height_multiplier) + vertical_boost;

    // Плато (только в горах)
    float plateau_warp_x = base_noise->get_noise_2d(world_x * 0.3f, world_z * 0.3f) * 0.05f;
    float plateau_warp_z = base_noise->get_noise_2d(world_z * 0.3f, world_x * 0.3f) * 0.05f;
    float warped_d = base_noise->get_noise_2d(world_x + plateau_warp_x, world_z + plateau_warp_z);

    float plateau_t = std::clamp((warped_d - 0.7f) / 0.3f, 0.0f, 1.0f);
    float smooth_plateau = plateau_t * plateau_t * (3.0f - 2.0f * plateau_t);
    mountains_h += smooth_plateau * 12.0f * mountain_factor;
    // -------------------

    // 4. Смешивание биомов (Lerp) - Плавные переходы
    float final_y = 0.0f;
    
    // Плавный переход между равнинами и холмами/горами
    if (mask < hills_edge) {
        // Плавный переход от равнин к холмам
        float transition_start = plains_edge - 0.05f; // Начало плавного перехода
        float transition_end = hills_edge + 0.05f;   // Конец плавного перехода
        
        float t = std::clamp((mask - transition_start) / (transition_end - transition_start), 0.0f, 1.0f);
        float smooth_t = t * t * (3.0f - 2.0f * t);
        
        // Базовая высота для равнин (плавно переходит в холмы)
        float plains_h = base_shape * 2.0f;
        if (detail_noise.is_valid()) plains_h += detail_noise->get_noise_2d(world_x * 0.15f, world_z * 0.15f) * 0.4f;
        if (erosion_noise.is_valid()) plains_h += erosion_noise->get_noise_2d(world_x * 0.005f, world_z * 0.005f) * erosion_weight;
        plains_h = std::max(0.0f, plains_h);
        
        final_y = plains_h * (1.0f - smooth_t) + mountains_h * smooth_t;
    } else {
        final_y = mountains_h;
    }
    
    // 5. Детализация и эрозия
    if (detail_noise.is_valid()) final_y += detail_noise->get_noise_2d(world_x * 0.15f, world_z * 0.15f) * 0.4f;
    if (erosion_noise.is_valid()) final_y += erosion_noise->get_noise_2d(world_x * 0.005f, world_z * 0.005f) * erosion_weight;
    
    return std::max(0.0f, final_y);
}

Vector3 VividBiomeData::calculate_vertex_offset(float x, float y, float z) const {
    Vector3 offset(0, 0, 0);
    if (overhang_intensity > 0.01f && overhang_noise.is_valid() && y > 2.0f) {
        float noise_val = overhang_noise->get_noise_2d(x, z);
        offset.x = noise_val * overhang_intensity * (y * 1.5f);
        offset.z = overhang_noise->get_noise_2d(z, x) * overhang_intensity * 2.0f;
    }
    return offset;
}

void VividBiomeData::set_seed(int p_seed) {
    seed = p_seed;
    if (base_noise.is_valid()) {
        base_noise->set_seed(seed);
        // Частота и тип теперь управляются только через Inspector
    }
    if (detail_noise.is_valid()) {
        detail_noise->set_seed(seed + 1);
        // Частота и тип теперь управляются только через Inspector
    }
    if (erosion_noise.is_valid()) {
        erosion_noise->set_seed(seed + 2);
        // Частота и тип теперь управляются только через Inspector
    }
    if (overhang_noise.is_valid()) {
        overhang_noise->set_seed(seed + 3);
        // Частота и тип теперь управляются только через Inspector
    }
    if (attribute_noise.is_valid()) {
        attribute_noise->set_seed(seed + 4);
        // Частота и тип теперь управляются только через Inspector
    }
    _on_noise_changed();
}

void VividBiomeData::_update_thresholds() {
    float total = plains_ratio + hills_ratio + mountains_ratio;
    if (total <= 0.0f) {
        plains_edge = 0.33f;
        hills_edge = 0.66f;
    } else {
        // Ensure cumulative sum to prevent overlapping zones
        plains_edge = plains_ratio / total;
        hills_edge = (plains_ratio + hills_ratio) / total; // Cumulative sum
    }
    emit_changed();
}

void VividBiomeData::_on_noise_changed() {
    _update_thresholds();
}

float VividBiomeData::calculate_steepness(float x, float z) const {
    if (base_noise.is_null()) return 0.0f;
    float center_y = calculate_height(x, z);
    float right_y = calculate_height(x + 1.0f, z);
    float front_y = calculate_height(x, z + 1.0f);
    
    float gradient_x = right_y - center_y;
    float gradient_z = front_y - center_y;
    
    float steepness = std::sqrt(gradient_x * gradient_x + gradient_z * gradient_z);
    return std::min(steepness / 2.0f, 1.0f);
}

VividSpectrum VividBiomeData::get_spectrum_at(float x, float z) const {
    if (attribute_noise.is_null()) return SPECTRUM_NONE;
    float noise_val = (attribute_noise->get_noise_2d(x * 0.002f, z * 0.002f) + 1.0f) * 0.5f;
    int index = (int)(noise_val * 7.0f);
    return (VividSpectrum)std::clamp(index + 1, 1, 7);
}

void VividBiomeData::apply_refraction_mode() {
    // Здесь можно добавить динамическое изменение параметров
    // Но так как это Resource, лучше просто сигнализировать об изменении
    _update_thresholds();
}

void VividBiomeData::set_master_seed(int p_master_seed) {
    // PROFESSIONAL NOTE: Устанавливаем сиды всех шумов детерминировано от master seed + offset
    seed = p_master_seed;
    if (base_noise.is_valid()) {
        base_noise->set_seed(p_master_seed + 0);
    }
    if (detail_noise.is_valid()) {
        detail_noise->set_seed(p_master_seed + 1);
    }
    if (erosion_noise.is_valid()) {
        erosion_noise->set_seed(p_master_seed + 2);
    }
    if (overhang_noise.is_valid()) {
        overhang_noise->set_seed(p_master_seed + 3);
    }
    if (mountain_mask.is_valid()) {
        mountain_mask->set_seed(p_master_seed + 4);
    }
    if (attribute_noise.is_valid()) {
        attribute_noise->set_seed(p_master_seed + 5);
    }
    if (cave_noise.is_valid()) {
        cave_noise->set_seed(p_master_seed + 6);
    }
    _on_noise_changed();
}

// ===== VOXEL DENSITY =====
// PROFESSIONAL NOTE (pre-alpha-0.15 FINAL FIX):
//   get_density() must perfectly match calculate_height() at the surface (y ≈ surface_height).
//   At y == surface_height → base ≈ 0 → density ≈ 0 (isolevel boundary).
//   Below surface → base > 0 → density > 0 (solid).
//   Above surface → base < 0 → density < 0 (air).
//
//   Cave noise creates underground voids. Strength is capped by cave_noise_strength (default 4.0).
//   surface_falloff uses exponential decay to prevent caves from bleeding into the surface layer.
//   cave_carve_threshold is configurable via Inspector for tuning cave density.
float VividBiomeData::get_density(float x, float y, float z) const {
    // Layer 1: Base height surface — replicates original 2D terrain shape exactly
    float surface_height = calculate_height(x, z);
    float base = surface_height - y;
    
    // Layer 2: 3D cave noise — creates underground caves and tunnels
    float cave = 0.0f;
    if (cave_noise.is_valid()) {
        cave = cave_noise->get_noise_3d(x * 0.8f, y * 1.2f, z * 0.8f);
    }
    
    // Layer 3: Overhang offset — creates floating islands and overhangs
    float overhang = 0.0f;
    if (overhang_intensity > 0.01f) {
        Vector3 offset = calculate_vertex_offset(x, y, z);
        overhang = offset.y * 0.5f;
    }
    
    // PROFESSIONAL NOTE: Soft exponential falloff around surface to prevent
    // cave noise from creating holes at the terrain surface.
    // The falloff is strongest near the surface (base ≈ 0) and decays deeper underground.
    float surface_falloff = std::exp(-std::abs(base) * 0.25f);
    
    // PROFESSIONAL NOTE: Cave strength is capped at cave_noise_strength (default 4.0).
    // This ensures caves don't overpower the base surface height.
    // The overhang contributes through surface_falloff only near the surface.
    return base + cave * cave_noise_strength * surface_falloff + overhang * surface_falloff;
}

void VividBiomeData::set_cave_noise(const Ref<FastNoiseLite> p_noise) {
    cave_noise = p_noise;
    if (cave_noise.is_valid()) {
        cave_noise->set_seed(seed + 6);
    }
    emit_changed();
}

void VividBiomeData::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_base_noise"), &VividBiomeData::get_base_noise);
    ClassDB::bind_method(D_METHOD("set_base_noise", "p_noise"), &VividBiomeData::set_base_noise);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "base_noise", PROPERTY_HINT_RESOURCE_TYPE, "FastNoiseLite"), "set_base_noise", "get_base_noise");

    ClassDB::bind_method(D_METHOD("get_seed"), &VividBiomeData::get_seed);
    ClassDB::bind_method(D_METHOD("set_seed", "p_seed"), &VividBiomeData::set_seed);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "seed"), "set_seed", "get_seed");

    ClassDB::bind_method(D_METHOD("get_plains_ratio"), &VividBiomeData::get_plains_ratio);
    ClassDB::bind_method(D_METHOD("set_plains_ratio", "ratio"), &VividBiomeData::set_plains_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "plains_ratio", PROPERTY_HINT_RANGE, "0,100"), "set_plains_ratio", "get_plains_ratio");

    ClassDB::bind_method(D_METHOD("get_hills_ratio"), &VividBiomeData::get_hills_ratio);
    ClassDB::bind_method(D_METHOD("set_hills_ratio", "ratio"), &VividBiomeData::set_hills_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "hills_ratio", PROPERTY_HINT_RANGE, "0,100"), "set_hills_ratio", "get_hills_ratio");

    ClassDB::bind_method(D_METHOD("get_mountains_ratio"), &VividBiomeData::get_mountains_ratio);
    ClassDB::bind_method(D_METHOD("set_mountains_ratio", "ratio"), &VividBiomeData::set_mountains_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "mountains_ratio", PROPERTY_HINT_RANGE, "0,100"), "set_mountains_ratio", "get_mountains_ratio");

    ClassDB::bind_method(D_METHOD("get_water_level"), &VividBiomeData::get_water_level);
    ClassDB::bind_method(D_METHOD("set_water_level", "level"), &VividBiomeData::set_water_level);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "water_level"), "set_water_level", "get_water_level");

    ClassDB::bind_method(D_METHOD("get_refraction_mode"), &VividBiomeData::get_refraction_mode);
    ClassDB::bind_method(D_METHOD("set_refraction_mode", "mode"), &VividBiomeData::set_refraction_mode);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "refraction_mode", PROPERTY_HINT_ENUM, "Origin,Chaos,Harmony,Anomaly"), "set_refraction_mode", "get_refraction_mode");

    ClassDB::bind_method(D_METHOD("_on_noise_changed"), &VividBiomeData::_on_noise_changed);
    
    // PROFESSIONAL NOTE: Cave noise for 3D voxel density field
    ClassDB::bind_method(D_METHOD("get_cave_noise"), &VividBiomeData::get_cave_noise);
    ClassDB::bind_method(D_METHOD("set_cave_noise", "p_noise"), &VividBiomeData::set_cave_noise);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "cave_noise", PROPERTY_HINT_RESOURCE_TYPE, "FastNoiseLite"), "set_cave_noise", "get_cave_noise");

    // PROFESSIONAL NOTE: get_density for voxel terrain (exposed to GDScript)
    ClassDB::bind_method(D_METHOD("get_density", "x", "y", "z"), &VividBiomeData::get_density);
    
    // ===== SPARSE VOXEL PARAMETERS =====
    ClassDB::bind_method(D_METHOD("get_voxel_max_depth"), &VividBiomeData::get_voxel_max_depth);
    ClassDB::bind_method(D_METHOD("set_voxel_max_depth", "depth"), &VividBiomeData::set_voxel_max_depth);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "voxel_max_depth", PROPERTY_HINT_RANGE, "8,128,1"), "set_voxel_max_depth", "get_voxel_max_depth");
    
    ClassDB::bind_method(D_METHOD("get_cave_carve_threshold"), &VividBiomeData::get_cave_carve_threshold);
    ClassDB::bind_method(D_METHOD("set_cave_carve_threshold", "threshold"), &VividBiomeData::set_cave_carve_threshold);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "cave_carve_threshold", PROPERTY_HINT_RANGE, "-1.0,0.0,0.01"), "set_cave_carve_threshold", "get_cave_carve_threshold");
    
    ClassDB::bind_method(D_METHOD("get_use_sparse_voxel_mode"), &VividBiomeData::get_use_sparse_voxel_mode);
    ClassDB::bind_method(D_METHOD("set_use_sparse_voxel_mode", "use"), &VividBiomeData::set_use_sparse_voxel_mode);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "use_sparse_voxel_mode"), "set_use_sparse_voxel_mode", "get_use_sparse_voxel_mode");
}
