#ifndef VIVID_HYDROLOGY_H
#define VIVID_HYDROLOGY_H

// HYDROLOGY — rivers, lakes and waterfalls of an endless world (docs/tech/WATER.md).
//
// The world is cut into square domains. Each one is an endorheic basin: all its rain runs to one
// terminal lake inside it, and no river comes near its border. So a domain needs nothing from its
// neighbours, two of them never disagree, and the land at a border is the untouched land.
//
//   land on an 8 m grid -> priority-flood from the terminal lake (every cell gets a way down) ->
//   rain added up along the ways -> hollows become lakes or are cut through -> water levels that
//   only fall downstream, gathered into waterfalls -> width, depth and speed from the discharge.
//
// The result is a few hundred river segments and an 8 m lake grid: carve() lays the beds, banks and
// lake floors into the land height, level_at() answers where the water stands. Pure C++, no Godot
// types; every const method is safe on any thread. A domain is worked out by the first thread that
// asks for it (~50 ms), the others that need it meanwhile wait.

#include "vivid_landform.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace vivid_hydrology {

constexpr float SIZE = 1280.0f; // side of a domain; domain (0, 0) has the world origin in its middle
constexpr float CELL = 8.0f;
constexpr int GRID = 160;       // cells per side
constexpr int NODES = GRID + 1;
constexpr int BAND = 6;         // cells along the border the water never enters (48 m)
constexpr float BIN = 16.0f;
constexpr int BINS = 80;
constexpr float BANK = 0.35f;   // the land stands this much over the water beside a channel
constexpr float DAM = 9.0f;     // strip around a lake that always stands over it
constexpr float LIP = 0.28f;    // where on its segment a waterfall starts to drop
constexpr float FALL_DROP = 2.2f; // a drop from here on is a waterfall, below it a cascade

// Hydraulic geometry (Leopold, Maddock 1953): w ~ Q^0.5, d ~ Q^0.4, v ~ Q^0.1. Q is counted in cells
// of average rain. The factors are ours: a brook of 5 m at its spring, a river of ~20 m at the end.
constexpr float RIVER_FROM = 420.0f; // discharge that keeps a channel open
float river_width(float p_discharge);
float river_depth(float p_discharge);
// Manning: v = d^(2/3) * slope^(1/2) / n, held within what a bed of this size can carry.
float river_speed(float p_depth, float p_slope);

// What the water is like, blended from the landforms around it.
struct Look {
    float r = 0.05f, g = 0.16f, b = 0.17f; // light it gives back from its depth
    float clarity = 1.0f;                  // 1: the bed is seen through ~5 m, 0.2: mud
    float warmth = 10.0f;                  // degrees; hot springs steam, cold water freezes
};

// Water on its way from what it was to what it will be: `from` metres over (or under) its final level until
// `begin`, there after `lasts` more. Seconds count from the change of the land. Falls off like the level of a
// tank with a hole (Torricelli). water.gdshader has the same formula.
struct Move {
    float from = 0, begin = 0, lasts = 0;
    float at(float p_since) const {
        if (lasts <= 0.0f || p_since >= begin + lasts) return 0.0f;
        const float left = p_since <= begin ? 1.0f : 1.0f - (p_since - begin) / lasts;
        return from * left * left;
    }
    float end() const { return lasts > 0.0f ? begin + lasts : 0.0f; }
};

struct Node {
    float x = 0, z = 0;
    float level = 0;  // surface of the water
    float half = 0;   // half of the width
    float depth = 0;  // at the middle
    float reach = 0;  // metres of bank reshaped beyond the channel
    float speed = 0;  // m/s
    float rough = 0;  // 0 calm .. 1 white water
    bool frozen = false; // no running water: ice, or dried out (settled)
    Look look;
    Move move;
    int sheet = -1;      // a stream over open ground has no bed: index of Domain::sheets
    bool runs() const { return !frozen || move.lasts > 0.0f; } // or the last of it is running off
};

struct Segment {
    int a = 0, b = 0; // nodes, downstream
    int chain = 0;    // one river from its spring to the mouth or to the river it joins
    bool fall = false;
};

struct Lake {
    float level = 0;
    float x = 0, z = 0; // its deepest cell
    int cells = 0;
    bool frozen = false, terminal = false;
    Look look;
    Move move;
};

struct Pool { // water that found a new place (settled): a pond on a 2 m grid, or a pit on the 1 m grid the land is dug on
    float level = 0, deep = 0, volume = 0;
    float x = 0, z = 0;   // its deepest cell
    float x0 = 0, z0 = 0; // corner of the grid
    float step = 2.0f;    // side of a cell
    int w = 0, h = 0, cells = 0;
    std::vector<float> floor; // ground of a wet cell, NONE elsewhere
    // While a pit fills, water runs to its deepest place over the ground: its height there, and when it comes. Or empty.
    std::vector<float> film, arrives;
    bool dug = false;     // it lies in a pit somebody made: cut off from other water it stays
    bool joined = false;  // open to a lake or a river
    bool kept = false;    // closed off with its water (Held): while it moves, all of it is there already
    double at = -1.0;     // world time when water came here (VividWater writes it): a rewind to before that empties it
    Look look;
    Move move;
    static constexpr float NONE = 1e9f;
    int cell(float px, float pz) const { // -1: outside or dry
        if (px < x0 || pz < z0) return -1;
        const int i = (int)((px - x0) / step), j = (int)((pz - z0) / step);
        return i < w && j < h && floor[(size_t)j * w + i] < NONE ? j * w + i : -1;
    }
    bool has(float px, float pz) const { return cell(px, pz) >= 0; }
    float level_at(int p_cell, float p_since) const {
        const float flat = level + move.at(p_since);
        return !film.empty() && p_since >= arrives[(size_t)p_cell] ? std::max(flat, film[(size_t)p_cell]) : flat;
    }
    float holds(float p_since) const { // m3 in it at that moment
        const float flat = level + move.at(p_since);
        float sum = 0.0f;
        for (const float f : floor) if (f < flat) sum += flat - f;
        return sum * step * step;
    }
};
struct Held { float x = 0, z = 0, volume = 0; double at = -1.0; float most = 1e9f; }; // water in a pit without a way in or out: the one thing the land alone does not tell.
// `most`: it was one water with a lake until now, and what a heap pushed out went back there: no higher than that.
struct Changed { float x0, z0, x1, z1; };        // where the land may differ from the generated one
constexpr float ACROSS[7] = { -1.0f, -0.62f, -0.28f, 0.0f, 0.28f, 0.62f, 1.0f }; // where a river's surface has vertices
using Sheet = std::array<float, 7>; // height of the ground there

struct Fall { // for spray and sound
    float x = 0, z = 0;       // middle of the foot
    float top = 0, foot = 0;
    float dx = 0, dz = 0;     // the way it falls
    float half = 0;
};

struct Water {
    bool here = false; // water stands over this point if the ground is below `level`
    float level = 0;
    float vx = 0, vz = 0; // current, m/s
    float rough = 0;
    bool fall = false;
    const Look *look = nullptr;
};

// How much of the ground cover the water decides: sand on beds and shores, ice where it froze.
struct Shore { float sand = 0, ice = 0; };

struct Domain {
    int ix = 0, iz = 0;
    float x0 = 0, z0 = 0; // corner
    std::vector<Node> nodes;
    std::vector<Segment> segments;
    std::vector<int> chain_end;     // past the last segment of each chain
    std::vector<Lake> lakes;
    std::vector<Fall> falls;
    std::vector<Pool> pools;        // these three only over changed land (settled)
    std::vector<Sheet> sheets;
    // OPEN-WAY: ground dug beside lakes and rivers, on a 1 m grid. Their sheets lie on under the banks; here they
    // are not water, what stands in such a pit is a Pool of its own. 32 x 32 bits a tile.
    static constexpr int TILE = 32, TILES = 40;
    std::vector<int16_t> dug_tile; // TILES * TILES, -1 none; empty when nothing is dug
    std::vector<std::array<uint32_t, TILE>> dug_bits;
    bool shut(float x, float z) const {
        if (dug_tile.empty()) return false;
        const int i = (int)(x - x0 + 0.5f), j = (int)(z - z0 + 0.5f);
        if (i < 0 || j < 0 || i >= TILE * TILES || j >= TILE * TILES) return false;
        const int t = dug_tile[(size_t)(j / TILE) * TILES + i / TILE];
        return t >= 0 && (dug_bits[(size_t)t][(size_t)(j % TILE)] >> (i % TILE) & 1u);
    }
    bool settled_over = false;
    float settles_in = 0;           // seconds until nothing moves any more
    std::vector<uint8_t> lake;      // per grid node: lake index + 1, spread a few cells outside
    std::vector<float> shore;       // metres to the shore, + inside a lake; meaningful where `lake`
    std::vector<uint32_t> bin_from; // BINS * BINS + 1
    std::vector<uint16_t> bin_items;
    // For tests and the log.
    float rain = 0, drained = 0;    // all the rain that fell inside, what reached the terminal lake
    float build_ms = 0;

    float carve(float x, float z, float p_land, float p_spread) const;
    Water water_at(float x, float z, float p_since = 1e9f) const; // p_since: seconds after the land changed
    Shore shore_at(float x, float z) const;

    // The same water over changed land (WATER-SETTLES, vivid_hydrology_settle.cpp). Null when nothing changes.
    // p_cut: metres taken off at a point, < 0 where ground was added. p_was: what is on screen now, p_since
    // seconds after its own change, so that the new water moves on from there; null: the end at once.
    // p_held: what stood in closed pits before. p_changed: boxes outside of which p_cut is 0; empty = anywhere.
    std::shared_ptr<Domain> settled(const std::function<float(float, float)> &p_ground, const std::function<float(float, float)> &p_cut,
                                    const Domain *p_was = nullptr, float p_since = 1e9f,
                                    const std::vector<Held> &p_held = {}, const std::vector<Changed> &p_changed = {}) const;
    std::vector<Held> held(float p_since) const; // what the pits hold at that moment
    void note_fall(const Segment &p_segment);
    void sort_into_bins(); // segments by place, for the questions above
};

class Map {
public:
    using Land = std::function<float(float, float)>; // the dry land; called from any thread

    Map(const vivid_landform::Params &p_params, Land p_land);
    ~Map();
    Map(const Map &) = delete;
    Map &operator=(const Map &) = delete;

    const Domain &domain_of(float x, float z) const { return domain(index(x), index(z)); }
    const Domain &domain(int ix, int iz) const;
    bool has(int ix, int iz) const; // worked out already? never waits for the work itself
    static int index(float v);

    // The land with beds, banks and lake floors. p_spread widens the channels for a coarse grid that
    // would otherwise step over them (the far shell, half of its step).
    float carve(float x, float z, float p_land, float p_spread = 0.0f) const { return domain_of(x, z).carve(x, z, p_land, p_spread); }

private:
    struct Slot;
    void _build(Domain &d) const;

    const uint64_t id; // never repeats: what a thread remembers about a dead map is not taken for ours
    vivid_landform::Params params;
    Land land;
    mutable std::mutex mutex;
    mutable std::unordered_map<uint64_t, std::unique_ptr<Slot>> slots; // lives as long as the map
};

} // namespace vivid_hydrology

#endif // VIVID_HYDROLOGY_H
