#ifndef VIVID_BIOME_DATA_H
#define VIVID_BIOME_DATA_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/templates/hash_map.hpp>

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

    // FANTASY SHAPING NOISES (2026-08-12): masks for plateaus and canyons.
    Ref<FastNoiseLite> plateau_noise;   // low-freq mask → where plateaus/mesas form
    Ref<FastNoiseLite> canyon_noise;    // ridged mask → carves canyons along its zero lines

    float plains_ratio = 60.0f;
    float hills_ratio = 30.0f;
    float mountains_ratio = 10.0f;

    float plains_edge = 0.0f;
    float hills_edge = 0.0f;

    float water_level = 0.0f;

    // FANTASY SHAPING PARAMS (2026-08-12). All default OFF (strength/amount/depth = 0) so existing
    // worlds are UNCHANGED until tuned in the Inspector. Applied inside calculate_height() as pure
    // functions of (world_x, world_z, seed) → edge-sync / streaming determinism stay valid.
    // Coverage RATIOS (2026-08-13): share of the world each feature occupies — same spirit as
    // plains/hills/mountains ratios. A low-freq selector partitions the world into terrace /
    // plateau / canyon / (plain remainder) regions. All default 0 → no features → base terrain.
    float terrace_ratio = 0.0f;       // 0..1 : share of the world that gets terraces
    float plateau_ratio = 0.0f;       // 0..1 : share that gets plateaus/mesas
    float canyon_ratio = 0.0f;        // 0..1 : share that gets canyons

    // Intensity params (magnitude of each feature within its region).
    float terrace_strength = 0.0f;    // 0..1 : blend toward stepped height (terraces)
    float terrace_height = 6.0f;      // world units per terrace step
    float plateau_amount = 0.0f;      // 0..1 : flatten strength inside plateau regions
    float plateau_threshold = 0.65f;  // LEGACY (unused by the ratio model; kept for scene compat)
    float plateau_height = 10.0f;     // table step + lift for plateaus
    float canyon_depth = 0.0f;        // world units carved at canyon centre-line (mean; varies)
    float canyon_width = 0.12f;       // 0.02..0.5 : mean width of the carved band (varies)
    float basin_ratio = 0.0f;         // 0..1 : share of the world that becomes open lowland
    float basin_depth = 0.0f;         // world units the basin floor sits below its surroundings
    float badlands_ratio = 0.0f;      // 0..1 : share that becomes eroded ridge field
    float badlands_strength = 0.0f;   // world units of ridge relief inside badlands
    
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
    virtual float calculate_height(float x, float z) const;
    virtual Vector3 calculate_vertex_offset(float x, float y, float z) const;

    // Debug: classify terrain at a world XZ. Returns { biome:int, biome_name:String,
    // region:String (Terrace/Plateau/Canyon/Base), height:float }. Used by the player HUD.
    Dictionary get_terrain_info(float x, float z) const;

    // REGION-BASED SHAPING (2026-08-13): coverage weights [0,1] for terrace / plateau / canyon
    // regions at a world XZ. Regions are large, connected, variable-size (domain-warped low-freq
    // masks); ratio sets each type's share of the world. Deterministic → edge-sync safe. Shared by
    // calculate_height() and get_terrain_info() so they never drift.
    // LANDFORM REGIONS. Each entry is coverage in [0,1] at a world XZ, produced by the same
    // domain-warped low-frequency field so region borders stay organic. Returned as a struct
    // rather than out-params: adding a landform used to mean widening the signature at every
    // call site, which is why the set had been frozen at three since 2026-08-13.
    struct RegionWeights {
        float terrace = 0.0f;
        float plateau = 0.0f;
        float canyon = 0.0f;
        float basin = 0.0f;      // open lowland bowls - calm, runnable, good arena ground
        float badlands = 0.0f;   // eroded ridge fields - sharp, hostile, high relief
    };
    RegionWeights _region_weights(float world_x, float world_z) const;

    void set_base_noise(const Ref<FastNoiseLite> p_noise) { base_noise = p_noise; }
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

    void set_height_multiplier(float p_val) { height_multiplier = p_val; emit_changed(); }
    float get_height_multiplier() const { return height_multiplier; }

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
    
    void set_plains_ratio(float ratio);
    float get_plains_ratio() const { return plains_ratio; }
    
    void set_hills_ratio(float ratio);
    float get_hills_ratio() const { return hills_ratio; }
    
    void set_mountains_ratio(float ratio);
    float get_mountains_ratio() const { return mountains_ratio; }
    
    void set_water_level(float level);
    float get_water_level() const { return water_level; }

    // Fantasy shaping (terraces / plateaus / canyons). Simple pass-through setters that
    // emit_changed() so the Inspector + save-invalidation react.
    void set_terrace_ratio(float v) { terrace_ratio = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); emit_changed(); }
    float get_terrace_ratio() const { return terrace_ratio; }
    void set_plateau_ratio(float v) { plateau_ratio = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); emit_changed(); }
    float get_plateau_ratio() const { return plateau_ratio; }
    void set_canyon_ratio(float v) { canyon_ratio = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); emit_changed(); }
    float get_canyon_ratio() const { return canyon_ratio; }
    void set_terrace_strength(float v) { terrace_strength = v; emit_changed(); }
    float get_terrace_strength() const { return terrace_strength; }
    void set_terrace_height(float v) { terrace_height = v < 0.5f ? 0.5f : v; emit_changed(); }
    float get_terrace_height() const { return terrace_height; }
    void set_plateau_amount(float v) { plateau_amount = v; emit_changed(); }
    float get_plateau_amount() const { return plateau_amount; }
    void set_plateau_threshold(float v) { plateau_threshold = v; emit_changed(); }
    float get_plateau_threshold() const { return plateau_threshold; }
    void set_plateau_height(float v) { plateau_height = v < 0.5f ? 0.5f : v; emit_changed(); }
    float get_plateau_height() const { return plateau_height; }
    void set_canyon_depth(float v) { canyon_depth = v; emit_changed(); }
    float get_canyon_depth() const { return canyon_depth; }
    void set_canyon_width(float v) { canyon_width = v < 0.02f ? 0.02f : (v > 0.5f ? 0.5f : v); emit_changed(); }
    float get_canyon_width() const { return canyon_width; }
    void set_basin_ratio(float v) { basin_ratio = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); emit_changed(); }
    float get_basin_ratio() const { return basin_ratio; }
    void set_basin_depth(float v) { basin_depth = v; emit_changed(); }
    float get_basin_depth() const { return basin_depth; }
    void set_badlands_ratio(float v) { badlands_ratio = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); emit_changed(); }
    float get_badlands_ratio() const { return badlands_ratio; }
    void set_badlands_strength(float v) { badlands_strength = v; emit_changed(); }
    float get_badlands_strength() const { return badlands_strength; }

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
    
    // ===== PRECOMPUTED HEIGHTMAP (OPTIMIZATION) =====
    // PROFESSIONAL NOTE: Precomputes 2D heightmap for chunk ONCE, returns cached result.
    // Subsequent calls with same coords return cached data (O(1)).
    // This avoids 274,625 calculate_height() calls per chunk!
    // grid_size: number of vertices along each axis (chunk_size + 1)
    // chunk_size: logical chunk size in voxels (e.g., 32, 64)
    PackedFloat32Array precompute_heightmap_for_chunk(
        const Vector2i& coords,
        int grid_size,
        int chunk_size
    ) const;
    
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

    // PROFESSIONAL NOTE (pre-alpha-0.16 FINAL FIX): get_exact_surface_height
    // Returns EXACT interpolated height from precomputed heightmap.
    // Uses bilinear interpolation between 4 nearest heightmap samples.
    // This ensures voxels EXACTLY match heightmap surface — no geometric mismatch!
    float get_exact_surface_height(
        const Vector2i& chunk_coords,
        float local_x,
        float local_z,
        int grid_size,
        int chunk_size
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
    
    // ===== PRECOMPUTED HEIGHTMAP CACHE (thread-safe) =====
    // PROFESSIONAL NOTE: Fast path — precompute 2D heightmap ONCE per chunk,
    // then use it for density grid generation (avoids 274,625 calculate_height calls)
    // Thread-safe: mutable with mutex protection
    mutable HashMap<Vector2i, PackedFloat32Array> heightmap_cache;
    mutable std::mutex heightmap_cache_mutex;
    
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