#ifndef VIVID_LANDFORM_H
#define VIVID_LANDFORM_H

// VividLandform — the shape of an Arca: relief (plains / hills / massifs) x regions (landforms).
//
// Pure functions of (x, z, Params): no Godot types, no state, safe on any thread. All noise in
// here is inlined C++ — a FastNoiseLite call is a GDExtension boundary ptrcall (~150 ns), and
// one height needs a few dozen lookups. VividBiomeData owns the Params and is the only caller.
//
// Two independent layers, so every share in the Inspector is a real share of the world:
//   relief  — one ridged field, cut at its own QUANTILES (measured, never assumed).
//             The field runs in chains, so massifs form ranges with foothills and passes.
//   regions — warped Voronoi cells; a cell's landform comes from a low-discrepancy sequence, so
//             shares hold exactly and neighbours differ. Heights blend across cell borders.

#include <cstdint>

namespace vivid_landform {

enum Kind {
    MEADOW = 0, // rolling lowland, the resting state between accents
    TERRACE,    // stepped slopes
    PLATEAU,    // mesas: flat tables with cliff edges
    CANYON,     // tableland cut by connected corridors
    BASIN,      // sunken flat bowl
    BADLANDS,   // wind-cut parallel ridges (Squall)
    BASALT,     // hexagonal column fields (basalt wastes of Fire, LORE_CANON §1)
    GLACIER,    // frozen swells with crevasses (time-frozen glaciers, LORE_CANON §1)
    FACETS,     // tilted slabs of the Lens breaking through the ground
    KIND_COUNT
};

const char *kind_name(int p_kind);

struct Params {
    int seed = 0;

    // Relief shares, any scale (normalized in prepare_relief()).
    float plains = 66.0f;
    float hills = 24.0f;
    float mountains = 10.0f;
    float massif_height = 20.0f; // world units, foot to crest of a typical massif

    // Region shares 0..1; the meadow takes the rest. A sum above 1 is scaled down.
    float share[KIND_COUNT] = {};

    float terrace_strength = 0.0f;
    float terrace_height = 6.0f;
    float plateau_amount = 0.0f;
    float plateau_height = 10.0f;
    float canyon_depth = 0.0f;
    float canyon_width = 0.12f;
    float basin_depth = 0.0f;
    float badlands_strength = 0.0f;
    float basalt_height = 9.0f;
    float glacier_depth = 7.0f;
    float facets_height = 14.0f;
    float water = 1.0f; // rain of the world, 0 is a dry one (vivid_hydrology)

    // Derived by prepare_relief() / prepare_regions().
    float edge_hills = 0.0f;
    float edge_mountains = 0.0f;
    float edge_crest = 0.0f;
    float cumulative[KIND_COUNT] = {};
};

// Bump whenever the same Params would give a different surface: it is part of the world hash, so
// saved height caches of older worlds are recomputed instead of loaded (GEN-VERSION).
constexpr int GENERATOR_VERSION = 6;

// Call after changing the seed or a relief share; a few ms (samples the relief field).
void prepare_relief(Params &p);
// Call after changing a region share.
void prepare_regions(Params &p);

struct Regions {
    float w[KIND_COUNT] = {}; // sums to 1
};
Regions regions_at(const Params &p, float x, float z);

struct Relief {
    float hills = 0.0f;    // 0 plains .. 1 top of the foothills
    float massif = 0.0f;   // 0 .. 1 crest line
    int biome = 0;         // 0 plains, 1 hills, 2 mountains
};
Relief relief_at(const Params &p, float x, float z);

// Ground cover for the terrain shader, 0..1 each; what is left is grass. Carried per vertex
// (COLOR), so it is continuous across chunks and LODs. Slope and height rules stay in the shader.
struct Cover {
    float basalt = 0.0f;
    float ice = 0.0f;
    float crystal = 0.0f;
    float dust = 0.0f;
};
Cover cover_at(const Params &p, float x, float z);

// CLIMATE: temperature of the world (seed), of the place (a slow field, the landform) and of the
// height. A real lapse of 6.5 degrees per kilometre would be nothing on 60 m mountains, so it is
// steeper here: LAPSE puts the frost line near the lasting snow of terrain.gdshader.
constexpr float CLIMATE_LAPSE = 0.35f;  // degrees per metre
constexpr float CLIMATE_GROUND = 4.0f;  // the height the base temperature is given for
// What a landform adds to it, by the cover weights the terrain shader has (basalt, ice, crystal, dust).
constexpr float CLIMATE_COVER[4] = { 12.0f, -17.0f, -2.0f, 6.0f };
constexpr float LASTING_FROST = -3.0f; // mean temperature under which snow stays the year round
inline float snow_line(float p_base) { return CLIMATE_GROUND + (p_base - LASTING_FROST) / CLIMATE_LAPSE; }
struct Climate {
    float temperature = 10.0f; // degrees
    float humidity = 0.5f;     // 0 desert .. 1 marsh: share of the weather fronts that bring rain
};
float climate_base(const Params &p, float x, float z); // world and place, no landform, no height
Climate climate_at(const Params &p, float x, float z, float y);

// Smooth noise, about -1..1, for whoever shapes the land with the same functions.
float noise2(float x, float z, uint32_t seed);

// p_base: the biome's rolling noise at this point, -1..1.
float height_at(const Params &p, float x, float z, float p_base);

} // namespace vivid_landform

#endif
