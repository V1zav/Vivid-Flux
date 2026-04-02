#ifndef VIVID_BIOME_DATA_H
#define VIVID_BIOME_DATA_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/variant/vector3.hpp>

namespace godot {

enum VividSpectrum {
    SPECTRUM_NONE = 0,
    SPECTRUM_INFERNO = 1,
    SPECTRUM_TIDE = 2,
    SPECTRUM_SQUALL = 3,
    SPECTRUM_MONOLITH = 4,
    SPECTRUM_CONTINUUM = 5,
    SPECTRUM_VECTOR = 6,
    SPECTRUM_ESSENCE = 7
};

enum RefractionMode {
    REFRACTION_ORIGIN = 0,
    REFRACTION_CHAOS = 1,
    REFRACTION_HARMONY = 2,
    REFRACTION_ANOMALY = 3
};

class VividBiomeData : public Resource {
    GDCLASS(VividBiomeData, Resource)

private:
    int seed = 0;
    float height_multiplier = 20.0f;
    float overhang_intensity = 0.0f;
    
    Ref<FastNoiseLite> base_noise;
    Ref<FastNoiseLite> detail_noise;
    float detail_weight = 0.3f;
    
    Ref<FastNoiseLite> erosion_noise;
    float erosion_weight = 0.2f;
    
    Ref<FastNoiseLite> overhang_noise;
    Ref<FastNoiseLite> mountain_mask; // Low-frequency mask for mountain ranges
    
    // PROFESSIONAL NOTE: 3D cave noise for voxel density field
    Ref<FastNoiseLite> cave_noise;
    
    float plains_ratio = 60.0f;
    float hills_ratio = 30.0f;
    float mountains_ratio = 10.0f;
    
    float plains_edge = 0.0f;
    float hills_edge = 0.0f;
    
    float water_level = 0.0f;
    
    Ref<FastNoiseLite> attribute_noise;
    RefractionMode refraction_mode = REFRACTION_ORIGIN;

protected:
    static void _bind_methods();

public:
    VividBiomeData();
    ~VividBiomeData();

    virtual float calculate_height(float x, float z) const;
    virtual Vector3 calculate_vertex_offset(float x, float y, float z) const;

    void set_base_noise(const Ref<FastNoiseLite> p_noise) { base_noise = p_noise; }
    Ref<FastNoiseLite> get_base_noise() const { return base_noise; }

    void set_overhang_intensity(float p_val) { overhang_intensity = p_val; }
    float get_overhang_intensity() const { return overhang_intensity; }

    void set_height_multiplier(float p_val) { height_multiplier = p_val; }
    float get_height_multiplier() const { return height_multiplier; }

    void set_detail_noise(const Ref<FastNoiseLite> p_noise) { detail_noise = p_noise; }
    Ref<FastNoiseLite> get_detail_noise() const { return detail_noise; }
    void set_detail_weight(float weight) { detail_weight = weight; }
    float get_detail_weight() const { return detail_weight; }

    void set_erosion_noise(const Ref<FastNoiseLite> p_noise) { erosion_noise = p_noise; }
    Ref<FastNoiseLite> get_erosion_noise() const { return erosion_noise; }
    void set_erosion_weight(float weight) { erosion_weight = weight; }
    float get_erosion_weight() const { return erosion_weight; }

    // PROFESSIONAL NOTE: seed теперь read-only в Inspector, управляется через VividTerrainManager::set_master_seed()
    void set_seed(int p_seed);
    int get_seed() const { return seed; }
    
    // PROFESSIONAL NOTE: Master seed устанавливает сиды всех шумов детерминировано
    void set_master_seed(int p_master_seed);
    
    void set_plains_ratio(float ratio);
    float get_plains_ratio() const { return plains_ratio; }
    
    void set_hills_ratio(float ratio);
    float get_hills_ratio() const { return hills_ratio; }
    
    void set_mountains_ratio(float ratio);
    float get_mountains_ratio() const { return mountains_ratio; }
    
    void set_water_level(float level);
    float get_water_level() const { return water_level; }
    
    float get_plains_edge() const { return plains_edge; }
    float get_hills_edge() const { return hills_edge; }
    
    void _on_noise_changed();
    void _update_thresholds();
    
    float calculate_steepness(float x, float z) const;
    
    void set_attribute_noise(const Ref<FastNoiseLite> p_noise) { attribute_noise = p_noise; }
    Ref<FastNoiseLite> get_attribute_noise() const { return attribute_noise; }
    
    VividSpectrum get_spectrum_at(float x, float z) const;
    
    void set_refraction_mode(RefractionMode mode);
    RefractionMode get_refraction_mode() const { return refraction_mode; }
    
    void apply_refraction_mode();
    
    // ===== VOXEL DENSITY FIELD (Marching Cubes) =====
    // PROFESSIONAL NOTE: Returns density at world position. Positive = solid, negative = air.
    // Thread-safe: uses only const methods and pre-configured noise objects.
    // Formula: base_height - y + cave_noise * 8.0 + overhang_offset
    virtual float get_density(float x, float y, float z) const;
    
    // PROFESSIONAL NOTE: Cave noise accessor for external configuration
    void set_cave_noise(const Ref<FastNoiseLite> p_noise);
    Ref<FastNoiseLite> get_cave_noise() const { return cave_noise; }
    
    // ===== SPARSE VOXEL PARAMETER ACCESSORS =====
    void set_voxel_max_depth(int p_depth) { voxel_max_depth = p_depth; }
    int get_voxel_max_depth() const { return voxel_max_depth; }
    
    void set_cave_carve_threshold(float p_threshold) { cave_carve_threshold = p_threshold; }
    float get_cave_carve_threshold() const { return cave_carve_threshold; }
    
    void set_use_sparse_voxel_mode(bool p_use) { use_sparse_voxel_mode = p_use; }
    bool get_use_sparse_voxel_mode() const { return use_sparse_voxel_mode; }

private:
    // ===== SPARSE VOXEL PARAMETERS =====
    // PROFESSIONAL NOTE: Parameters for hybrid heightmap + sparse voxel system
    int voxel_max_depth = 32; // Maximum depth below surface to check for voxels
    float cave_carve_threshold = -0.25f; // Density threshold for cave carving
    bool use_sparse_voxel_mode = false; // Default false - full backward compatibility
    // PROFESSIONAL NOTE (pre-alpha-0.15): Cave noise multiplier in density field.
    // Capped at 4.0 to prevent caves from overwhelming surface terrain.
    // Exposed to Inspector for tuning. Formula: density = base + cave * cave_noise_strength * surface_falloff
    float cave_noise_strength = 4.0f;
};

}

VARIANT_ENUM_CAST(VividSpectrum);
VARIANT_ENUM_CAST(RefractionMode);

#endif