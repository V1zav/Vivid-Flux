#include "vivid_landform.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace vivid_landform {

namespace {

// ===== Scales (world units) =====
constexpr float REGION_CELL = 275.0f;   // mean landform size: ~14 s of running
constexpr float REGION_BLEND = 72.0f;   // width of the transition between landforms
constexpr float REGION_JITTER = 0.7f;   // <= 0.7 keeps the 3x3 cell search exact for REGION_BLEND
constexpr float RANGE_SCALE = 310.0f;   // size of a massif with its foothills
constexpr float ARRIVAL_INNER = 55.0f;  // calm ground around the Arca gate (world origin):
constexpr float ARRIVAL_OUTER = 130.0f; // spawn, extraction point and first steps are always safe
constexpr float ARRIVAL_HEIGHT = 2.0f;

inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float smooth(float e0, float e1, float x) {
    const float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

inline uint32_t hash2(int x, int z, uint32_t seed) {
    uint32_t h = seed * 0x9E3779B1u ^ (uint32_t)x * 0x85EBCA77u ^ (uint32_t)z * 0xC2B2AE3Du;
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    return h ^ (h >> 15);
}
inline float unit(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); } // [0,1)
inline uint32_t rehash(uint32_t h) { return hash2((int)h, 17, 0x51ED27u); }

// Gradient noise, C2, about -1..1.
float gnoise(float x, float z, uint32_t seed) {
    const float fx = std::floor(x), fz = std::floor(z);
    const int ix = (int)fx, iz = (int)fz;
    const float u = x - fx, v = z - fz;
    static const float G[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
        { 0.7071f, 0.7071f }, { -0.7071f, 0.7071f }, { 0.7071f, -0.7071f }, { -0.7071f, -0.7071f } };
    auto g = [&](int ox, int oz) {
        const float *d = G[hash2(ix + ox, iz + oz, seed) & 7];
        return d[0] * (u - (float)ox) + d[1] * (v - (float)oz);
    };
    const float su = u * u * u * (u * (u * 6.0f - 15.0f) + 10.0f);
    const float sv = v * v * v * (v * (v * 6.0f - 15.0f) + 10.0f);
    return 1.5f * lerp(lerp(g(0, 0), g(1, 0), su), lerp(g(0, 1), g(1, 1), su), sv);
}

// Ridged fractal 0..1: sharp crests, each octave fades out in the valleys of the one below, so
// spurs grow from the main crest instead of covering everything with even grain.
float ridged(float x, float z, uint32_t seed, int octaves) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f, carry = 1.0f;
    for (int i = 0; i < octaves; i++) {
        float r = 1.0f - std::fabs(gnoise(x, z, seed + (uint32_t)i));
        r = std::max(0.0f, r);
        r *= r;
        sum += r * amp * carry;
        norm += amp;
        carry = clamp01(r * 1.6f);
        amp *= 0.5f;
        const float nx = x * 1.62f + z * 1.18f; // rotate + scale ~2: no axis-aligned pile-up
        z = z * 1.62f - x * 1.18f;
        x = nx;
    }
    return sum / norm;
}

// Flat treads with a riser taking p_riser of each step.
inline float steps(float h, float step, float p_riser) {
    const float t = h / step;
    const float b = std::floor(t);
    return (b + smooth(1.0f - p_riser, 1.0f, t - b)) * step;
}

// Raw relief field, high where mountains stand. Mostly a two-octave body (broad massifs with
// bays and saddles) plus a ridged share that stretches neighbouring bodies into ranges. A purely
// ridged field draws even-width walls along its zero lines instead of mountains.
float range_field(const Params &p, float x, float z) {
    const uint32_t s = (uint32_t)p.seed;
    const float wx = x + 55.0f * gnoise(x / 190.0f, z / 190.0f, s + 11);
    const float wz = z + 55.0f * gnoise(x / 190.0f, z / 190.0f, s + 12);
    const float body = gnoise(wx / RANGE_SCALE, wz / RANGE_SCALE, s + 13) +
                       0.3f * gnoise(wx / 135.0f, wz / 135.0f, s + 14);
    const float chain = 1.0f - std::fabs(gnoise(wx / 520.0f, wz / 520.0f, s + 15));
    return body + 0.8f * chain;
}

// ===== WALL-RAMP =====
// The world is sampled every metre. A wall whose foot-to-top run is about two samples falls
// between them differently along its length, and a smooth cliff comes out ribbed. So walls are
// laid out in METRES: noise is turned into a distance by its own gradient, and the profile is a
// straight incline (which a metre grid reproduces exactly, however steep) with rounded ends no
// tighter than WALL_ROUND. p_run is the full foot-to-top run.
constexpr float WALL_ROUND = 1.6f;
inline float wall(float p_dist, float p_run) {
    const float t = clamp01(p_dist / p_run);
    const float k = std::min(0.5f, WALL_ROUND / p_run);
    const float v = 1.0f / (1.0f - k);
    if (t < k) return v * t * t / (2.0f * k);
    if (t > 1.0f - k) return 1.0f - v * (1.0f - t) * (1.0f - t) / (2.0f * k);
    return v * (t - 0.5f * k);
}

// Value of a field plus how fast it changes per metre. The floor keeps the distance finite
// around the field's own peaks, where there is no wall anyway.
template <typename Field>
inline float with_slope(const Field &p_field, float x, float z, float p_floor, float &r_slope) {
    constexpr float E = 1.5f;
    const float v = p_field(x, z);
    const float dx = (p_field(x + E, z) - v) / E, dz = (p_field(x, z + E) - v) / E;
    r_slope = std::max(p_floor, std::sqrt(dx * dx + dz * dz));
    return v;
}

inline float arrival(float x, float z) {
    return 1.0f - smooth(ARRIVAL_INNER, ARRIVAL_OUTER, std::sqrt(x * x + z * z));
}

// ===== Landforms. Each returns the full surface height; `ground` is the relief under it. =====

float terrace(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 100;
    float slope;
    const float rise = p.terrace_height * 4.0f;
    const float h = ground + with_slope([s, rise](float a, float b) {
        return rise * smooth(-0.35f, 0.75f, gnoise(a / 105.0f, b / 105.0f, s));
    }, x, z, 0.0f, slope);
    // Steeper hillside: the riser takes more of the step, so it never gets shorter than ~4 m.
    const float riser = std::min(0.8f, std::max(0.3f, 4.0f * slope / p.terrace_height));
    const float wobble = 1.2f * gnoise(x / 24.0f, z / 24.0f, s + 1);
    return lerp(h, steps(h + wobble, p.terrace_height, riser), p.terrace_strength);
}

float plateau(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 200;
    float slope;
    const float n = with_slope([s](float a, float b) {
        return gnoise(a / 92.0f, b / 92.0f, s) + 0.3f * gnoise(a / 31.0f, b / 31.0f, s + 1);
    }, x, z, 0.006f, slope);
    const float tier1 = wall((n - 0.04f) / slope, 5.5f);
    const float tier2 = wall((n - 0.38f) / slope, 4.0f);
    // Tops are cut level: the ground's own swell mostly disappears under the table.
    const float level = lerp(ground, ground * 0.55f, tier1 * p.plateau_amount);
    return level + p.plateau_height * (tier1 + 0.55f * tier2) * p.plateau_amount;
}

float canyon(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 300;
    // Zero lines of a noise are connected by construction: corridors join, never dead-end.
    float slope;
    const float c = std::fabs(with_slope([s](float a, float b) {
        const float wx = a + 16.0f * gnoise(a / 48.0f, b / 48.0f, s + 1);
        const float wz = b + 16.0f * gnoise(a / 48.0f, b / 48.0f, s + 2);
        return gnoise(wx / 125.0f, wz / 125.0f, s);
    }, x, z, 0.005f, slope));
    const float w = p.canyon_width * (0.75f + 0.5f * gnoise(x / 210.0f, z / 210.0f, s + 3));
    const float d = (c - w * 0.55f) / slope; // metres from the foot of the wall
    const float ledge = wall(d, 3.8f);
    const float rim = wall(d - 8.0f, 4.2f); // a ledge ~4 m wide between the two walls
    // The tableland stands above its surroundings and the floor sits near them, so a corridor
    // is a road through the region, not a pit.
    return ground * 0.6f + p.canyon_depth * (0.45f * ledge + 0.55f * rim);
}

float basin(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 400;
    return ground * 0.35f - p.basin_depth + 1.2f * gnoise(x / 60.0f, z / 60.0f, s);
}

float badlands(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 500;
    // One wind direction per world: long crests, short spacing.
    const float a = unit(hash2(1, 2, s)) * 3.14159f;
    const float ca = std::cos(a), sa = std::sin(a);
    const float along = x * ca + z * sa, across = -x * sa + z * ca;
    const float bend = 14.0f * gnoise(x / 90.0f, z / 90.0f, s + 1);
    const float r = 1.0f - std::fabs(gnoise(along / 105.0f, (across + bend) / 34.0f, s + 2));
    const float height = 0.65f + 0.45f * gnoise(x / 80.0f, z / 80.0f, s + 3);
    return ground + p.badlands_strength * r * r * height;
}

float basalt(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 600;
    constexpr float COL = 6.5f;
    // Nearest centre on a slightly shaken hexagonal lattice: columns, not a Voronoi mess.
    const float row_h = COL * 0.866f;
    const int rz = (int)std::floor(z / row_h);
    struct Column { float d = 1e9f, x = 0.0f, z = 0.0f; uint32_t h = 0; } a, b; // nearest two
    for (int j = rz - 1; j <= rz + 2; j++) {
        const float shift = (j & 1) ? 0.5f : 0.0f;
        const int rx = (int)std::floor(x / COL - shift);
        for (int i = rx; i <= rx + 1; i++) {
            const uint32_t h = hash2(i, j, s);
            const float px = ((float)i + shift + 0.22f * (unit(h) - 0.5f)) * COL;
            const float pz = ((float)j + 0.22f * (unit(rehash(h)) - 0.5f)) * row_h;
            const float d = (x - px) * (x - px) + (z - pz) * (z - pz);
            if (d < a.d) { b = a; a = { d, px, pz, h }; }
            else if (d < b.d) { b = { d, px, pz, h }; }
        }
    }
    // Height is decided per column, so tops are level and sides are walls. Clusters rise in
    // steps of a jumpable height at their edge and stand as walls in the middle.
    auto top = [&](const Column &c) {
        const float cluster = smooth(0.0f, 0.62f, gnoise(c.x / 62.0f, c.z / 62.0f, s + 1));
        const float r = unit(rehash(c.h ^ 0xA5A5u));
        return 0.35f * r + p.basalt_height * cluster * (0.7f + 0.6f * r);
    };
    constexpr float EDGE = 1.2f; // half the run of a column's wall
    // Distance to the shared face; the wall straddles it, so faces come out straight.
    const float gap = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z));
    const float face = (b.d - a.d) / (2.0f * std::max(1.0f, gap));
    const float ha = top(a);
    if (face >= EDGE) return ground + ha;
    return ground + lerp(top(b), ha, wall(face + EDGE, 2.0f * EDGE));
}

float glacier(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 700;
    const float a = unit(hash2(3, 4, s)) * 3.14159f;
    const float ca = std::cos(a), sa = std::sin(a);
    const float along = x * ca + z * sa, across = -x * sa + z * ca;
    // A tongue of ice: raised, smooth, long swells like a stopped sea.
    float h = ground * 0.8f + 5.0f + 2.4f * gnoise(along / 95.0f, across / 38.0f, s + 1);
    float slope;
    const float c = std::fabs(with_slope([s](float u, float v) {
        return gnoise(u / 120.0f, (v + 9.0f * gnoise(u / 40.0f, v / 40.0f, s + 4)) / 42.0f, s + 2);
    }, along, across, 0.004f, slope));
    const float open = smooth(-0.15f, 0.25f, gnoise(x / 85.0f, z / 85.0f, s + 3));
    return h - p.glacier_depth * (1.0f - wall(c / slope - 1.2f, 3.4f)) * open;
}

float facets(const Params &p, float x, float z, float ground) {
    const uint32_t s = (uint32_t)p.seed + 800;
    constexpr float CELL = 40.0f;
    const int ix = (int)std::floor(x / CELL), iz = (int)std::floor(z / CELL);
    float top = 0.0f;
    for (int j = iz - 1; j <= iz + 1; j++) {
        for (int i = ix - 1; i <= ix + 1; i++) {
            uint32_t h = hash2(i, j, s);
            if (unit(h) > 0.62f) continue;
            h = rehash(h); const float ox = (0.25f + 0.5f * unit(h)) * CELL;
            h = rehash(h); const float oz = (0.25f + 0.5f * unit(h)) * CELL;
            h = rehash(h); const float a = unit(h) * 6.28318f;
            h = rehash(h); const float size = 0.45f + 0.55f * unit(h);
            const float dx = x - ((float)i * CELL + ox), dz = z - ((float)j * CELL + oz);
            const float u = dx * std::cos(a) + dz * std::sin(a);
            const float v = -dx * std::sin(a) + dz * std::cos(a);
            // A slab: hexagonal outline, near-vertical sides, one flat tilted top. The low end
            // of the top meets the ground — a ramp up to a lookout.
            const float len = 17.0f * size, wid = 8.5f * size;
            const float outline = std::max(std::fabs(v) / wid, std::fabs(u) / len + 0.45f * std::fabs(v) / wid);
            const float side = (1.0f - outline) * wid * 4.0f;
            const float slab = p.facets_height * size * clamp01(0.5f + 0.5f * u / len);
            top = std::max(top, std::min(side, slab));
        }
    }
    return ground + top;
}

} // namespace

const char *kind_name(int p_kind) {
    static const char *const NAMES[KIND_COUNT] = { "Meadow", "Terrace", "Plateau", "Canyon",
        "Basin", "Badlands", "Basalt", "Glacier", "Facets" };
    return p_kind >= 0 && p_kind < KIND_COUNT ? NAMES[p_kind] : "?";
}

void prepare_relief(Params &p) {
    // Relief thresholds are quantiles of the field itself. A raw noise value is NOT a share:
    // noise crowds around its mean, so "value > 1 - share" gave ~0.3 % of the world to regions
    // configured at 70 % (REGION-SHARE, 2026-12-22).
    std::vector<float> v;
    constexpr int N = 90;
    v.reserve((size_t)N * N);
    for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++)
            v.push_back(range_field(p, ((float)i - N * 0.5f) * 173.0f, ((float)j - N * 0.5f) * 173.0f));
    std::sort(v.begin(), v.end());
    auto q = [&](float t) { return v[(size_t)(clamp01(t) * (float)(v.size() - 1))]; };
    float a = std::max(0.0f, p.plains), b = std::max(0.0f, p.hills), c = std::max(0.0f, p.mountains);
    if (a + b + c <= 0.0f) a = 1.0f;
    const float total = a + b + c;
    p.edge_hills = q(a / total);
    p.edge_mountains = q((a + b) / total);
    p.edge_crest = q(1.0f - 0.3f * c / total);
    // Zero shares collapse the bands; keep them ordered so the smoothsteps stay defined.
    p.edge_mountains = std::max(p.edge_mountains, p.edge_hills + 1e-3f);
    p.edge_crest = std::max(p.edge_crest, p.edge_mountains + 1e-3f);
    if (c <= 0.0f) p.edge_mountains = p.edge_crest = 1e6f;
}

void prepare_regions(Params &p) {
    float sum = 0.0f;
    for (int k = 1; k < KIND_COUNT; k++) sum += clamp01(p.share[k]);
    const float scale = sum > 1.0f ? 1.0f / sum : 1.0f;
    float at = 0.0f;
    for (int k = 1; k < KIND_COUNT; k++) {
        at += clamp01(p.share[k]) * scale;
        p.cumulative[k] = at;
    }
}

Regions regions_at(const Params &p, float x, float z) {
    const uint32_t s = (uint32_t)p.seed + 50;
    const float wx = x + 34.0f * gnoise(x / 95.0f, z / 95.0f, s + 1) + 7.0f * gnoise(x / 23.0f, z / 23.0f, s + 3);
    const float wz = z + 34.0f * gnoise(x / 95.0f, z / 95.0f, s + 2) + 7.0f * gnoise(x / 23.0f, z / 23.0f, s + 4);
    const float gx = wx / REGION_CELL, gz = wz / REGION_CELL;
    const int ix = (int)std::floor(gx), iz = (int)std::floor(gz);

    float d[9];
    int kind[9];
    float nearest = 1e9f;
    int n = 0;
    for (int j = iz - 1; j <= iz + 1; j++) {
        for (int i = ix - 1; i <= ix + 1; i++, n++) {
            const uint32_t h = hash2(i, j, s);
            const float px = (float)i + 0.5f + REGION_JITTER * (unit(h) - 0.5f);
            const float pz = (float)j + 0.5f + REGION_JITTER * (unit(rehash(h)) - 0.5f);
            d[n] = std::sqrt((gx - px) * (gx - px) + (gz - pz) * (gz - pz)) * REGION_CELL;
            nearest = std::min(nearest, d[n]);
            // R2 sequence over the lattice: uniform over any patch, neighbours far apart.
            double u = (double)unit(hash2(5, 6, s)) + (double)i * 0.7548776662466927 + (double)j * 0.5698402909980532;
            const float f = (float)(u - std::floor(u));
            kind[n] = MEADOW;
            for (int k = 1; k < KIND_COUNT; k++) {
                if (f < p.cumulative[k]) { kind[n] = k; break; }
            }
        }
    }

    Regions r;
    float total = 0.0f;
    for (int i = 0; i < 9; i++) {
        const float t = 1.0f - (d[i] - nearest) / REGION_BLEND;
        if (t <= 0.0f) continue;
        const float w = t * t * (3.0f - 2.0f * t);
        r.w[kind[i]] += w;
        total += w;
    }
    const float calm = arrival(x, z);
    for (float &w : r.w) w = w / total * (1.0f - calm);
    r.w[MEADOW] += calm;
    return r;
}

Relief relief_at(const Params &p, float x, float z) {
    const float f = range_field(p, x, z);
    const float open = 1.0f - arrival(x, z);
    Relief r;
    r.biome = f >= p.edge_mountains ? 2 : (f >= p.edge_hills ? 1 : 0);
    if (open < 0.5f) r.biome = 0;
    const float band = p.edge_mountains - p.edge_hills;
    r.hills = smooth(p.edge_hills - 0.25f * band, p.edge_mountains, f) * open;
    r.massif = smooth(p.edge_mountains - 0.35f * band, p.edge_crest, f) * open;
    return r;
}

Cover cover_at(const Params &p, float x, float z) {
    const Regions g = regions_at(p, x, z);
    Cover c;
    c.basalt = g.w[BASALT];
    c.ice = g.w[GLACIER];
    c.crystal = g.w[FACETS];
    c.dust = clamp01(g.w[BADLANDS] + g.w[CANYON] + 0.45f * g.w[PLATEAU] + 0.3f * g.w[TERRACE]);
    return c;
}

float noise2(float x, float z, uint32_t seed) { return gnoise(x, z, seed); }

float climate_base(const Params &p, float x, float z) {
    const uint32_t s = (uint32_t)p.seed + 900;
    const float world = 5.0f + 10.0f * unit(hash2(7, 8, s)); // cool .. warm world
    return world + 7.0f * gnoise(x / 1500.0f, z / 1500.0f, s + 1);
}

Climate climate_at(const Params &p, float x, float z, float y) {
    const uint32_t s = (uint32_t)p.seed + 900;
    static const float HEAT[KIND_COUNT] = { 0, 1, -1, 5, -1, 9, 12, -17, -2 };
    static const float WET[KIND_COUNT] = { 0, 0, -0.05f, -0.2f, 0.3f, -0.35f, -0.15f, 0.1f, 0 };
    const Regions g = regions_at(p, x, z);
    Climate c;
    c.temperature = climate_base(p, x, z) - CLIMATE_LAPSE * (y - CLIMATE_GROUND);
    c.humidity = 0.55f + 0.35f * gnoise(x / 1100.0f, z / 1100.0f, s + 2) + 0.004f * std::max(0.0f, y); // hills catch rain
    for (int k = 0; k < KIND_COUNT; k++) {
        c.temperature += g.w[k] * HEAT[k];
        c.humidity += g.w[k] * WET[k];
    }
    c.humidity = std::min(1.0f, std::max(0.05f, c.humidity));
    return c;
}

float height_at(const Params &p, float x, float z, float p_base) {
    const uint32_t s = (uint32_t)p.seed;
    const Relief r = relief_at(p, x, z);
    const Regions g = regions_at(p, x, z);
    const float calm = arrival(x, z);
    const float roll = 0.5f + 0.5f * p_base;

    // Plains carry a long swell, so "flat" still has a horizon to crest.
    float ground = 3.5f + 4.0f * gnoise(x / 150.0f, z / 150.0f, s + 21) + 2.2f * roll;
    ground += r.hills * (6.0f + 13.0f * roll);
    if (r.massif > 0.0f) {
        // A massif is a broad body with spurs, not a cone: the envelope rises fast to a
        // shoulder, ridges decide the rest, and tilted strata cut cliffs and ledges into it.
        const float size = 0.8f + 0.35f * gnoise(x / 260.0f, z / 260.0f, s + 22);
        const float spur = ridged(x / 118.0f, z / 118.0f, s + 23, 4);
        float body = p.massif_height * size * r.massif * (0.5f + 0.75f * spur);
        const float tilt = 5.0f * gnoise(x / 130.0f, z / 130.0f, s + 28);
        const float cut = steps(body + tilt, 11.0f, 0.42f) - tilt;
        body = lerp(body, cut, 0.55f * smooth(0.1f, 0.5f, r.massif));
        ground += std::max(0.0f, body);
    }
    ground = lerp(ground, ARRIVAL_HEIGHT + roll, calm);

    float h = 0.0f;
    if (g.w[MEADOW] > 0.0f) h += g.w[MEADOW] * ground;
    if (g.w[TERRACE] > 0.0f) h += g.w[TERRACE] * terrace(p, x, z, ground);
    if (g.w[PLATEAU] > 0.0f) h += g.w[PLATEAU] * plateau(p, x, z, ground);
    if (g.w[CANYON] > 0.0f) h += g.w[CANYON] * canyon(p, x, z, ground);
    if (g.w[BASIN] > 0.0f) h += g.w[BASIN] * basin(p, x, z, ground);
    if (g.w[BADLANDS] > 0.0f) h += g.w[BADLANDS] * badlands(p, x, z, ground);
    if (g.w[BASALT] > 0.0f) h += g.w[BASALT] * basalt(p, x, z, ground);
    if (g.w[GLACIER] > 0.0f) h += g.w[GLACIER] * glacier(p, x, z, ground);
    if (g.w[FACETS] > 0.0f) h += g.w[FACETS] * facets(p, x, z, ground);
    return h;
}

} // namespace vivid_landform
