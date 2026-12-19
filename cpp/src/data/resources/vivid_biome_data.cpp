#include "vivid_biome_data.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <cmath>

// Ratio between the biome-mask sample rate and the landform sample rate: the mask reads
// base_noise at BIOME_SCALE x the landform coordinates, so its features are 1/BIOME_SCALE
// times larger. One `frequency` therefore drives BOTH bands, and 0.05 tied them 20:1 —
// a landform period small enough to look natural (~170 units) pushed the biome mask past
// 3000 units, larger than the whole pregenerated world, so every chunk landed in one biome.
// 5:1 keeps landform and biome regions in usable ranges from a single frequency.
const float BIOME_SCALE = 0.2f;

// Depth (world units below the surface) over which the cave carve fades in from zero.
// Single owner for get_density(), get_density_from_heightmap() and fill_density_column() —
// they must agree or the voxel surface drifts off the heightmap mesh.
static constexpr float CAVE_SURFACE_FADE = 3.0f;

// Share of detail_weight that survives in lowlands. Detail amplitude scales from this floor up
// to the full weight on rock, so the cel ramp stays clean where the player runs while peaks keep
// their grain.
static constexpr float DETAIL_LOWLAND_FLOOR = 0.2f;
// Fraction of a plateau step spent climbing its edge. Small = mesa-like; 0 = a vertical wall.
static constexpr float PLATEAU_RISER = 0.22f;

// World units of margin required before the cave-noise skip may fire. Must exceed the largest
// |Δbase| across one grid edge anywhere in the world — the Y step (1) plus the steepest
// adjacent surface-height delta — PLUS the reach of the Surface Nets gradient window (1 more
// sample). 6 covers a 5:1 slope between adjacent samples. Deliberately a constant: making it
// terrain-dependent is what made neighbouring chunks disagree.
static constexpr float CARVE_SKIP_SLACK = 6.0f;

// Hermite smoothstep clamped to [0,1]. Used wherever a landform boundary must be C1 — a bare
// clamp() there leaves a crease and a branch leaves a cliff.
static inline float _smoothstep01(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

using namespace godot;

VividBiomeData::VividBiomeData() {
    attribute_noise.instantiate();
    attribute_noise->set_frequency(0.01f);
    attribute_noise->set_noise_type(FastNoiseLite::TYPE_VALUE);
    
    // mountain_mask gates vertical_boost — the x25 cubic that turns a hill into a peak — so it
    // decides WHERE dramatic massifs appear. TYPE_VALUE is grid-aligned and C0, which put
    // square edges on that gate; smooth simplex keeps the boundary organic.
    // Frequency: sampled at raw world coords below (see the double-scaling note there), so
    // 0.0015 gives ~660-unit massif regions — about ten chunks at chunk_size 64.
    mountain_mask.instantiate();
    mountain_mask->set_frequency(0.0015f);
    mountain_mask->set_noise_type(FastNoiseLite::TYPE_SIMPLEX_SMOOTH);

    // overhang_noise is deliberately NOT instantiated here. It is an exported resource
    // property, and Godot warns ("Instantiated FastNoiseLite used as default value") when such
    // a property defaults to a live resource — the instance would be shared by every
    // VividBiomeData. Same reasoning as cave_noise above: the scene assigns it.

    // FANTASY SHAPING NOISES (2026-08-12). Instantiated with sensible frequencies; effects stay
    // OFF until their strength params are raised in the Inspector.
    plateau_noise.instantiate();
    plateau_noise->set_frequency(0.004f);              // large plateaus/mesas
    plateau_noise->set_noise_type(FastNoiseLite::TYPE_VALUE);
    canyon_noise.instantiate();
    canyon_noise->set_frequency(0.003f);               // canyon spacing
    canyon_noise->set_noise_type(FastNoiseLite::TYPE_PERLIN);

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
    // DOUBLE-SCALING FIX (2026-09-08): the call multiplied world coords by 0.005 AND the
    // resource applied its own frequency 0.005, giving an effective 0.000025 — a period of
    // 40 000 units against a world 1 536 units across. mountain_factor was therefore very
    // nearly constant everywhere, so every region got the same vertical_boost and the map had
    // no massif geography at all. Sample raw; the resource's frequency is the only scale.
    float mountain_mask_val = mountain_mask->get_noise_2d(world_x, world_z); 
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

    // 4. Biome blend: plains -> hills -> mountains.
    //
    // KNIFE-WALL FIX (2026-09-08): the lerp ran to transition_end = hills_edge + 0.05, but the
    // branch switched to pure mountains_h at mask == hills_edge. The blend therefore only ever
    // reached smooth_t ~= 0.94 before the branch flipped it to 1.0, leaving a hard step of
    // (1 - smooth_t) * (mountains_h - plains_h) — about 3 world units at the current ratios, and
    // growing as mountains_ratio rises. That step follows the mask iso-contour: a smooth curve
    // at an arbitrary angle to the chunk grid. It is the "endless straight cliff".
    // One smoothstep that saturates exactly AT hills_edge is continuous by construction, and
    // above hills_edge it is already 1.0, so the mountain side is unchanged.
    const float rock = _smoothstep01(plains_edge - 0.05f, hills_edge, mask);
    const float plains_h = base_shape * 2.0f;
    float final_y = plains_h * (1.0f - rock) + mountains_h * rock;

    // 5. Detail and erosion.
    // Detail amplitude follows terrain character — the full weight on rock, DETAIL_LOWLAND_FLOOR
    // of it in lowlands — so the cel ramp stays clean where the player runs while peaks keep
    // their grain. Erosion is one large swell applied everywhere; it is what gives mountains a
    // massive base rather than a cone.
    // Both used to be added TWICE on the plains branch (into plains_h, then again below), which
    // made lowlands rougher than peaks — the exact opposite of the intent.
    if (detail_noise.is_valid()) {
        const float detail_amp = detail_weight * (DETAIL_LOWLAND_FLOOR + (1.0f - DETAIL_LOWLAND_FLOOR) * rock);
        final_y += detail_noise->get_noise_2d(world_x * 0.15f, world_z * 0.15f) * detail_amp;
    }
    if (erosion_noise.is_valid()) final_y += erosion_noise->get_noise_2d(world_x * 0.005f, world_z * 0.005f) * erosion_weight;

    // Base terrain floor (unchanged): base plains/hills/mountains never go below 0.
    final_y = std::max(0.0f, final_y);

    // 6. FANTASY SHAPING — REGION-BASED (2026-08-13 v2).
    //    Terraces / plateaus / canyons live in large, connected, variable-size REGIONS (domain-warped
    //    low-freq masks in _region_weights), not per-point speckle. `*_ratio` = share of the world
    //    each region type covers; intensity params = magnitude inside a region. Features may overlap;
    //    apply plateau → terrace → canyon so canyons carve last. Pure function of (x,z,seed).
    {
        RegionWeights rw = _region_weights(world_x, world_z);

        // BASIN: open lowland bowl. Pulls the surface toward a floor derived from the same macro
        // field the canyon floor uses, so adjacent basins settle at consistent heights instead of
        // each finding its own level. Applied first, so terraces and badlands can still shape it.
        // The world had no flat, runnable ground at all — every square metre was a slope.
        if (rw.basin > 0.001f && basin_depth > 0.01f) {
            float macro = ((base_noise->get_noise_2d(world_x * 0.008f, world_z * 0.008f)) + 1.0f) * 0.5f * 18.0f;
            final_y += ((macro - basin_depth) - final_y) * rw.basin;
        }

        // PLATEAU: flatten toward a lifted table (steep mesa edges from the region border).
        //
        // KNIFE-WALL FIX (2026-09-08): std::round() is a step function OF final_y, so the table
        // jumped a whole plateau_height the moment the surface crossed a half-step. Multiplied by
        // w that is a vertical wall of plateau_height * plateau_amount — over 11 world units at
        // the current settings — running along a height iso-contour. Same defect class as the
        // biome-branch cliff, different cause. Replaced with floor + a smoothstep riser: the mesa
        // edge stays steep (PLATEAU_RISER of a step) but is finite and C1.
        if (rw.plateau > 0.001f && plateau_amount > 0.001f && plateau_height > 0.01f) {
            float w = rw.plateau * plateau_amount;
            float th = final_y / plateau_height;
            float step_base = std::floor(th);
            float riser_t = _smoothstep01(1.0f - PLATEAU_RISER, 1.0f, th - step_base);
            float table = (step_base + riser_t + 1.0f) * plateau_height;
            final_y += (table - final_y) * w;
        }
        // TERRACE: stepped profile (flat tread + steep riser).
        if (rw.terrace > 0.001f && terrace_strength > 0.001f && terrace_height > 0.01f) {
            float w = rw.terrace * terrace_strength;
            float th = final_y / terrace_height;
            float base = std::floor(th);
            float frac = th - base;
            const float riser = 0.35f;
            float riser_t = std::clamp((frac - (1.0f - riser)) / riser, 0.0f, 1.0f);
            float stepped = (base + riser_t) * terrace_height;
            final_y += (stepped - final_y) * w;
        }
        // CANYON: connected ridge corridors WITHIN canyon-land regions; varied width/depth, flat
        // floor along a run, digs below the surrounding surface.
        // BADLANDS: eroded ridge field. 1 - |n| puts a crest along every zero line of the noise;
        // squaring sharpens the crest and flattens the troughs, which reads as wind-cut rock
        // rather than dunes. Additive, so it rides on whatever landform is underneath.
        if (rw.badlands > 0.001f && badlands_strength > 0.01f && canyon_noise.is_valid()) {
            float n = canyon_noise->get_noise_2d(world_x * 4.0f, world_z * 4.0f);
            float ridge = 1.0f - std::abs(n);
            final_y += (ridge * ridge - 0.4f) * badlands_strength * rw.badlands;
        }

        if (rw.canyon > 0.001f && canyon_depth > 0.01f && canyon_noise.is_valid()) {
            float wvar = (canyon_noise->get_noise_2d(world_x * 0.05f + 811.0f, world_z * 0.05f + 811.0f) + 1.0f) * 0.5f;
            float dvar = (canyon_noise->get_noise_2d(world_z * 0.05f - 517.0f, world_x * 0.05f - 517.0f) + 1.0f) * 0.5f;
            float eff_width = std::clamp(canyon_width * (0.6f + 0.9f * wvar), 0.02f, 0.6f);
            float eff_depth = canyon_depth * (0.4f + 1.4f * dvar);
            // Ridge corridor: 1 at the canyon centre-line, 0 at its walls (connected by construction).
            float cn = canyon_noise->get_noise_2d(world_x, world_z);
            float ridge = 1.0f - std::abs(cn);
            float rt = std::clamp((ridge - (1.0f - eff_width)) / eff_width, 0.0f, 1.0f);
            float carve = (rt * rt * (3.0f - 2.0f * rt)) * rw.canyon; // gated by canyon-land coverage
            // Flat floor along the run + below surroundings: low-freq macro height minus depth.
            float macro = ((base_noise->get_noise_2d(world_x * 0.008f, world_z * 0.008f)) + 1.0f) * 0.5f * 18.0f;
            float floor_target = macro - eff_depth;
            final_y += (floor_target - final_y) * carve;
        }
    }

    // Allow canyons to dig BELOW zero (base terrain never goes negative on its own). Bounded floor
    // keeps the voxel grid / collision sane.
    return std::max(-128.0f, final_y);
}

// ===== REGION-BASED SHAPING masks (2026-08-13) =====
// Large, connected, variable-size regions via a domain-warped low-frequency field sampled at three
// decorrelated offsets (one per feature). `ratio` sets coverage by thresholding the field (higher
// ratio → lower threshold → more of the world). Deterministic in (x,z,seed) → edge-sync safe.
VividBiomeData::RegionWeights VividBiomeData::_region_weights(float world_x, float world_z) const {
    RegionWeights w;
    if (plateau_noise.is_null()) return w;
    // All landforms disabled → the two domain-warp samples below would be pure waste.
    if (terrace_ratio <= 0.001f && plateau_ratio <= 0.001f && canyon_ratio <= 0.001f &&
        basin_ratio <= 0.001f && badlands_ratio <= 0.001f) {
        return w;
    }

    auto sstep = [](float a, float b, float x) -> float {
        if (b <= a) return x >= b ? 1.0f : 0.0f;
        float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };

    // Domain warp → organic, variable-size region borders (breaks uniform blobs).
    const float warp_amt = 130.0f;
    float warpx = plateau_noise->get_noise_2d(world_x * 0.5f + 400.0f, world_z * 0.5f + 400.0f);
    float warpz = plateau_noise->get_noise_2d(world_z * 0.5f - 400.0f, world_x * 0.5f - 400.0f);
    float rx = world_x + warpx * warp_amt;
    float rz = world_z + warpz * warp_amt;

    // Low-freq region field (plateau_noise freq 0.004 * 0.25 → ~1000-unit / ~30-chunk regions),
    // sampled at 3 large offsets so the feature masks are independent.
    auto field = [&](float ox, float oz) -> float {
        return (plateau_noise->get_noise_2d((rx + ox) * 0.25f, (rz + oz) * 0.25f) + 1.0f) * 0.5f; // [0,1]
    };
    // Coverage from ratio: active where field > (1 - ratio); soft band → connected regions.
    // The field sample is taken LAZILY, inside the ratio check. Each one is a GDExtension
    // boundary ptrcall and _region_weights runs once per calculate_height(), i.e. once per
    // heightmap sample — 4225 times per chunk at chunk_size 64. Evaluating all five and then
    // discarding the disabled ones cost the same as using them; now a landform switched off in
    // the Inspector costs literally nothing.
    auto cover = [&](float ox, float oz, float ratio) -> float {
        float r = std::clamp(ratio, 0.0f, 1.0f);
        if (r <= 0.001f) return 0.0f;
        const float thr = 1.0f - r;
        const float band = 0.10f;
        return sstep(thr - band, thr + band, field(ox, oz));
    };

    w.terrace  = cover(0.0f, 0.0f, terrace_ratio);
    w.plateau  = cover(1731.0f, 1731.0f, plateau_ratio);
    w.canyon   = cover(-2417.0f, -2417.0f, canyon_ratio);
    w.basin    = cover(5303.0f, -1289.0f, basin_ratio);
    w.badlands = cover(-4111.0f, 3677.0f, badlands_ratio);
    return w;
}

// ===== DEBUG: terrain classification at a world XZ (for the player HUD) =====
Dictionary VividBiomeData::get_terrain_info(float x, float z) const {
    Dictionary info;
    info["height"] = calculate_height(x, z);

    int biome = 0;
    String biome_name = "Plains";
    if (base_noise.is_valid()) {
        float bn = base_noise->get_noise_2d(x * BIOME_SCALE, z * BIOME_SCALE);
        float mask = (bn + 1.0f) * 0.5f;
        if (mask >= hills_edge) { biome = 2; biome_name = "Mountains"; }
        else if (mask >= plains_edge) { biome = 1; biome_name = "Hills"; }
        else { biome = 0; biome_name = "Plains"; }
    }
    info["biome"] = biome;
    info["biome_name"] = biome_name;

    // Region label from the SAME masks calculate_height uses (never drift). Report the strongest
    // region with meaningful coverage; canyon means "in a canyon-land region" (carve is on ridges).
    // Report the strongest region with meaningful coverage. Ordered by how strongly each one
    // reshapes the surface, so the label names what the player is actually standing on when
    // regions overlap. Canyon means "in canyon country" — the carve itself follows ridge lines.
    RegionWeights rw = _region_weights(x, z);
    const float thr = 0.5f;
    struct { const char *name; float w; } ranked[] = {
        { "Canyon",   rw.canyon },
        { "Badlands", rw.badlands },
        { "Plateau",  rw.plateau },
        { "Basin",    rw.basin },
        { "Terrace",  rw.terrace },
    };
    String region = "Base";
    float best = thr;
    for (const auto &r : ranked) {
        if (r.w > best) { best = r.w; region = String(r.name); }
    }
    info["region"] = region;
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
    if (mountain_mask.is_valid()) {
        mountain_mask->set_seed(p_master_seed + 4);
    }
    if (attribute_noise.is_valid()) {
        attribute_noise->set_seed(p_master_seed + 5);
    }
    if (cave_noise.is_valid()) {
        cave_noise->set_seed(p_master_seed + 6);
    }
    if (plateau_noise.is_valid()) {
        plateau_noise->set_seed(p_master_seed + 7);
    }
    if (canyon_noise.is_valid()) {
        canyon_noise->set_seed(p_master_seed + 8);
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

    ClassDB::bind_method(D_METHOD("get_plateau_threshold"), &VividBiomeData::get_plateau_threshold);
    ClassDB::bind_method(D_METHOD("set_plateau_threshold", "v"), &VividBiomeData::set_plateau_threshold);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "plateau_threshold", PROPERTY_HINT_RANGE, "0.0,1.0,0.01"), "set_plateau_threshold", "get_plateau_threshold");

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
