#ifndef VIVID_BIOME_DATA_H
#define VIVID_BIOME_DATA_H

#include "vivid_hydrology.h"
#include "vivid_landform.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/dictionary.hpp>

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
    // The map belongs to one set of parameters. A change of any of them (every setter goes through
    // emit_changed) starts a new one; the old stay until the resource dies, a worker may be reading.
    mutable std::atomic<const vivid_hydrology::Map *> water_map{ nullptr };
    mutable std::vector<std::unique_ptr<vivid_hydrology::Map>> water_maps;
    mutable std::mutex water_mutex;
    void emit_changed() { water_map.store(nullptr); Resource::emit_changed(); }
    float _land_height(float x, float z) const; // without water
    vivid_landform::Cover _cover_at(float x, float z, float *r_sand = nullptr) const;

    int seed = 0;
    // Relief + region shares and sizes, with the thresholds derived from them. The setters
    // below re-derive; workers only read.
    vivid_landform::Params landform;
    float overhang_intensity = 0.0f;
    
    Ref<FastNoiseLite> base_noise;
    Ref<FastNoiseLite> detail_noise;
    float detail_weight = 0.3f;
    
    Ref<FastNoiseLite> erosion_noise;
    float erosion_weight = 0.2f;
    
    Ref<FastNoiseLite> overhang_noise;
    
    // PROFESSIONAL NOTE: 3D cave noise for voxel density field
    Ref<FastNoiseLite> cave_noise;

    Ref<FastNoiseLite> attribute_noise;
    RefractionMode refraction_mode = REFRACTION_ORIGIN;

protected:
    static void _bind_methods();

public:
    VividBiomeData();
    ~VividBiomeData();

    // WORKER-THREAD USE: called from WorkerThreadPool by the parallel pregeneration batch
    // (VividTerrainGenerator::fill_raw_heightmap) and by the Surface Nets halo. Safe because
    // the body only does const reads of pre-configured FastNoiseLite. It is `virtual` for
    // C++ subclasses only — a GDScript override would be dispatched into the script VM from
    // a worker thread, which is not safe. Do not attach a script that overrides it.
    // The ground with its rivers and lakes cut in; the water itself is water_at().
    virtual float calculate_height(float x, float z) const;
    // The same for a grid of p_step metres that would step over a narrow river: channels are wider.
    float calculate_height_coarse(float x, float z, float p_step) const;
    // HYDROLOGY: worker-safe like the height. The first question about a 1280 m domain works it out
    // (~40 ms); VividWater asks ahead of the player from a worker.
    const vivid_hydrology::Map &hydrology() const;
    vivid_hydrology::Water water_at(float x, float z) const { return hydrology().domain_of(x, z).water_at(x, z); }
    vivid_landform::Climate climate_at(float x, float z, float y) const { return vivid_landform::climate_at(landform, x, z, y); }
    float climate_base(float x, float z) const { return vivid_landform::climate_base(landform, x, z); }
    virtual Vector3 calculate_vertex_offset(float x, float y, float z) const;

    // Debug: classify terrain at a world XZ. Returns { biome:int, biome_name:String,
    // region:String (vivid_landform::kind_name), height:float }. Used by the player HUD.
    Dictionary get_terrain_info(float x, float z) const;

    // Ground-cover weights per vertex for terrain.gdshader (vivid_landform::Cover as RGBA).
    // Worker-safe: math only.
    // VividGroundMaterial::Kind at a point p_depth metres below the ground surface. The same
    // cover weights colour the terrain, so what looks like dust is dust.
    int ground_kind_at(float p_x, float p_z, float p_depth) const;
    // Metres of soil over the rock: deep in the flat, next to nothing on a cliff.
    float soil_depth_at(float p_x, float p_z) const;
    PackedColorArray cover_colors(const PackedVector3Array &p_local, float p_origin_x, float p_origin_z) const;

    void set_base_noise(const Ref<FastNoiseLite> p_noise) { base_noise = p_noise; emit_changed(); }
    Ref<FastNoiseLite> get_base_noise() const { return base_noise; }

    // EXPOSURE FIX (2026-09-08): these six had setters but no bind_method/ADD_PROPERTY, so they
    // were unreachable from the editor, from .tscn and from GDScript. detail_noise and
    // erosion_noise are guarded by is_valid() inside calculate_height(), so they were ALWAYS
    // null and three of the height function's layers could never run — terrain had no
    // small-scale detail and no large-scale erosion by construction. emit_changed() added to
    // match the other setters: it drives Inspector refresh and world-save invalidation.
    void set_overhang_noise(const Ref<FastNoiseLite> p_noise) { overhang_noise = p_noise; emit_changed(); }
    Ref<FastNoiseLite> get_overhang_noise() const { return overhang_noise; }
    void set_overhang_intensity(float p_val) { overhang_intensity = p_val; emit_changed(); }
    float get_overhang_intensity() const { return overhang_intensity; }

    void set_height_multiplier(float p_val) { landform.massif_height = p_val; emit_changed(); }
    float get_height_multiplier() const { return landform.massif_height; }

    void set_detail_noise(const Ref<FastNoiseLite> p_noise) { detail_noise = p_noise; emit_changed(); }
    Ref<FastNoiseLite> get_detail_noise() const { return detail_noise; }
    void set_detail_weight(float weight) { detail_weight = weight; emit_changed(); }
    float get_detail_weight() const { return detail_weight; }

    void set_erosion_noise(const Ref<FastNoiseLite> p_noise) { erosion_noise = p_noise; emit_changed(); }
    Ref<FastNoiseLite> get_erosion_noise() const { return erosion_noise; }
    void set_erosion_weight(float weight) { erosion_weight = weight; emit_changed(); }
    float get_erosion_weight() const { return erosion_weight; }

    // PROFESSIONAL NOTE: seed теперь read-only в Inspector, управляется через VividTerrainManager::set_master_seed()
    void set_seed(int p_seed);
    int get_seed() const { return seed; }
    
    // PROFESSIONAL NOTE: Master seed устанавливает сиды всех шумов детерминировано
    void set_master_seed(int p_master_seed);
    
    // Relief shares (any scale): real shares of the world, see vivid_landform::prepare_relief().
    void set_plains_ratio(float v) { landform.plains = v; _update_thresholds(); }
    float get_plains_ratio() const { return landform.plains; }
    void set_hills_ratio(float v) { landform.hills = v; _update_thresholds(); }
    float get_hills_ratio() const { return landform.hills; }
    void set_mountains_ratio(float v) { landform.mountains = v; _update_thresholds(); }
    float get_mountains_ratio() const { return landform.mountains; }

    // Rain of the whole world: 0 leaves it dry, 2 floods it.
    void set_water_amount(float p_amount) { landform.water = std::clamp(p_amount, 0.0f, 3.0f); emit_changed(); }
    float get_water_amount() const { return landform.water; }

    // Region shares (0..1 of the world, the meadow takes the rest) and sizes.
    void set_terrace_ratio(float v) { _set_share(vivid_landform::TERRACE, v); }
    float get_terrace_ratio() const { return landform.share[vivid_landform::TERRACE]; }
    void set_plateau_ratio(float v) { _set_share(vivid_landform::PLATEAU, v); }
    float get_plateau_ratio() const { return landform.share[vivid_landform::PLATEAU]; }
    void set_canyon_ratio(float v) { _set_share(vivid_landform::CANYON, v); }
    float get_canyon_ratio() const { return landform.share[vivid_landform::CANYON]; }
    void set_basin_ratio(float v) { _set_share(vivid_landform::BASIN, v); }
    float get_basin_ratio() const { return landform.share[vivid_landform::BASIN]; }
    void set_badlands_ratio(float v) { _set_share(vivid_landform::BADLANDS, v); }
    float get_badlands_ratio() const { return landform.share[vivid_landform::BADLANDS]; }
    void set_basalt_ratio(float v) { _set_share(vivid_landform::BASALT, v); }
    float get_basalt_ratio() const { return landform.share[vivid_landform::BASALT]; }
    void set_glacier_ratio(float v) { _set_share(vivid_landform::GLACIER, v); }
    float get_glacier_ratio() const { return landform.share[vivid_landform::GLACIER]; }
    void set_facets_ratio(float v) { _set_share(vivid_landform::FACETS, v); }
    float get_facets_ratio() const { return landform.share[vivid_landform::FACETS]; }
    void set_terrace_strength(float v) { landform.terrace_strength = v; emit_changed(); }
    float get_terrace_strength() const { return landform.terrace_strength; }
    void set_terrace_height(float v) { landform.terrace_height = std::max(0.5f, v); emit_changed(); }
    float get_terrace_height() const { return landform.terrace_height; }
    void set_plateau_amount(float v) { landform.plateau_amount = v; emit_changed(); }
    float get_plateau_amount() const { return landform.plateau_amount; }
    void set_plateau_height(float v) { landform.plateau_height = std::max(0.5f, v); emit_changed(); }
    float get_plateau_height() const { return landform.plateau_height; }
    void set_canyon_depth(float v) { landform.canyon_depth = v; emit_changed(); }
    float get_canyon_depth() const { return landform.canyon_depth; }
    void set_canyon_width(float v) { landform.canyon_width = std::clamp(v, 0.02f, 0.5f); emit_changed(); }
    float get_canyon_width() const { return landform.canyon_width; }
    void set_basin_depth(float v) { landform.basin_depth = v; emit_changed(); }
    float get_basin_depth() const { return landform.basin_depth; }
    void set_badlands_strength(float v) { landform.badlands_strength = v; emit_changed(); }
    float get_badlands_strength() const { return landform.badlands_strength; }
    void set_basalt_height(float v) { landform.basalt_height = v; emit_changed(); }
    float get_basalt_height() const { return landform.basalt_height; }
    void set_glacier_depth(float v) { landform.glacier_depth = v; emit_changed(); }
    float get_glacier_depth() const { return landform.glacier_depth; }
    void set_facets_height(float v) { landform.facets_height = v; emit_changed(); }
    float get_facets_height() const { return landform.facets_height; }

    void _on_noise_changed();
    void _update_thresholds();
    void _set_share(int p_kind, float p_share);
    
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
    
    // PROFESSIONAL NOTE: Fast density using precomputed surface height.
    // Called 274,625 times per chunk — MUST be < 50ns per call.
    // Uses precomputed heightmap for surface, cave noise ONLY below surface.
    float get_density_from_heightmap(
        float precomputed_surface_height,
        float world_x,
        float world_y,
        float world_z
    ) const;

    // ===== COLUMN FILL (hot path — voxel density grids) =====
    // PROFESSIONAL NOTE (2026-09-08): fills one vertical run of a density grid, i.e.
    // `count` samples at (world_x, world_z), starting at world_y0 and stepping world_dy,
    // written to out[i * out_stride].
    //
    // Same field as get_density_from_heightmap(), but two costs are removed. Both matter
    // because the noise calls are GDExtension boundary ptrcalls (~150 ns), not inlined math:
    //
    //  1. The overhang term uses get_noise_2d(x, z) — independent of Y — yet the per-sample
    //     API re-evaluated it for every voxel in the column. Hoisted: 1 call per column
    //     instead of one per sample.
    //  2. 3D cave noise is evaluated only where the carve can still move the iso-surface.
    //     |carve| <= (cave_noise_strength + |overhang|) * depth_taper(base) — a hard bound,
    //     since FastNoiseLite is in [-1, 1] and fade_in is in [0, 1]. Where that bound is
    //     below `base` the sample is positive either way, and where it is below
    //     `base - p_skip_slack` no neighbour within p_skip_slack of it can be negative
    //     either — so no Marching-Cubes / Surface-Nets edge touching the sample can cross
    //     zero, and the sample's exact magnitude is never read. Those samples get the plain
    //     `base`, with no noise call at all.
    //
    // CHUNK-INDEPENDENCE (2026-09-08): the skip threshold is a FIXED constant, not a
    // per-chunk quantity. It used to be 1 + (max adjacent height delta in this chunk), which
    // made the written density field depend on which chunk asked for it: a flat chunk stopped
    // evaluating cave noise at base >= 3.2 while its steep neighbour kept going to base >= 7.2,
    // so the two wrote DIFFERENT values at the same world positions across a ~4-unit band.
    // The iso-surface still matched — that band is solid either way — but Surface Nets reads
    // the density GRADIENT through a +-1 sample window when it snaps a vertex to the QEF
    // solution, and that window reaches into the band. Border vertices of neighbouring chunks
    // were therefore solved on different Hermite data and landed micro-metres apart: the
    // residual hairline cracks, worst on steep slopes because that is where the two slacks
    // diverge most. The threshold is now a function of world position alone, so every chunk
    // samples one identical field.
    //
    // Thread-safe / worker-safe: const, no Godot Object API beyond the pre-configured noise.
    void fill_density_column(
        float precomputed_surface_height,
        float world_x,
        float world_z,
        float world_y0,
        float world_dy,
        int count,
        int out_stride,
        float *out
    ) const;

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
    
    // ===== VOXEL CONSTANTS (pre-alpha-0.16) =====
    // PROFESSIONAL NOTE: Constants for hybrid voxel mode (public for external access)
    static constexpr float VOXEL_ISO_LEVEL = 0.0f; // Marching Cubes isolevel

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
    
    // ===== FAST POLYNOMIAL APPROXIMATIONS =====
    // PROFESSIONAL NOTE: Replaces std::sin/exp with fast polynomials
    // sin_approx(x) — error < 0.001 for x in [-PI, PI]
    static inline float sin_approx(float x) {
        // Bhaskara I approximation (7th century) — extremely fast
        const float PI = 3.14159265358979f;
        x = x - (int)(x / (2.0f * PI)) * (2.0f * PI); // Normalize to [0, 2PI]
        if (x > PI) x -= 2.0f * PI;
        if (x < -PI) x += 2.0f * PI;
        float x2 = x * x;
        return x * (16.0f * (PI - std::abs(x))) / (5.0f * PI * PI - 4.0f * (PI - std::abs(x)) * x2);
    }
    
    // exp_approx(x) — fast exponential for x in [-10, 0]. Always in (0, 1] and
    // monotonically decreasing, which is what every caller (a depth taper) needs.
    //
    // DENSITY-TAPER FIX (2026-09-08): the previous 3-term Taylor (1 + x + x²/2 + x³/6)
    // diverges below x ≈ -1.6 — it goes NEGATIVE and then grows without bound
    // (exp_approx(-8) returned -60.3 instead of 3.4e-4). In get_density_from_heightmap()
    // that turned the cave "depth taper" into a depth AMPLIFIER: past ~14 units of depth
    // |carve| exceeded |base|, so the density sign flipped on 3D noise and every
    // high-relief chunk grew a cloud of buried Marching-Cubes geometry — plus a
    // ConcavePolygonShape3D built from it. Reciprocal Taylor costs the same one polynomial
    // plus a divide, and cannot leave (0, 1].
    static inline float exp_approx(float x) {
        float t = -std::max(-10.0f, std::min(0.0f, x)); // t in [0, 10]
        float t2 = t * t;
        return 1.0f / (1.0f + t + t2 * 0.5f + t2 * t * 0.16667f);
    }
};

}

VARIANT_ENUM_CAST(VividSpectrum);
VARIANT_ENUM_CAST(RefractionMode);

#endif