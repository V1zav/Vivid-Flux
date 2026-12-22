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

    // Derived by prepare_relief() / prepare_regions().
    float edge_hills = 0.0f;
    float edge_mountains = 0.0f;
    float edge_crest = 0.0f;
    float cumulative[KIND_COUNT] = {};
};

// Bump whenever the same Params would give a different surface: it is part of the world hash, so
// saved height caches of older worlds are recomputed instead of loaded (GEN-VERSION).
constexpr int GENERATOR_VERSION = 5;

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

// p_base: the biome's rolling noise at this point, -1..1.
float height_at(const Params &p, float x, float z, float p_base);

} // namespace vivid_landform

#endif
