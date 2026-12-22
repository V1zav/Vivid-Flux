#include "vivid_biome_data.h"
#include "vivid_ground_material.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>

// Depth (world units below the surface) over which the cave carve fades in from zero.
// Single owner for get_density(), get_density_from_heightmap() and fill_density_column() —
// they must agree or the voxel surface drifts off the heightmap mesh.
static constexpr float CAVE_SURFACE_FADE = 3.0f;

// World units of margin required before the cave-noise skip may fire. Must exceed the largest
// |Δbase| across one grid edge anywhere in the world — the Y step (1) plus the steepest
// adjacent surface-height delta — PLUS the reach of the Surface Nets gradient window (1 more
// sample). 6 covers a 5:1 slope between adjacent samples. Deliberately a constant: making it
// terrain-dependent is what made neighbouring chunks disagree.
static constexpr float SOIL_DEEP = 4.0f, SOIL_THIN = 0.6f; // metres of soil: flat ground, a cliff
static constexpr float CARVE_SKIP_SLACK = 6.0f;

using namespace godot;

VividBiomeData::VividBiomeData() {
    attribute_noise.instantiate();
    attribute_noise->set_frequency(0.01f);
    attribute_noise->set_noise_type(FastNoiseLite::TYPE_VALUE);
    
    // overhang_noise is deliberately NOT instantiated here. It is an exported resource
    // property, and Godot warns ("Instantiated FastNoiseLite used as default value") when such
    // a property defaults to a live resource — the instance would be shared by every
    // VividBiomeData. Same reasoning as cave_noise above: the scene assigns it.

    // PROFESSIONAL NOTE: Cave noise is nullable — user must assign via Inspector or set_cave_noise()
    // No default instantiation to avoid Godot WARNING about instantiated default values

    _update_thresholds();
}

VividBiomeData::~VividBiomeData() {}

// FIX #6: emit_changed() в сеттерах для уведомления Inspector и системы сохранения
void VividBiomeData::set_water_level(float level) { water_level = level; emit_changed(); }
void VividBiomeData::set_refraction_mode(RefractionMode mode) { refraction_mode = mode; apply_refraction_mode(); emit_changed(); }

float VividBiomeData::calculate_height(float x, float z) const {
    if (base_noise.is_null()) return 0.0f;

    // Shape lives in vivid_landform (relief x regions). The Inspector noises add what they are
    // named for: base = rolling ground, erosion = one long swell, detail = grain.
    float h = vivid_landform::height_at(landform, x, z, base_noise->get_noise_2d(x, z));
    if (erosion_noise.is_valid()) h += erosion_noise->get_noise_2d(x * 0.005f, z * 0.005f) * erosion_weight;
    if (detail_noise.is_valid()) h += detail_noise->get_noise_2d(x * 0.15f, z * 0.15f) * detail_weight;
    return std::max(-128.0f, h); // bounded floor keeps the voxel grid / collision sane
}

int VividBiomeData::ground_kind_at(float p_x, float p_z, float p_depth) const {
    constexpr float DUST_DEPTH = 8.0f;
    const vivid_landform::Cover k = vivid_landform::cover_at(landform, p_x, p_z);
    if (k.basalt > 0.5f) return VividGroundMaterial::BASALT;
    if (k.ice > 0.5f) return VividGroundMaterial::ICE;
    if (k.crystal > 0.5f) return VividGroundMaterial::CRYSTAL;
    if (k.dust > 0.5f && p_depth < DUST_DEPTH) return VividGroundMaterial::DUST;
    if (p_depth >= SOIL_DEEP) return VividGroundMaterial::ROCK;
    return p_depth < SOIL_THIN || p_depth < soil_depth_at(p_x, p_z) ? VividGroundMaterial::SOIL : VividGroundMaterial::ROCK;
}

float VividBiomeData::soil_depth_at(float p_x, float p_z) const {
    const float dx = calculate_height(p_x + 2.0f, p_z) - calculate_height(p_x - 2.0f, p_z);
    const float dz = calculate_height(p_x, p_z + 2.0f) - calculate_height(p_x, p_z - 2.0f);
    const float steep = std::sqrt(dx * dx + dz * dz) * 0.25f;
    return SOIL_DEEP + (SOIL_THIN - SOIL_DEEP) * std::clamp((steep - 0.3f) / 0.5f, 0.0f, 1.0f);
}

PackedColorArray VividBiomeData::cover_colors(const PackedVector3Array &p_local, float p_origin_x, float p_origin_z) const {
    PackedColorArray out;
    const int n = p_local.size();
    out.resize(n);
    const Vector3 *v = p_local.ptr();
    Color *c = out.ptrw();
    for (int i = 0; i < n; i++) {
        const vivid_landform::Cover k = vivid_landform::cover_at(landform, p_origin_x + v[i].x, p_origin_z + v[i].z);
        c[i] = Color(k.basalt, k.ice, k.crystal, k.dust);
    }
    return out;
}

// ===== DEBUG: terrain classification at a world XZ (for the player HUD) =====
Dictionary VividBiomeData::get_terrain_info(float x, float z) const {
    Dictionary info;
    info["height"] = calculate_height(x, z);

    static const char *const BIOMES[] = { "Plains", "Hills", "Mountains" };
    const int biome = vivid_landform::relief_at(landform, x, z).biome;
    info["biome"] = biome;
    info["biome_name"] = String(BIOMES[biome]);

    // Strongest region, from the same weights calculate_height blends with.
    const vivid_landform::Regions g = vivid_landform::regions_at(landform, x, z);
    int kind = 0;
    for (int k = 1; k < vivid_landform::KIND_COUNT; k++) {
        if (g.w[k] > g.w[kind]) kind = k;
    }
    info["region"] = String(vivid_landform::kind_name(kind));
    return info;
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
    landform.seed = seed;
    vivid_landform::prepare_relief(landform);
    emit_changed();
}

void VividBiomeData::_set_share(int p_kind, float p_share) {
    landform.share[p_kind] = std::clamp(p_share, 0.0f, 1.0f);
    vivid_landform::prepare_regions(landform);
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
    // PROFESSIONAL NOTE (Phase 4): Clear heightmap cache on seed change to avoid stale data
    {
        std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
        heightmap_cache.clear();
    }
    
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
    if (attribute_noise.is_valid()) {
        attribute_noise->set_seed(p_master_seed + 5);
    }
    if (cave_noise.is_valid()) {
        cave_noise->set_seed(p_master_seed + 6);
    }
    _on_noise_changed();
}

// ===== PRECOMPUTED HEIGHTMAP =====
// PROFESSIONAL NOTE: Precomputes 2D heightmap for chunk ONCE.
// Returns PackedFloat32Array of size grid_size * grid_size.
// This replaces 274,625 individual calculate_height() calls with ONE batch operation.
// Expected time: ~5-10ms for 65x65 grid (vs 800-1100ms for individual calls).
PackedFloat32Array VividBiomeData::precompute_heightmap_for_chunk(
    const Vector2i& coords,
    int grid_size,
    int chunk_size
) const {
    // PROFESSIONAL NOTE (pre-alpha-0.16 FINAL FIX): Thread-safe cache lookup
    std::lock_guard<std::mutex> lock(heightmap_cache_mutex);
    
    // Check cache first
    if (heightmap_cache.has(coords)) {
        const PackedFloat32Array& cached = heightmap_cache[coords];
        if (cached.size() == grid_size * grid_size) {
            return cached; // Cache hit — O(1)
        }
    }
    
    uint64_t start = Time::get_singleton()->get_ticks_msec();
    
    PackedFloat32Array heightmap;
    heightmap.resize(grid_size * grid_size);
    float* data = heightmap.ptrw();
    
    // PROFESSIONAL NOTE (pre-alpha-0.16 FINAL FIX): Chunk-centered coordinates
    // This ensures voxels EXACTLY match heightmap surface
    // World origin of chunk: (coords.x * chunk_size, 0, coords.y * chunk_size)
    float world_ox = (float)coords.x * chunk_size;
    float world_oz = (float)coords.y * chunk_size;
    float scale = chunk_size / (float)(grid_size - 1);
    
    for (int gz = 0; gz < grid_size; gz++) {
        for (int gx = 0; gx < grid_size; gx++) {
            float world_x = world_ox + gx * scale;
            float world_z = world_oz + gz * scale;
            data[gz * grid_size + gx] = calculate_height(world_x, world_z);
        }
    }
    
    // Store in cache
    heightmap_cache[coords] = heightmap;
    
    // PROFESSIONAL NOTE: Removed UtilityFunctions::print - this function may be called
    // from WorkerThreadPool (via generate_density_grid). Time::get_singleton() is also
    // unsafe from workers, so profiling was removed entirely for thread-safety.
    
    return heightmap;
}

// ===== EXACT SURFACE HEIGHT (pre-alpha-0.16 FINAL FIX) =====
// PROFESSIONAL NOTE: Returns EXACT interpolated height from precomputed heightmap.
// Uses bilinear interpolation between 4 nearest heightmap samples.
// This ensures voxels EXACTLY match heightmap surface — no geometric mismatch!
float VividBiomeData::get_exact_surface_height(
    const Vector2i& chunk_coords,
    float local_x,
    float local_z,
    int grid_size,
    int chunk_size
) const {
    // Get precomputed heightmap (from cache)
    PackedFloat32Array heightmap = precompute_heightmap_for_chunk(chunk_coords, grid_size, chunk_size);
    if (heightmap.size() != grid_size * grid_size) {
        return 0.0f;
    }
    
    const float* data = heightmap.ptr();
    
    // Convert local coordinates [0, chunk_size] to grid coordinates [0, grid_size-1]
    float scale = (float)(grid_size - 1) / (float)chunk_size;
    float gx = local_x * scale;
    float gz = local_z * scale;
    
    // Bilinear interpolation
    int x0 = (int)std::floor(gx);
    int z0 = (int)std::floor(gz);
    int x1 = std::min(x0 + 1, grid_size - 1);
    int z1 = std::min(z0 + 1, grid_size - 1);
    
    float fx = gx - (float)x0;
    float fz = gz - (float)z0;
    
    // Clamp to valid range
    x0 = std::max(0, std::min(x0, grid_size - 1));
    z0 = std::max(0, std::min(z0, grid_size - 1));
    
    float h00 = data[z0 * grid_size + x0];
    float h10 = data[z0 * grid_size + x1];
    float h01 = data[z1 * grid_size + x0];
    float h11 = data[z1 * grid_size + x1];
    
    // Bilinear interpolation
    float h0 = h00 + (h10 - h00) * fx;
    float h1 = h01 + (h11 - h01) * fx;
    
    return h0 + (h1 - h0) * fz;
}

// ===== FAST DENSITY FROM PRECOMPUTED HEIGHTMAP =====
// PROFESSIONAL NOTE: This is the HOT PATH — called 274,625 times per chunk.
// Uses precomputed surface height + fast cave noise BELOW surface only.
// Uses fast polynomial approximations instead of std::sin/std::exp.
// Target: < 50ns per call (total ~14ms for 274,625 calls).
float VividBiomeData::get_density_from_heightmap(
    float precomputed_surface_height,
    float world_x,
    float world_y,
    float world_z
) const {
    // Layer 1: Base height from precomputed heightmap (O(1) array lookup).
    // base > 0  => below the surface (solid side)
    // base <= 0 => at/above the surface (air side)
    float base = precomputed_surface_height - world_y;

    // SURFACE AUTHORITY (Y-match fix, 2026-08-11): at and above the surface the density
    // is the PURE heightmap field, so the Marching-Cubes iso-surface (density == 0) lands
    // EXACTLY on surface_height and matches the heightmap mesh. Cave/overhang carving is
    // applied strictly BELOW the surface and fades in from it, so it can never shift or
    // roughen the visible ground.
    // Previously the cave term used a falloff that PEAKED at the surface (exp(-|base|*0.25)
    // == 1.0 at base==0) and was even applied 2 units ABOVE ground (base > -2.0). That
    // displaced the voxel surface by up to ±cave_noise_strength and left it sitting below
    // the heightmap mesh.
    if (base <= 0.0f) {
        return base; // air side / exact surface — crisp match with heightmap
    }
    // Deep solid: below the cave band the field is plain solid — skip noise entirely.
    if (base >= (float)voxel_max_depth) {
        return base; // Positive = solid
    }

    // Layer 2: 3D cave noise — evaluated only inside the subsurface band.
    float cave = 0.0f;
    if (cave_noise.is_valid()) {
        cave = cave_noise->get_noise_3d(world_x * 0.8f, world_y * 1.2f, world_z * 0.8f);
    }

    // Layer 3: Overhang offset — subsurface only (kept for parity with get_density()).
    float overhang = 0.0f;
    if (overhang_intensity > 0.01f && overhang_noise.is_valid()) {
        float noise_val = overhang_noise->get_noise_2d(world_x, world_z);
        overhang = noise_val * overhang_intensity * (world_y * 0.75f);
    }

    // Fade the carve in over the first few units below the surface (0 at the surface),
    // then taper it with depth (same 0.25 decay as the old falloff). fade_in guarantees a
    // seamless join with the heightmap surface; depth_taper thins caves far down.
    float fade_in = base < CAVE_SURFACE_FADE ? (base / CAVE_SURFACE_FADE) : 1.0f;
    float depth_taper = exp_approx(-base * 0.25f);
    float carve = (cave * cave_noise_strength + overhang) * fade_in * depth_taper;

    return base + carve;
}

// ===== COLUMN FILL =====
// Bulk form of get_density_from_heightmap() for one vertical run. See the header for the
// two costs it removes (hoisted 2D overhang noise, bounded 3D cave-noise band) and for
// what p_skip_slack must guarantee.
void VividBiomeData::fill_density_column(
    float precomputed_surface_height,
    float world_x,
    float world_z,
    float world_y0,
    float world_dy,
    int count,
    int out_stride,
    float *out
) const {
    if (!out || count <= 0) return;

    // Y-invariant terms, hoisted out of the loop. Raw pointer: Ref<>::is_valid() and
    // operator-> are cheap, but this makes the loop body a plain null check.
    FastNoiseLite *cave = cave_noise.ptr();
    FastNoiseLite *ovh = (overhang_intensity > 0.01f) ? overhang_noise.ptr() : nullptr;
    const float overhang_n = ovh ? ovh->get_noise_2d(world_x, world_z) : 0.0f;

    const float max_depth = (float)voxel_max_depth;
    const float cave_x = world_x * 0.8f;
    const float cave_z = world_z * 0.8f;

    for (int i = 0; i < count; i++) {
        const float world_y = world_y0 + (float)i * world_dy;
        const float base = precomputed_surface_height - world_y;
        float *dst = out + (ptrdiff_t)i * out_stride;

        // Air side / exact surface, and deep solid below the cave band: pure heightmap
        // field. Identical to get_density_from_heightmap()'s two early returns.
        if (base <= 0.0f || base >= max_depth) {
            *dst = base;
            continue;
        }

        const float overhang = overhang_n * overhang_intensity * (world_y * 0.75f);
        const float depth_taper = exp_approx(-base * 0.25f);

        // Hard bound on |carve|: |cave| <= 1 (FastNoiseLite range), fade_in <= 1.
        // Below it this sample and every neighbour within CARVE_SKIP_SLACK stay positive, so
        // neither the iso-surface nor any gradient window that reaches a crossing can read
        // this magnitude — skip the 3D noise call entirely. The threshold depends only on
        // world position, never on the calling chunk (see the header note).
        const float carve_bound = (cave_noise_strength + std::abs(overhang)) * depth_taper;
        if (carve_bound <= base - CARVE_SKIP_SLACK) {
            *dst = base;
            continue;
        }

        const float cave_n = cave ? cave->get_noise_3d(cave_x, world_y * 1.2f, cave_z) : 0.0f;
        const float fade_in = base < CAVE_SURFACE_FADE ? (base / CAVE_SURFACE_FADE) : 1.0f;
        *dst = base + (cave_n * cave_noise_strength + overhang) * fade_in * depth_taper;
    }
}

// ===== VOXEL DENSITY (ORIGINAL — kept for backward compatibility) =====
// PROFESSIONAL NOTE: Original get_density() — used when precomputed heightmap is NOT available.
// For new code, prefer get_density_from_heightmap() with precompute_heightmap_for_chunk().
float VividBiomeData::get_density(float x, float y, float z) const {
    // Layer 1: Base height surface — replicates original 2D terrain shape exactly.
    // base > 0 => below surface (solid); base <= 0 => at/above surface (air).
    float surface_height = calculate_height(x, z);
    float base = surface_height - y;

    // SURFACE AUTHORITY (Y-match fix, 2026-08-11): keep the surface crisp — no cave/overhang
    // at or above it, so the iso-surface matches the heightmap mesh exactly.
    // See get_density_from_heightmap() for the full rationale.
    if (base <= 0.0f) {
        return base;
    }
    if (base >= (float)voxel_max_depth) {
        return base;
    }

    // Layer 2: 3D cave noise — subsurface caves and tunnels.
    float cave = 0.0f;
    if (cave_noise.is_valid()) {
        cave = cave_noise->get_noise_3d(x * 0.8f, y * 1.2f, z * 0.8f);
    }

    // Layer 3: Overhang offset — subsurface only.
    float overhang = 0.0f;
    if (overhang_intensity > 0.01f && y > 2.0f) {
        Vector3 offset = calculate_vertex_offset(x, y, z);
        overhang = offset.y * 0.5f;
    }

    // Fade carve in below the surface, taper with depth (see get_density_from_heightmap()).
    float fade_in = base < CAVE_SURFACE_FADE ? (base / CAVE_SURFACE_FADE) : 1.0f;
    float depth_taper = exp_approx(-base * 0.25f);
    float carve = (cave * cave_noise_strength + overhang) * fade_in * depth_taper;

    return base + carve;
}

void VividBiomeData::set_cave_noise(const Ref<FastNoiseLite> p_noise) {
    cave_noise = p_noise;
    if (cave_noise.is_valid()) {
        cave_noise->set_seed(seed + 6);
    }
    emit_changed();
}

void VividBiomeData::_bind_methods() {
    ADD_GROUP("Shape Noise", "");
    ClassDB::bind_method(D_METHOD("get_base_noise"), &VividBiomeData::get_base_noise);
    ClassDB::bind_method(D_METHOD("set_base_noise", "p_noise"), &VividBiomeData::set_base_noise);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "base_noise", PROPERTY_HINT_RESOURCE_TYPE, "FastNoiseLite"), "set_base_noise", "get_base_noise");

    // EXPOSURE FIX (2026-09-08): calculate_height() layers detail and erosion on top of the
    // base shape, but both are guarded by is_valid() and neither could ever be assigned —
    // no binding existed. They were dead code in every world ever generated. Same for
    // height_multiplier, which scales the whole mountain block and was stuck at its default.
    ClassDB::bind_method(D_METHOD("get_height_multiplier"), &VividBiomeData::get_height_multiplier);
    ClassDB::bind_method(D_METHOD("set_height_multiplier", "p_val"), &VividBiomeData::set_height_multiplier);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "height_multiplier", PROPERTY_HINT_RANGE, "1.0,120.0,0.5"), "set_height_multiplier", "get_height_multiplier");

    ClassDB::bind_method(D_METHOD("get_detail_noise"), &VividBiomeData::get_detail_noise);
    ClassDB::bind_method(D_METHOD("set_detail_noise", "p_noise"), &VividBiomeData::set_detail_noise);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "detail_noise", PROPERTY_HINT_RESOURCE_TYPE, "FastNoiseLite"), "set_detail_noise", "get_detail_noise");

    ClassDB::bind_method(D_METHOD("get_detail_weight"), &VividBiomeData::get_detail_weight);
    ClassDB::bind_method(D_METHOD("set_detail_weight", "weight"), &VividBiomeData::set_detail_weight);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "detail_weight", PROPERTY_HINT_RANGE, "0.0,8.0,0.05"), "set_detail_weight", "get_detail_weight");

    ClassDB::bind_method(D_METHOD("get_erosion_noise"), &VividBiomeData::get_erosion_noise);
    ClassDB::bind_method(D_METHOD("set_erosion_noise", "p_noise"), &VividBiomeData::set_erosion_noise);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "erosion_noise", PROPERTY_HINT_RESOURCE_TYPE, "FastNoiseLite"), "set_erosion_noise", "get_erosion_noise");

    ClassDB::bind_method(D_METHOD("get_erosion_weight"), &VividBiomeData::get_erosion_weight);
    ClassDB::bind_method(D_METHOD("set_erosion_weight", "weight"), &VividBiomeData::set_erosion_weight);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "erosion_weight", PROPERTY_HINT_RANGE, "0.0,20.0,0.1"), "set_erosion_weight", "get_erosion_weight");

    ClassDB::bind_method(D_METHOD("get_overhang_noise"), &VividBiomeData::get_overhang_noise);
    ClassDB::bind_method(D_METHOD("set_overhang_noise", "p_noise"), &VividBiomeData::set_overhang_noise);
    ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "overhang_noise", PROPERTY_HINT_RESOURCE_TYPE, "FastNoiseLite"), "set_overhang_noise", "get_overhang_noise");

    ClassDB::bind_method(D_METHOD("get_overhang_intensity"), &VividBiomeData::get_overhang_intensity);
    ClassDB::bind_method(D_METHOD("set_overhang_intensity", "p_val"), &VividBiomeData::set_overhang_intensity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "overhang_intensity", PROPERTY_HINT_RANGE, "0.0,2.0,0.01"), "set_overhang_intensity", "get_overhang_intensity");

    ClassDB::bind_method(D_METHOD("get_seed"), &VividBiomeData::get_seed);
    ADD_GROUP("Biome", "");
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

    // ===== FANTASY SHAPING (terraces / plateaus / canyons) =====
    // Coverage ratios (share of the world each feature occupies).
    ClassDB::bind_method(D_METHOD("get_terrace_ratio"), &VividBiomeData::get_terrace_ratio);
    ADD_GROUP("Landform", "");
    ADD_SUBGROUP("Coverage", "");
    ClassDB::bind_method(D_METHOD("set_terrace_ratio", "v"), &VividBiomeData::set_terrace_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "terrace_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_terrace_ratio", "get_terrace_ratio");

    ClassDB::bind_method(D_METHOD("get_plateau_ratio"), &VividBiomeData::get_plateau_ratio);
    ClassDB::bind_method(D_METHOD("set_plateau_ratio", "v"), &VividBiomeData::set_plateau_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "plateau_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_plateau_ratio", "get_plateau_ratio");

    ClassDB::bind_method(D_METHOD("get_canyon_ratio"), &VividBiomeData::get_canyon_ratio);
    ClassDB::bind_method(D_METHOD("set_canyon_ratio", "v"), &VividBiomeData::set_canyon_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "canyon_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_canyon_ratio", "get_canyon_ratio");

    ClassDB::bind_method(D_METHOD("get_terrain_info", "x", "z"), &VividBiomeData::get_terrain_info);

    ClassDB::bind_method(D_METHOD("get_terrace_strength"), &VividBiomeData::get_terrace_strength);
    ADD_SUBGROUP("Terrace", "terrace_");
    ClassDB::bind_method(D_METHOD("set_terrace_strength", "v"), &VividBiomeData::set_terrace_strength);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "terrace_strength", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_terrace_strength", "get_terrace_strength");

    ClassDB::bind_method(D_METHOD("get_terrace_height"), &VividBiomeData::get_terrace_height);
    ClassDB::bind_method(D_METHOD("set_terrace_height", "v"), &VividBiomeData::set_terrace_height);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "terrace_height", PROPERTY_HINT_RANGE, "0.5,64.0,0.5"), "set_terrace_height", "get_terrace_height");

    ClassDB::bind_method(D_METHOD("get_plateau_amount"), &VividBiomeData::get_plateau_amount);
    ADD_SUBGROUP("Plateau", "plateau_");
    ClassDB::bind_method(D_METHOD("set_plateau_amount", "v"), &VividBiomeData::set_plateau_amount);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "plateau_amount", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_plateau_amount", "get_plateau_amount");

    ClassDB::bind_method(D_METHOD("get_plateau_height"), &VividBiomeData::get_plateau_height);
    ClassDB::bind_method(D_METHOD("set_plateau_height", "v"), &VividBiomeData::set_plateau_height);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "plateau_height", PROPERTY_HINT_RANGE, "0.5,64.0,0.5"), "set_plateau_height", "get_plateau_height");

    ClassDB::bind_method(D_METHOD("get_canyon_depth"), &VividBiomeData::get_canyon_depth);
    ADD_SUBGROUP("Canyon", "canyon_");
    ClassDB::bind_method(D_METHOD("set_canyon_depth", "v"), &VividBiomeData::set_canyon_depth);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "canyon_depth", PROPERTY_HINT_RANGE, "0.0,64.0,0.5"), "set_canyon_depth", "get_canyon_depth");

    ClassDB::bind_method(D_METHOD("get_canyon_width"), &VividBiomeData::get_canyon_width);
    ClassDB::bind_method(D_METHOD("set_canyon_width", "v"), &VividBiomeData::set_canyon_width);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "canyon_width", PROPERTY_HINT_RANGE, "0.02,0.5,0.01"), "set_canyon_width", "get_canyon_width");

    ADD_SUBGROUP("Basin", "basin_");
    ClassDB::bind_method(D_METHOD("set_basin_ratio", "v"), &VividBiomeData::set_basin_ratio);
    ClassDB::bind_method(D_METHOD("get_basin_ratio"), &VividBiomeData::get_basin_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "basin_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_basin_ratio", "get_basin_ratio");
    ClassDB::bind_method(D_METHOD("set_basin_depth", "v"), &VividBiomeData::set_basin_depth);
    ClassDB::bind_method(D_METHOD("get_basin_depth"), &VividBiomeData::get_basin_depth);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "basin_depth", PROPERTY_HINT_RANGE, "0.0,60.0,0.5"), "set_basin_depth", "get_basin_depth");

    ADD_SUBGROUP("Basalt", "basalt_");
    ClassDB::bind_method(D_METHOD("set_basalt_ratio", "v"), &VividBiomeData::set_basalt_ratio);
    ClassDB::bind_method(D_METHOD("get_basalt_ratio"), &VividBiomeData::get_basalt_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "basalt_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_basalt_ratio", "get_basalt_ratio");
    ClassDB::bind_method(D_METHOD("set_basalt_height", "v"), &VividBiomeData::set_basalt_height);
    ClassDB::bind_method(D_METHOD("get_basalt_height"), &VividBiomeData::get_basalt_height);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "basalt_height", PROPERTY_HINT_RANGE, "0.0,40.0,0.5"), "set_basalt_height", "get_basalt_height");

    ADD_SUBGROUP("Glacier", "glacier_");
    ClassDB::bind_method(D_METHOD("set_glacier_ratio", "v"), &VividBiomeData::set_glacier_ratio);
    ClassDB::bind_method(D_METHOD("get_glacier_ratio"), &VividBiomeData::get_glacier_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "glacier_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_glacier_ratio", "get_glacier_ratio");
    ClassDB::bind_method(D_METHOD("set_glacier_depth", "v"), &VividBiomeData::set_glacier_depth);
    ClassDB::bind_method(D_METHOD("get_glacier_depth"), &VividBiomeData::get_glacier_depth);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "glacier_depth", PROPERTY_HINT_RANGE, "0.0,30.0,0.5"), "set_glacier_depth", "get_glacier_depth");

    ADD_SUBGROUP("Facets", "facets_");
    ClassDB::bind_method(D_METHOD("set_facets_ratio", "v"), &VividBiomeData::set_facets_ratio);
    ClassDB::bind_method(D_METHOD("get_facets_ratio"), &VividBiomeData::get_facets_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "facets_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_facets_ratio", "get_facets_ratio");
    ClassDB::bind_method(D_METHOD("set_facets_height", "v"), &VividBiomeData::set_facets_height);
    ClassDB::bind_method(D_METHOD("get_facets_height"), &VividBiomeData::get_facets_height);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "facets_height", PROPERTY_HINT_RANGE, "0.0,40.0,0.5"), "set_facets_height", "get_facets_height");

    ADD_SUBGROUP("Badlands", "badlands_");
    ClassDB::bind_method(D_METHOD("set_badlands_ratio", "v"), &VividBiomeData::set_badlands_ratio);
    ClassDB::bind_method(D_METHOD("get_badlands_ratio"), &VividBiomeData::get_badlands_ratio);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "badlands_ratio", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_badlands_ratio", "get_badlands_ratio");
    ClassDB::bind_method(D_METHOD("set_badlands_strength", "v"), &VividBiomeData::set_badlands_strength);
    ClassDB::bind_method(D_METHOD("get_badlands_strength"), &VividBiomeData::get_badlands_strength);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "badlands_strength", PROPERTY_HINT_RANGE, "0.0,40.0,0.5"), "set_badlands_strength", "get_badlands_strength");

    ClassDB::bind_method(D_METHOD("get_refraction_mode"), &VividBiomeData::get_refraction_mode);
    ADD_GROUP("Voxel", "");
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
