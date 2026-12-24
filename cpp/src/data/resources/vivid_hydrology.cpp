#include "vivid_hydrology.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <cmath>
#include <queue>

namespace vivid_hydrology {

namespace {

// ===== Shape of the net (own choice, tuned on maps of whole domains) =====
constexpr float CLOSED_FROM = 7.0f;   // a hollow deeper than this keeps its water: a lake with no way out
constexpr float LAKE_FROM = 2.2f;     // an open hollow from this depth is a lake, a shallower one is cut through
constexpr int LAKE_CELLS = 10;        // ... and from this size
constexpr float LAKE_FEED = 170.0f;   // discharge that keeps a lake from drying out
// A closed lake is as large as evaporation can drink: area = inflow * (rain / evaporation).
constexpr float EVAPORATION = 0.045f;
constexpr float OROGRAPHIC = 0.14f;   // more rain per metre above the hills
constexpr float CLOSED_DEEP = 7.5f;
constexpr float CASCADE = 0.16f;      // slope from which the drop is gathered into steps
constexpr float POOL_SLOPE = 0.03f;   // slope of the water between two steps
constexpr float SHOULDER = 2.5f;      // flat strip beside the water, m
constexpr float SOFT = 3.0f;          // beds closer than this blend, m
constexpr float SHORE_FAR = 24.0f;    // the lake reshapes the land up to here, m
constexpr float ARRIVAL_IN = 85.0f, ARRIVAL_OUT = 160.0f; // no water around the Arca gate

inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float smooth(float t) { t = clamp01(t); return t * t * (3.0f - 2.0f * t); }
inline uint32_t mix(uint32_t h) {
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    return h ^ (h >> 15);
}
inline float unit(uint32_t h) { return (float)(mix(h) >> 8) * (1.0f / 16777216.0f); }

// How far along its drop a waterfall is at t of its segment. The run is at least 4 m: a steeper
// wall would fall between the metre samples of the ground (WALL-RAMP).
inline float drop_at(float t, float len) {
    return clamp01((t - LIP) / std::min(1.0f - LIP, 4.2f / len));
}

// Distance from (x, z) to a segment and what the river is like at the nearest point.
struct Near {
    float d, t, side;
    float level, half, depth, reach, rough;
};
inline Near near_segment(const Domain &d, const Segment &s, float x, float z) {
    const Node &a = d.nodes[s.a], &b = d.nodes[s.b];
    const float ex = b.x - a.x, ez = b.z - a.z;
    const float len2 = std::max(1e-3f, ex * ex + ez * ez);
    Near n;
    n.t = clamp01(((x - a.x) * ex + (z - a.z) * ez) / len2);
    const float px = x - (a.x + ex * n.t), pz = z - (a.z + ez * n.t);
    n.d = std::sqrt(px * px + pz * pz);
    n.side = ex * pz - ez * px; // which bank
    n.level = lerp(a.level, b.level, s.fall ? drop_at(n.t, std::sqrt(len2)) : n.t);
    n.half = lerp(a.half, b.half, n.t);
    n.depth = lerp(a.depth, b.depth, n.t);
    n.reach = lerp(a.reach, b.reach, n.t);
    n.rough = lerp(a.rough, b.rough, n.t);
    return n;
}

const Look LOOKS[vivid_landform::KIND_COUNT] = {
    //  r      g      b    clarity warmth
    { 0.035f, 0.135f, 0.125f, 0.75f, 0 },  // meadow
    { 0.040f, 0.150f, 0.120f, 0.75f, 0 },  // terrace
    { 0.050f, 0.145f, 0.130f, 0.70f, 0 },  // plateau
    { 0.090f, 0.150f, 0.095f, 0.50f, 0 },  // canyon: silt
    { 0.060f, 0.105f, 0.045f, 0.35f, 0 },  // basin: marsh
    { 0.260f, 0.150f, 0.075f, 0.18f, 0 },  // badlands: mud
    { 0.015f, 0.200f, 0.210f, 0.80f, 38 }, // basalt: hot springs
    { 0.140f, 0.360f, 0.400f, 0.40f, 0 },  // glacier: rock flour
    { 0.030f, 0.190f, 0.330f, 1.00f, 0 },  // facets: clear as glass
};

} // namespace

float river_width(float p_discharge) { return std::min(24.0f, 4.0f * std::sqrt(p_discharge / RIVER_FROM)); }
float river_depth(float p_discharge) { return std::min(3.4f, 1.0f * std::pow(p_discharge / RIVER_FROM, 0.4f)); }
float river_speed(float p_depth, float p_slope) {
    constexpr float ROUGHNESS = 0.045f; // Manning's n of a stony natural bed
    const float v = std::pow(std::max(0.1f, p_depth), 2.0f / 3.0f) * std::sqrt(std::max(0.0f, p_slope)) / ROUGHNESS;
    return std::min(5.0f, std::max(0.35f, v));
}

// ===== Working a domain out =====

void Map::_build(Domain &d) const {
    const auto started = std::chrono::steady_clock::now();
    constexpr int N = NODES * NODES;
    const uint32_t seed = (uint32_t)params.seed ^ mix((uint32_t)d.ix * 0x85EBCA77u ^ (uint32_t)d.iz * 0xC2B2AE3Du);
    auto at = [](int i, int j) { return j * NODES + i; };
    static const int DX[8] = { 1, -1, 0, 0, 1, 1, -1, -1 }, DZ[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
    auto run = [](int k) { return k < 4 ? CELL : CELL * 1.41421f; };

    // --- the land, and the height the water sees: walls along the border and around the gate ---
    std::vector<float> raw(N), route(N), rain(N, 0.0f);
    std::vector<uint8_t> inner(N, 0);
    for (int j = 0; j < NODES; j++) {
        for (int i = 0; i < NODES; i++) {
            const float x = d.x0 + i * CELL, z = d.z0 + j * CELL;
            const int c = at(i, j);
            raw[c] = land(x, z);
            const int edge = std::min(std::min(i, j), std::min(GRID - i, GRID - j));
            inner[c] = edge >= BAND;
            // A wavy wall: water gathered along a straight one would draw the border on the map.
            const float wave = 5.0f + 5.0f * vivid_landform::noise2(x / 130.0f, z / 130.0f, 31u);
            route[c] = raw[c] + 16.0f * (1.0f - smooth(((float)(edge - BAND) - wave) / 7.0f)) +
                       45.0f * (1.0f - smooth((std::sqrt(x * x + z * z) - ARRIVAL_IN) / (ARRIVAL_OUT - ARRIVAL_IN)));
        }
    }
    // Rain follows the climate; that is a slow field, one look per 64 m is enough. High ground
    // catches several times more (orographic rain), so rivers start in the mountains.
    for (int j = BAND; j <= GRID - BAND; j++) {
        for (int i = BAND; i <= GRID - BAND; i++) {
            const int gi = std::min(GRID, (i / 8) * 8 + 4), gj = std::min(GRID, (j / 8) * 8 + 4);
            const int g = at(gi, gj);
            if (rain[g] == 0.0f || !inner[g])
                rain[g] = 0.25f + 1.5f * vivid_landform::climate_at(params, d.x0 + gi * CELL, d.z0 + gj * CELL, raw[g]).humidity;
            rain[at(i, j)] = rain[g]; // the high ground is added below, or g would lose its own value
        }
    }

    for (int c = 0; c < N; c++) rain[c] *= params.water * (1.0f + std::max(0.0f, raw[c] - 12.0f) * OROGRAPHIC);

    // --- priority-flood (Barnes, Lehman, Mulla 2014) from the sinks: a way down for every cell ---
    struct Item {
        float fill, own;
        int cell, turn; // `turn` makes the order total: the same net on every machine
        bool operator<(const Item &o) const {
            if (fill != o.fill) return fill > o.fill;
            if (own != o.own) return own > o.own;
            return turn > o.turn;
        }
    };
    std::vector<int> sinks, parent(N), order, basin(N);
    std::vector<uint8_t> step(N, 0);
    std::vector<float> fill(N);
    {
        int low = -1;
        for (int c = 0; c < N; c++) if (inner[c] && (low < 0 || route[c] < route[low])) low = c;
        sinks.push_back(low);
    }
    struct Hollow { int from, count; float deep; int bottom; };
    std::vector<Hollow> hollows;
    std::vector<int> hollow_cells;
    std::vector<int> hollow_of(N);
    for (int pass = 0; pass < 5; pass++) {
        std::priority_queue<Item> open;
        order.clear();
        std::fill(parent.begin(), parent.end(), -2);
        int turn = 0;
        for (size_t s = 0; s < sinks.size(); s++) {
            const int c = sinks[s];
            parent[c] = -1; basin[c] = (int)s; fill[c] = route[c];
            open.push({ fill[c], route[c], c, turn++ });
        }
        while (!open.empty()) {
            const int c = open.top().cell;
            open.pop();
            order.push_back(c);
            const int i = c % NODES, j = c / NODES;
            for (int k = 0; k < 8; k++) {
                const int n = at(i + DX[k], j + DZ[k]);
                if (!inner[n] || parent[n] != -2) continue;
                parent[n] = c; basin[n] = basin[c]; step[n] = (uint8_t)k;
                fill[n] = std::max(route[n], fill[c]);
                open.push({ fill[n], route[n], n, turn++ });
            }
        }
        // Hollows: connected cells flooded to one level.
        hollows.clear(); hollow_cells.clear();
        std::fill(hollow_of.begin(), hollow_of.end(), -1);
        for (const int c0 : order) {
            if (hollow_of[c0] >= 0 || fill[c0] <= route[c0]) continue;
            Hollow h{ (int)hollow_cells.size(), 0, 0.0f, c0 };
            const int id = (int)hollows.size();
            hollow_of[c0] = id;
            hollow_cells.push_back(c0);
            for (size_t q = (size_t)h.from; q < hollow_cells.size(); q++) {
                const int c = hollow_cells[q];
                if (fill[c] - route[c] > h.deep) { h.deep = fill[c] - route[c]; h.bottom = c; }
                for (int k = 0; k < 8; k++) {
                    const int n = c + DZ[k] * NODES + DX[k];
                    if (!inner[n] || hollow_of[n] >= 0 || fill[n] != fill[c] || fill[n] <= route[n]) continue;
                    hollow_of[n] = id;
                    hollow_cells.push_back(n);
                }
            }
            h.count = (int)hollow_cells.size() - h.from;
            hollows.push_back(h);
        }
        const size_t before = sinks.size();
        if (pass < 4) for (const Hollow &h : hollows) if (h.deep > CLOSED_FROM) sinks.push_back(h.bottom);
        if (sinks.size() == before) break;
    }

    // --- discharge: the rain added up along the ways down ---
    std::vector<float> flow(N, 0.0f);
    for (const int c : order) { flow[c] = rain[c]; d.rain += rain[c]; }
    for (size_t q = order.size(); q-- > 0;) if (parent[order[q]] >= 0) flow[parent[order[q]]] += flow[order[q]];
    for (const int s : sinks) d.drained += flow[s];

    // --- lakes ---
    std::vector<uint8_t> lake(N, 0);
    auto apart = [&](const std::vector<int> &cells) { // room for the shores of two lakes
        for (const int c : cells) {
            const int i = c % NODES, j = c / NODES;
            for (int b = -5; b <= 5; b++) for (int a = -5; a <= 5; a++) {
                const int u = i + a, v = j + b;
                if (u >= 0 && v >= 0 && u < NODES && v < NODES && lake[at(u, v)]) return false;
            }
        }
        return true;
    };
    auto add_lake = [&](const std::vector<int> &cells, float level, int bottom, bool terminal) {
        if (d.lakes.size() >= 250 || !apart(cells)) return;
        Lake l;
        l.level = level; l.cells = (int)cells.size(); l.terminal = terminal;
        l.x = d.x0 + (bottom % NODES) * CELL; l.z = d.z0 + (bottom / NODES) * CELL;
        d.lakes.push_back(l);
        for (const int c : cells) lake[c] = (uint8_t)d.lakes.size();
    };
    std::vector<uint8_t> seen(N, 0);
    for (size_t s = 0; s < sinks.size(); s++) {
        const int sink = sinks[s];
        if (flow[sink] < LAKE_FEED) continue; // a dry hollow
        const size_t want = (size_t)std::max(14.0f, flow[sink] * EVAPORATION);
        std::priority_queue<Item> open;
        std::vector<int> cells, touched;
        open.push({ route[sink], route[sink], sink, 0 });
        seen[sink] = 1; touched.push_back(sink);
        float level = route[sink];
        int turn = 1;
        while (!open.empty()) {
            const Item it = open.top();
            // The level stays under the next cell to be drowned, so the shore is a real one.
            level = std::max(level, std::min(it.own, route[sink] + CLOSED_DEEP) - 0.05f);
            if (cells.size() >= want || it.own - route[sink] > CLOSED_DEEP || basin[it.cell] != (int)s) break;
            open.pop();
            cells.push_back(it.cell);
            const int i = it.cell % NODES, j = it.cell / NODES;
            for (int k = 0; k < 8; k++) {
                const int n = at(i + DX[k], j + DZ[k]);
                if (!inner[n] || seen[n]) continue;
                seen[n] = 1; touched.push_back(n);
                open.push({ route[n], route[n], n, turn++ });
            }
        }
        for (const int c : touched) seen[c] = 0;
        // Later cells may lie lower than earlier ones; what counts is the last level.
        add_lake(cells, level, sink, true);
    }
    for (const Hollow &h : hollows) {
        if (h.deep < LAKE_FROM || h.count < LAKE_CELLS) continue;
        float feed = 0.0f;
        for (int q = 0; q < h.count; q++) feed = std::max(feed, flow[hollow_cells[h.from + q]]);
        if (feed < LAKE_FEED) continue;
        // The way out has been washed deeper: the lake stands lower than its rim, in a cut.
        const float level = fill[h.bottom] - std::min(0.3f * h.deep, 2.2f);
        std::vector<int> cells{ h.bottom };
        seen[h.bottom] = 1;
        for (size_t q = 0; q < cells.size(); q++) {
            for (int k = 0; k < 8; k++) {
                const int n = cells[q] + DZ[k] * NODES + DX[k];
                if (seen[n] || hollow_of[n] != hollow_of[h.bottom] || route[n] >= level) continue;
                seen[n] = 1;
                cells.push_back(n);
            }
        }
        for (const int c : cells) seen[c] = 0;
        if ((int)cells.size() >= LAKE_CELLS) add_lake(cells, level, h.bottom, false);
    }

    // --- levels: never up on the way down, the steep parts gathered into falls ---
    auto river = [&](int c) { return flow[c] >= RIVER_FROM && !lake[c]; };
    std::vector<float> level(N, 0.0f), cap(N, 1e9f);
    std::vector<int> heir(N, -1); // the largest river running into a cell
    std::vector<uint8_t> falls(N, 0);
    for (size_t q = order.size(); q-- > 0;) { // springs first
        const int c = order[q], p = parent[c];
        if (lake[c]) cap[c] = d.lakes[lake[c] - 1].level;
        else if (river(c)) cap[c] = std::min(cap[c], raw[c] + std::max(0.0f, fill[c] - route[c] - LAKE_FROM) - BANK - 0.15f);
        else continue;
        if (p < 0) continue;
        if (!lake[p]) cap[p] = std::min(cap[p], cap[c]);
        if (river(c) && (heir[p] < 0 || flow[c] > flow[heir[p]])) heir[p] = c;
    }
    for (const int c : order) { // mouths first
        const int p = parent[c];
        if (lake[c]) {
            Lake &l = d.lakes[lake[c] - 1];
            if (p >= 0 && !lake[p] && river(p)) l.level = std::max(l.level, level[p]);
            level[c] = l.level;
            continue;
        }
        if (!river(c)) continue;
        if (p < 0) { level[c] = cap[c]; continue; }
        const float base = level[p], ds = run(step[c]);
        const float drop = cap[c] - base;
        if (drop <= CASCADE * ds) { level[c] = std::max(cap[c], base); continue; }
        const int up = heir[c];
        const float high = 3.5f + 7.0f * unit(seed ^ (uint32_t)(((c % NODES) / 7) * 977 + ((c / NODES) / 7) * 131));
        const bool top = up < 0 || cap[up] - cap[c] < CASCADE * run(step[up]);
        if (top || drop >= high) {
            level[c] = cap[c];
            falls[c] = drop >= FALL_DROP;
        } else {
            level[c] = base + POOL_SLOPE * ds;
        }
    }

    // --- nodes and chains ---
    std::vector<int> node_of(N, -1);
    auto node = [&](int c) {
        if (node_of[c] >= 0) return node_of[c];
        Node n;
        n.x = d.x0 + (c % NODES) * CELL; n.z = d.z0 + (c / NODES) * CELL;
        n.level = level[c];
        n.half = 0.5f * river_width(flow[c]);
        n.depth = river_depth(flow[c]);
        n.reach = raw[c] - level[c]; // the cut for now
        node_of[c] = (int)d.nodes.size();
        d.nodes.push_back(n);
        return node_of[c];
    };
    // A chain starts at a spring, and where a river leaves a lake; it ends in a lake or in the
    // river it joins. One of a few steps from a spring is a notch in the bank, not a river.
    struct Course { std::vector<int> cells; bool spring; bool gone; };
    std::vector<Course> courses;
    for (size_t q = order.size(); q-- > 0;) {
        const int c = order[q];
        if (!river(c) || parent[c] < 0 || heir[c] >= 0) continue;
        Course w{ {}, true, false };
        for (int k = 0; k < 8 && w.spring; k++) { // out of the lake, if one drains here
            const int n = c + DZ[k] * NODES + DX[k];
            if (lake[n] && parent[n] == c && flow[n] >= RIVER_FROM * 0.5f) { w.cells.push_back(n); w.spring = false; }
        }
        w.cells.push_back(c);
        for (int a = c; parent[a] >= 0;) {
            const int b = parent[a];
            w.cells.push_back(b);
            if (lake[b] || heir[b] != a) break;
            a = b;
        }
        courses.push_back(std::move(w));
    }
    for (bool again = true; again;) {
        again = false;
        std::vector<uint8_t> joined(N, 0);
        for (const Course &w : courses) if (!w.gone) joined[w.cells.back()] = 1;
        for (Course &w : courses) {
            if (w.gone || !w.spring || w.cells.size() > 5) continue;
            bool used = false;
            for (size_t i = 0; i + 1 < w.cells.size(); i++) used |= joined[w.cells[i]] != 0;
            if (!used) w.gone = again = true;
        }
    }
    for (const Course &w : courses) {
        if (w.gone) continue;
        for (size_t i = 0; i + 1 < w.cells.size(); i++) {
            const int a = node(w.cells[i]), b = node(w.cells[i + 1]);
            d.segments.push_back({ a, b, (int)d.chain_end.size(), (bool)falls[w.cells[i]] });
            const float young = w.spring ? std::min(1.0f, 0.3f + 0.18f * (float)i) : 1.0f; // a spring is a trickle
            d.nodes[a].half *= young;
            d.nodes[a].depth *= young;
        }
        d.chain_end.push_back((int)d.segments.size());
    }

    // --- the course: rounded, with meanders where the ground is flat ---
    const int count = (int)d.nodes.size();
    std::vector<int> down(count, -1), up(count, -1);
    std::vector<uint8_t> pinned(count, 0);
    {
        int from = 0;
        for (const int end : d.chain_end) {
            for (int s = from; s < end; s++) {
                down[d.segments[s].a] = d.segments[s].b;
                if (s + 1 < end || up[d.segments[s].b] < 0) up[d.segments[s].b] = d.segments[s].a;
            }
            from = end;
        }
        for (int c = 0; c < N; c++) if (node_of[c] >= 0 && lake[c]) pinned[node_of[c]] = 1;
    }
    auto relax = [&](int times) {
        std::vector<std::pair<float, float>> next(count);
        for (int it = 0; it < times; it++) {
            for (int n = 0; n < count; n++) {
                const Node &o = d.nodes[n];
                next[n] = { o.x, o.z };
                if (pinned[n] || down[n] < 0 || up[n] < 0) continue;
                const Node &a = d.nodes[up[n]], &b = d.nodes[down[n]];
                next[n] = { 0.5f * o.x + 0.25f * (a.x + b.x), 0.5f * o.z + 0.25f * (a.z + b.z) };
            }
            for (int n = 0; n < count; n++) { d.nodes[n].x = next[n].first; d.nodes[n].z = next[n].second; }
        }
    };
    relax(4);
    {
        int from = 0;
        for (size_t chain = 0; chain < d.chain_end.size(); chain++) {
            const int end = d.chain_end[chain];
            const float phase = 6.2832f * unit(seed + (uint32_t)chain * 71u);
            float s = 0.0f, turn = phase;
            std::vector<std::pair<float, float>> shift;
            for (int q = from + 1; q < end; q++) {
                const Node &a = d.nodes[d.segments[std::max(from, q - 3)].a], &b = d.nodes[d.segments[std::min(end - 1, q + 2)].b];
                const Node &n = d.nodes[d.segments[q].a];
                const float ex = b.x - a.x, ez = b.z - a.z, len = std::max(1.0f, std::sqrt(ex * ex + ez * ez));
                const float slope = (a.level - b.level) / len;
                // Leopold and Wolman 1960: a meander is ~11 widths long. 1.3 widths to each side.
                turn += 6.2832f * CELL / (22.0f * n.half);
                s = std::min((float)(q - from), (float)(end - q)) / 5.0f;
                const float swing = 2.6f * n.half * (1.0f - smooth(slope / 0.035f)) * smooth(s) * std::sin(turn);
                shift.push_back({ -ez / len * swing, ex / len * swing });
            }
            for (int q = from + 1; q < end; q++) {
                Node &n = d.nodes[d.segments[q].a];
                if (pinned[d.segments[q].a]) continue;
                n.x += shift[q - from - 1].first; n.z += shift[q - from - 1].second;
            }
            from = end;
        }
    }
    relax(2);

    // A river that joins another keeps its own width to the end: the mouth is a node of its own.
    for (size_t chain = 0; chain < d.chain_end.size(); chain++) {
        Segment &last = d.segments[(size_t)d.chain_end[chain] - 1];
        if (pinned[last.b] || last.b == last.a) continue;
        Node mouth = d.nodes[last.b];
        const Node &before = d.nodes[last.a];
        if (before.half >= mouth.half) continue;
        mouth.half = std::min(mouth.half, before.half * 1.2f);
        mouth.depth = std::min(mouth.depth, before.depth * 1.2f);
        down.push_back(down[last.b]); up.push_back(last.a); pinned.push_back(0);
        last.b = (int)d.nodes.size();
        d.nodes.push_back(mouth);
    }
    const int all_nodes = (int)d.nodes.size();

    // --- what each node is like ---
    for (Node &n : d.nodes) {
        const float margin = 40.0f;
        n.x = std::min(d.x0 + SIZE - margin, std::max(d.x0 + margin, n.x));
        n.z = std::min(d.z0 + SIZE - margin, std::max(d.z0 + margin, n.z));
    }
    for (int n = 0; n < all_nodes; n++) {
        Node &o = d.nodes[n];
        const Node &a = d.nodes[up[n] >= 0 ? up[n] : n], &b = d.nodes[down[n] >= 0 ? down[n] : n];
        const float len = std::max(1.0f, std::sqrt((b.x - a.x) * (b.x - a.x) + (b.z - a.z) * (b.z - a.z)));
        const float slope = std::max(0.0f, (a.level - b.level) / len);
        const float cut = std::max(0.0f, o.reach);
        // Low banks run out softly, a gorge has walls (no steeper than the samples can carry).
        o.reach = cut < 3.0f ? 9.0f + 4.0f * cut : std::max(6.0f, 21.0f - 2.5f * (cut - 3.0f)) + 0.7f * (cut - 3.0f);
        const float border = std::min(std::min(o.x - d.x0, d.x0 + SIZE - o.x), std::min(o.z - d.z0, d.z0 + SIZE - o.z));
        o.reach = std::max(4.0f, std::min(o.reach, border - o.half - SHOULDER - SOFT - 1.0f));
        o.rough = smooth((slope - 0.03f) / 0.16f);
        o.speed = river_speed(o.depth, std::min(slope, 0.1f));
        const vivid_landform::Regions g = vivid_landform::regions_at(params, o.x, o.z);
        const vivid_landform::Climate c = vivid_landform::climate_at(params, o.x, o.z, o.level);
        o.look = { 0, 0, 0, 0, c.temperature };
        for (int k = 0; k < vivid_landform::KIND_COUNT; k++) {
            o.look.r += g.w[k] * LOOKS[k].r; o.look.g += g.w[k] * LOOKS[k].g; o.look.b += g.w[k] * LOOKS[k].b;
            o.look.clarity += g.w[k] * LOOKS[k].clarity;
        }
        o.frozen = c.temperature < -4.0f; // running water freezes later than a lake
    }
    for (const Segment &s : d.segments) {
        if (!s.fall) continue;
        Node &a = d.nodes[s.a], &b = d.nodes[s.b];
        a.half *= 0.85f;            // a lip is narrow and shallow,
        a.depth *= 0.6f;
        b.half = std::min(14.0f, b.half * 1.35f); // the fall digs a pool under itself
        b.depth = std::min(4.5f, b.depth + 0.15f * (a.level - b.level));
        b.rough = std::max(b.rough, 0.6f);
        d.note_fall(s);
    }
    for (Lake &l : d.lakes) {
        const vivid_landform::Regions g = vivid_landform::regions_at(params, l.x, l.z);
        const vivid_landform::Climate c = vivid_landform::climate_at(params, l.x, l.z, l.level);
        l.look = { 0, 0, 0, 0, c.temperature };
        for (int k = 0; k < vivid_landform::KIND_COUNT; k++) {
            l.look.r += g.w[k] * LOOKS[k].r; l.look.g += g.w[k] * LOOKS[k].g; l.look.b += g.w[k] * LOOKS[k].b;
            l.look.clarity += g.w[k] * LOOKS[k].clarity;
            l.look.warmth += g.w[k] * LOOKS[k].warmth;
        }
        l.frozen = c.temperature < -2.0f;
    }
    for (int c = 0; c < N; c++) if (node_of[c] >= 0 && lake[c] && d.lakes[lake[c] - 1].frozen) d.nodes[node_of[c]].frozen = true;
    // Ice carries: a frozen river has no depth.
    for (Node &n : d.nodes) if (n.frozen) n.depth = -0.04f;

    // --- metres to the shore, spread over a ring outside ---
    d.lake = lake;
    d.shore.assign(N, -2.0f * SHORE_FAR);
    {
        std::vector<int> ring;
        for (int c = 0; c < N; c++) if (lake[c]) ring.push_back(c);
        std::vector<int> all = ring;
        for (int it = 0; it < 5; it++) {
            std::vector<int> next;
            for (const int c : ring) for (int k = 0; k < 8; k++) {
                const int i = c % NODES + DX[k], j = c / NODES + DZ[k];
                if (i < 0 || j < 0 || i >= NODES || j >= NODES || d.lake[at(i, j)]) continue;
                d.lake[at(i, j)] = d.lake[c];
                next.push_back(at(i, j)); all.push_back(at(i, j));
            }
            ring.swap(next);
        }
        // Chamfer distance to the other side of the shoreline, then rounded.
        std::vector<float> dist(N, 1e6f);
        for (const int c : all) {
            for (int k = 0; k < 8; k++) {
                const int i = c % NODES + DX[k], j = c / NODES + DZ[k];
                if (i < 0 || j < 0 || i >= NODES || j >= NODES) continue;
                if ((lake[at(i, j)] != 0) != (lake[c] != 0)) dist[c] = std::min(dist[c], 0.5f * run(k));
            }
        }
        for (int it = 0; it < 12; it++) {
            bool changed = false;
            for (const int c : all) for (int k = 0; k < 8; k++) {
                const int i = c % NODES + DX[k], j = c / NODES + DZ[k];
                if (i < 0 || j < 0 || i >= NODES || j >= NODES) continue;
                const int n = at(i, j);
                if ((lake[n] != 0) == (lake[c] != 0) && dist[n] + run(k) < dist[c]) { dist[c] = dist[n] + run(k); changed = true; }
            }
            if (!changed) break;
        }
        for (const int c : all) d.shore[c] = std::max(-2.0f * SHORE_FAR, std::min(90.0f, lake[c] ? dist[c] : -dist[c]));
        std::vector<float> old;
        for (int it = 0; it < 2; it++) {
            old = d.shore;
            for (const int c : all) {
                const int i = c % NODES, j = c / NODES;
                if (i < 1 || j < 1 || i >= GRID || j >= GRID) continue;
                float sum = 4.0f * old[c];
                for (int k = 0; k < 8; k++) sum += old[c + DZ[k] * NODES + DX[k]] * (k < 4 ? 2.0f : 1.0f);
                if (old[c] > -2.0f * SHORE_FAR) d.shore[c] = sum / 16.0f + (it == 1 ? 2.5f : 0.0f); // rounding eats small lakes
            }
        }
    }

    d.sort_into_bins();
    d.build_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
}

// ===== Asking =====

namespace {

// Lake near a point: its index (or -1) and the metres to the shore. The 8 m contour is broken up
// by a small noise, or every bay would be an octagon.
int lake_at(const Domain &d, float x, float z, float &r_shore) {
    const float gx = (x - d.x0) / CELL, gz = (z - d.z0) / CELL;
    const int i = std::min(GRID - 1, std::max(0, (int)gx)), j = std::min(GRID - 1, std::max(0, (int)gz));
    const int c = j * NODES + i;
    const uint8_t id = std::max(std::max(d.lake[c], d.lake[c + 1]), std::max(d.lake[c + NODES], d.lake[c + NODES + 1]));
    if (!id) return -1;
    const float u = gx - i, v = gz - j;
    r_shore = lerp(lerp(d.shore[c], d.shore[c + 1], u), lerp(d.shore[c + NODES], d.shore[c + NODES + 1], u), v);
    if (r_shore > -SHORE_FAR - 4.0f)
        r_shore += 2.6f * vivid_landform::noise2(x / 21.0f, z / 21.0f, 77u) + 0.9f * vivid_landform::noise2(x / 6.0f, z / 6.0f, 78u);
    return id - 1;
}

} // namespace

void Domain::sort_into_bins() {
    std::vector<std::vector<uint16_t>> bins((size_t)BINS * BINS);
    for (size_t s = 0; s < segments.size() && s < 65535; s++) {
        const Node &a = nodes[segments[s].a], &b = nodes[segments[s].b];
        // + 9: the far shell widens the channels by up to this much.
        const float far = std::max(a.half + a.reach, b.half + b.reach) + SHOULDER + SOFT + 9.0f;
        const int i0 = std::max(0, (int)std::floor((std::min(a.x, b.x) - far - x0) / BIN));
        const int i1 = std::min(BINS - 1, (int)std::floor((std::max(a.x, b.x) + far - x0) / BIN));
        const int j0 = std::max(0, (int)std::floor((std::min(a.z, b.z) - far - z0) / BIN));
        const int j1 = std::min(BINS - 1, (int)std::floor((std::max(a.z, b.z) + far - z0) / BIN));
        for (int j = j0; j <= j1; j++) for (int i = i0; i <= i1; i++) {
            const float cx = x0 + (i + 0.5f) * BIN, cz = z0 + (j + 0.5f) * BIN;
            if (near_segment(*this, segments[s], cx, cz).d < far + BIN * 0.7072f) bins[(size_t)j * BINS + i].push_back((uint16_t)s);
        }
    }
    bin_items.clear();
    bin_from.assign((size_t)BINS * BINS + 1, 0);
    for (size_t b = 0; b < bins.size(); b++) {
        bin_from[b + 1] = bin_from[b] + (uint32_t)bins[b].size();
        bin_items.insert(bin_items.end(), bins[b].begin(), bins[b].end());
    }
}

void Domain::note_fall(const Segment &p_segment) {
    const Node &a = nodes[p_segment.a], &b = nodes[p_segment.b];
    if (a.frozen && b.frozen) return;
    const float ex = b.x - a.x, ez = b.z - a.z, len = std::max(1.0f, std::sqrt(ex * ex + ez * ez));
    const float foot = std::min(1.0f, LIP + 4.2f / len);
    falls.push_back({ a.x + ex * foot, a.z + ez * foot, a.level, b.level, ex / len, ez / len, a.half });
}

namespace {
constexpr float NOTICED = 0.3f; // a cut shallower than this changes nothing
constexpr float POND = 48.0f;   // metres to each side a river spreads over a pit dug across it
constexpr float FILM = 0.12f;   // water over ground that has no channel any more
constexpr int BIG_PIT = 4;      // cells: a lake fills a smaller pit beside it and stays

// The level a lake runs down to: the lowest pass from its deepest place to ground that leads away.
float breach_of(const Domain &d, int p_lake, const std::function<float(float, float)> &p_ground, const std::function<float(float, float)> &p_cut) {
    const Lake &l = d.lakes[(size_t)p_lake];
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    std::vector<uint8_t> seen((size_t)NODES * NODES, 0);
    auto push = [&](int i, int j) {
        if (i < 0 || j < 0 || i >= NODES || j >= NODES || seen[(size_t)j * NODES + i]) return;
        seen[(size_t)j * NODES + i] = 1;
        const float x = d.x0 + i * CELL, z = d.z0 + j * CELL;
        float h = p_ground(x, z); // a trench may run between the nodes
        for (const auto &[ox, oz] : { std::pair<float, float>{ 4.0f, 0.0f }, { 0.0f, 4.0f }, { 4.0f, 4.0f } })
            if (p_cut(x + ox, z + oz) > NOTICED) h = std::min(h, p_ground(x + ox, z + oz));
        open.push({ h, j * NODES + i });
    };
    push((int)std::lround((l.x - d.x0) / CELL), (int)std::lround((l.z - d.z0) / CELL));
    float pass = -1e9f;
    int pit = 0;
    while (!open.empty()) {
        const auto [h, c] = open.top();
        open.pop();
        pass = std::max(pass, h);
        if (pass >= l.level - 0.05f) break; // held all round
        const int i = c % NODES, j = c / NODES;
        if ((d.lake[(size_t)c] != p_lake + 1 || d.shore[(size_t)c] < 0.0f) && h < pass - 0.05f)
            if (p_cut(d.x0 + i * CELL, d.z0 + j * CELL) <= NOTICED || ++pit >= BIG_PIT) return pass;
        for (int oj = -1; oj <= 1; oj++)
            for (int oi = -1; oi <= 1; oi++) push(i + oi, j + oj);
    }
    return l.level;
}
} // namespace

std::shared_ptr<Domain> Domain::settled(const std::function<float(float, float)> &p_ground, const std::function<float(float, float)> &p_cut) const {
    auto now = std::make_shared<Domain>(*this);
    bool changed = false;

    std::vector<uint8_t> asked(lakes.size(), 0); // is anything dug at its shore at all?
    for (int j = 0; j < NODES; j++)
        for (int i = 0; i < NODES; i++) {
            const size_t c = (size_t)j * NODES + i;
            if (lake[c] == 0 || asked[lake[c] - 1u] || shore[c] > 8.0f) continue;
            for (const float o : { 0.0f, 4.0f }) asked[lake[c] - 1u] |= p_cut(x0 + i * CELL + o, z0 + j * CELL + o) > NOTICED;
        }
    for (size_t k = 0; k < lakes.size(); k++) {
        if (!asked[k] || lakes[k].frozen) continue;
        now->lakes[k].level = breach_of(*this, (int)k, p_ground, p_cut);
        changed |= now->lakes[k].level < lakes[k].level - 0.05f;
    }
    // How far the lake a node lies in went down; -1 outside of lakes.
    auto lake_drop = [&](const Node &n) {
        float in = -1e6f;
        const int k = lake_at(*this, n.x, n.z, in);
        return k >= 0 && in > 0.0f ? lakes[(size_t)k].level - now->lakes[(size_t)k].level : -1.0f;
    };

    for (int pass = 0; pass < 2; pass++) { // twice: a river may run into one that is worked out after it
        int from = 0;
        for (const int end : chain_end) {
            std::vector<int> way = { segments[(size_t)from].a };
            for (int q = from; q < end; q++) way.push_back(segments[(size_t)q].b);
            from = end;
            const int count = (int)way.size();
            std::vector<float> level((size_t)count);
            for (int i = 0; i < count; i++) {
                const Node &n = nodes[(size_t)way[(size_t)i]], &o = nodes[(size_t)way[(size_t)(i ? i - 1 : 1)]];
                const float centre = std::max(p_cut(n.x, n.z), i ? p_cut(0.5f * (n.x + o.x), 0.5f * (n.z + o.z)) : 0.0f);
                float &h = level[(size_t)i];
                h = n.level;
                if (centre > NOTICED) h -= centre;
                const float ex = n.x - o.x, ez = n.z - o.z, side = (n.half + 2.0f) / std::max(0.1f, std::sqrt(ex * ex + ez * ez));
                for (const float k : { -side, side }) // no water stands higher than its banks
                    if (p_cut(n.x - ez * k, n.z + ex * k) > NOTICED)
                        h = std::min(h, FILM + std::max(p_ground(n.x - ez * k, n.z + ex * k), p_ground(n.x, n.z)));
                const float drop = lake_drop(n);
                if (drop > 0.0f) h = std::min(h, n.level - drop);
            }
            const Node &mouth = nodes[(size_t)way.back()];
            if (lake_drop(mouth) < 0.0f) { // into another river: it went down as far as that one did
                float nearest = mouth.half + 14.0f, drop = 0.0f;
                for (size_t k = 0; k < nodes.size(); k++) {
                    const float far = std::hypot(nodes[k].x - mouth.x, nodes[k].z - mouth.z);
                    if (far >= nearest || std::find(way.begin(), way.end(), (int)k) != way.end()) continue;
                    nearest = far;
                    drop = nodes[k].level - now->nodes[k].level;
                }
                level.back() = std::min(level.back(), mouth.level - drop);
            }
            for (int i = count - 2; i >= 0; i--) // a pit fills until it runs over downstream
                level[(size_t)i] = std::min(nodes[(size_t)way[(size_t)i]].level, std::max(level[(size_t)i], level[(size_t)i + 1]));
            bool dry = false;
            for (int i = 0; i < count; i++) {
                Node &n = now->nodes[(size_t)way[(size_t)i]];
                changed |= level[(size_t)i] < n.level - 0.05f;
                n.level = level[(size_t)i];
                const float drop = lake_drop(n);
                if (drop >= 0.0f) dry = i + 1 < count && drop > nodes[(size_t)way[(size_t)i + 1]].depth; // the lake no longer reaches its outlet
                else if (dry) n.frozen = changed = true;
                // A pit wider than the river is a pond up to its walls; over a plain it stays a ribbon.
                if (pass == 0 || n.frozen || p_cut(n.x, n.z) <= NOTICED || n.level - p_ground(n.x, n.z) < 0.5f) continue;
                const Node &o = nodes[(size_t)way[(size_t)(i ? i - 1 : 1)]];
                const float ex = n.x - o.x, ez = n.z - o.z, len = std::max(0.1f, std::sqrt(ex * ex + ez * ez));
                float wide = n.half;
                for (const float side : { -1.0f, 1.0f })
                    for (float r = n.half; r < POND; r += 2.0f) {
                        const float x = n.x - ez / len * side * r, z = n.z + ex / len * side * r;
                        if (p_cut(x, z) <= NOTICED || p_ground(x, z) > n.level) break;
                        wide = std::max(wide, r + 2.0f);
                    }
                n.speed *= n.half / wide; // the same water through a wider place
                n.half = wide;
            }
        }
    }
    if (!changed) return nullptr;
    now->falls.clear();
    for (Segment &s : now->segments) {
        const float drop = now->nodes[(size_t)s.a].level - now->nodes[(size_t)s.b].level;
        if (std::abs(drop - (nodes[(size_t)s.a].level - nodes[(size_t)s.b].level)) > 0.05f) s.fall = drop >= FALL_DROP;
        if (s.fall) now->note_fall(s);
    }
    now->sort_into_bins();
    return now;
}

float Domain::carve(float x, float z, float p_land, float p_spread) const {
    float h = p_land;
    float shore = -1e6f;
    const int l = lake_at(*this, x, z, shore);
    if (l >= 0 && shore > -SHORE_FAR) {
        const Lake &k = lakes[l];
        if (shore >= 0.0f) {
            // The floor sinks away from the shore, a shelf first; deeper land stays as it is.
            const float floor = k.frozen ? k.level + 0.04f + 0.3f * (1.0f - smooth(shore / 5.0f))
                                         : k.level + BANK - 0.16f * shore - 4.2f * smooth((shore - 5.0f) / 28.0f);
            h = k.frozen ? floor : lerp(floor, std::min(h, floor), smooth(shore / 8.0f));
        } else {
            const float out = -shore;
            const float beach = k.level + BANK + 0.10f * out;
            h = lerp(beach, h, smooth((out - 1.0f) / (SHORE_FAR - 1.0f)));
            // Never lower than the water within the strip: the lake has no hole to run out of.
            const float dam = k.level + BANK - 0.8f * std::max(0.0f, out - DAM);
            h = std::max(h, dam);
        }
    }

    const int bi = (int)((x - x0) / BIN), bj = (int)((z - z0) / BIN);
    if (bi < 0 || bj < 0 || bi >= BINS || bj >= BINS) return h;
    const uint32_t from = bin_from[(size_t)bj * BINS + bi], to = bin_from[(size_t)bj * BINS + bi + 1];
    if (from == to) return h;
    // The beds near the point, weighed by how near their edge is: the nearest one rules, equals mix.
    float sum = 0.0f, weight = 0.0f, best = 1e9f;
    struct Bed { float edge, height; } beds[24];
    int n = 0;
    for (uint32_t q = from; q < to; q++) {
        const Near s = near_segment(*this, segments[bin_items[q]], x, z);
        const float half = s.half + p_spread;
        const float edge = s.d - half;
        if (edge > SHOULDER + s.reach + SOFT || edge > best + SOFT) continue;
        float bed;
        if (edge < 0.0f) {
            const float k = s.d / half;
            bed = s.level - s.depth * (1.0f - k * k * (0.35f + 0.65f * k));
            if (s.rough > 0.05f && s.depth > 0.0f) { // boulders in white water
                const float rock = vivid_landform::noise2(x / 3.4f, z / 3.4f, 91u) - 0.22f;
                if (rock > 0.0f) bed += std::min(1.0f, rock * 3.2f) * s.rough * (s.depth + 0.5f) * (1.0f - k * k);
            }
        } else {
            const float bank = s.level + BANK * std::min(1.0f, edge / 1.5f) + 0.05f * edge;
            bed = lerp(bank, h, smooth((edge - SHOULDER) / s.reach));
        }
        best = std::min(best, edge);
        if (n < 24) beds[n++] = { edge, bed };
    }
    for (int i = 0; i < n; i++) {
        const float w = 1.0f - (beds[i].edge - best) / SOFT;
        if (w <= 0.0f) continue;
        sum += w * w * beds[i].height;
        weight += w * w;
    }
    if (weight <= 0.0f) return h;
    const float cut = sum / weight;
    // In a lake a river only digs: its banks would be dams there.
    return shore > 0.0f ? lerp(cut, std::min(cut, h), smooth(shore / 5.0f)) : cut;
}

Water Domain::water_at(float x, float z) const {
    Water w;
    float shore = -1e6f;
    const int l = lake_at(*this, x, z, shore);
    if (l >= 0 && shore > -DAM && !lakes[l].frozen) {
        w.here = true;
        w.level = lakes[l].level;
        w.look = &lakes[l].look;
    }
    const int bi = (int)((x - x0) / BIN), bj = (int)((z - z0) / BIN);
    if (bi < 0 || bj < 0 || bi >= BINS || bj >= BINS) return w;
    float best = 1.5f; // the water reaches this far under the bank
    for (uint32_t q = bin_from[(size_t)bj * BINS + bi]; q < bin_from[(size_t)bj * BINS + bi + 1]; q++) {
        const Segment &g = segments[bin_items[q]];
        const Node &a = nodes[g.a], &b = nodes[g.b];
        if (a.frozen && b.frozen) continue;
        const Near s = near_segment(*this, g, x, z);
        if (s.d - s.half > best) continue;
        best = s.d - s.half;
        const float ex = b.x - a.x, ez = b.z - a.z, len = std::max(1e-3f, std::sqrt(ex * ex + ez * ez));
        const float k = clamp01(s.d / std::max(0.1f, s.half));
        float v = lerp(a.speed, b.speed, s.t) * (1.0f - 0.75f * k * k); // slower at the banks
        if (shore > 0.0f) v *= 1.0f - smooth(shore / 25.0f);
        w.here = true;
        w.level = std::max(s.level, l >= 0 && shore > 0.0f ? lakes[l].level : -1e6f);
        w.vx = ex / len * v; w.vz = ez / len * v;
        w.rough = s.rough;
        w.fall = g.fall && s.t > LIP;
        w.look = &(s.t < 0.5f ? a : b).look;
    }
    return w;
}

Shore Domain::shore_at(float x, float z) const {
    Shore out;
    float shore = -1e6f;
    const int l = lake_at(*this, x, z, shore);
    if (l >= 0 && shore > -9.0f) {
        const float s = smooth((shore + 5.0f) / 5.0f);
        (lakes[l].frozen ? out.ice : out.sand) = lakes[l].frozen ? smooth((shore + 3.0f) / 3.0f) : s;
    }
    const int bi = (int)((x - x0) / BIN), bj = (int)((z - z0) / BIN);
    if (bi < 0 || bj < 0 || bi >= BINS || bj >= BINS) return out;
    for (uint32_t q = bin_from[(size_t)bj * BINS + bi]; q < bin_from[(size_t)bj * BINS + bi + 1]; q++) {
        const Segment &g = segments[bin_items[q]];
        const Near s = near_segment(*this, g, x, z);
        const float edge = s.d - s.half;
        if (edge > 5.0f) continue;
        const float cold = lerp(nodes[g.a].frozen ? 1.0f : 0.0f, nodes[g.b].frozen ? 1.0f : 0.0f, s.t);
        out.ice = std::max(out.ice, cold * smooth((1.5f - edge) / 2.0f));
        out.sand = std::max(out.sand, (1.0f - cold) * (1.0f - 0.7f * s.rough) * smooth((3.0f - edge) / 2.8f));
    }
    out.sand *= 1.0f - out.ice;
    return out;
}

// ===== The map =====

struct Map::Slot {
    std::once_flag once;
    std::atomic<bool> done{ false };
    Domain domain;
};

static std::atomic<uint64_t> next_id{ 1 };

Map::Map(const vivid_landform::Params &p_params, Land p_land) : id(next_id++), params(p_params), land(std::move(p_land)) {}
Map::~Map() = default;

int Map::index(float v) { return (int)std::floor((v + SIZE * 0.5f) / SIZE); }

static uint64_t key(int ix, int iz) { return ((uint64_t)(uint32_t)ix << 32) | (uint32_t)iz; }

const Domain &Map::domain(int ix, int iz) const {
    // Neighbouring points ask for the same domain a thousand times in a row.
    thread_local struct { uint64_t map = 0; int ix = 0, iz = 0; const Domain *domain = nullptr; } last;
    if (last.map == id && last.ix == ix && last.iz == iz) return *last.domain;
    Slot *slot;
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::unique_ptr<Slot> &s = slots[key(ix, iz)];
        if (!s) s = std::make_unique<Slot>();
        slot = s.get();
    }
    std::call_once(slot->once, [&] {
        Domain &d = slot->domain;
        d.ix = ix; d.iz = iz;
        d.x0 = ((float)ix - 0.5f) * SIZE; d.z0 = ((float)iz - 0.5f) * SIZE;
        _build(d);
        slot->done.store(true, std::memory_order_release);
    });
    last.map = id; last.ix = ix; last.iz = iz; last.domain = &slot->domain;
    return slot->domain;
}

bool Map::has(int ix, int iz) const {
    std::lock_guard<std::mutex> lock(mutex);
    const auto it = slots.find(key(ix, iz));
    return it != slots.end() && it->second->done.load(std::memory_order_acquire);
}

} // namespace vivid_hydrology
