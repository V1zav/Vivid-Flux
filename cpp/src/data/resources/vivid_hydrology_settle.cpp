// WATER-SETTLES, WATER-FINDS-ITS-WAY: the same rivers and lakes over land that was cut or heaped up since.
//
// One rule for everything: water goes to the lowest place next to it, fills it and runs over its lowest
// edge (fill and spill). So a heap across a river makes a pond that runs over or round it, a trench below
// the bed takes the river away and leaves the old one dry, a breached lake sends a stream down to other
// water, and in a hollow without a way out the pond grows until the sun drinks as much as comes in.
//
// OPEN-WAY: water comes only where nothing higher stands in between (connected vessels). What is dug beside a
// lake or a river is asked on the 1 m grid the ground is dug on: a wall one sample thick holds.
//
// Nothing is simulated step by step. The end is worked out at once, and every part knows from what height
// and when it starts to move (Move): the shader and the game ask for the same moment and get the same water.
#include "vivid_hydrology.h"
#include "vivid_hydrology_inner.h"

#include <algorithm>
#include <cmath>
#include <queue>

namespace vivid_hydrology {

namespace {
using Field = std::function<float(float, float)>;

constexpr float NOTICED = 0.3f; // a cut or a heap less than this changes nothing
constexpr float FILM = 0.12f;   // water over ground that has no channel any more
constexpr int METRES = (int)SIZE;    // the grid of what is dug: a sample a metre, where the voxels have theirs
constexpr int MOST_METRES = 40000;   // a pit larger than this has no bottom
constexpr float FINE = 2.0f;    // m, the grid on which water looks for its way
constexpr int FINES = (int)(SIZE / FINE);
constexpr int MOST_CELLS = 12000; // of one pond or one way: 48 000 m2
constexpr float FRONT = 3.0f;   // m/s of a stream over dry ground: Ritter gives 2 sqrt(g h), 4 m/s for 0.4 m; the ground holds it back
constexpr float WEIR = 1.7f;    // m3/s = 1.7 b h^1.5 over a broad crest
constexpr float HURRY = 5.0f;   // ponds fill and lakes drain this much faster than they would

inline float flow_of(const Node &n) { const float w = n.half / 2.0f; return RIVER_FROM * w * w; } // river_width, turned round
inline float cubic_metres(float p_flow) { // per second
    const float d = river_depth(p_flow);
    return std::max(0.5f, river_width(p_flow) * d * river_speed(d, 0.0f));
}

// The ground on the fine grid, asked once per cell.
struct Ground {
    const Domain &d;
    const Field &ground, &cut;
    std::vector<float> known;
    Ground(const Domain &p_d, const Field &p_ground, const Field &p_cut) : d(p_d), ground(p_ground), cut(p_cut), known((size_t)FINES * FINES, 1e9f) {}
    float x(int c) const { return d.x0 + ((float)(c % FINES) + 0.5f) * FINE; }
    float z(int c) const { return d.z0 + ((float)(c / FINES) + 0.5f) * FINE; }
    int cell(float px, float pz) const {
        const int i = std::min(FINES - 1, std::max(0, (int)((px - d.x0) / FINE))), j = std::min(FINES - 1, std::max(0, (int)((pz - d.z0) / FINE)));
        return j * FINES + i;
    }
    float height(int c) {
        float &h = known[(size_t)c];
        if (h > 9e8f) h = ground(x(c), z(c));
        return h;
    }
    template <typename F> void around(int c, F &&f) const {
        const int i = c % FINES, j = c / FINES;
        for (int oj = -1; oj <= 1; oj++) for (int oi = -1; oi <= 1; oi++)
            if ((oi || oj) && i + oi >= 0 && j + oj >= 0 && i + oi < FINES && j + oj < FINES) f((j + oj) * FINES + i + oi);
    }
};

Pool make_pool(Ground &g, const std::vector<int> &p_cells, float p_level, const Look &p_look) {
    Pool p;
    int i0 = FINES, j0 = FINES, i1 = 0, j1 = 0;
    float low = 1e9f;
    for (const int c : p_cells) {
        const float h = g.height(c);
        if (h >= p_level) continue;
        i0 = std::min(i0, c % FINES); i1 = std::max(i1, c % FINES);
        j0 = std::min(j0, c / FINES); j1 = std::max(j1, c / FINES);
        p.cells++;
        p.volume += (p_level - h) * FINE * FINE;
        if (h < low) { low = h; p.x = g.x(c); p.z = g.z(c); }
    }
    if (!p.cells) return p;
    p.level = p_level; p.deep = p_level - low; p.look = p_look;
    p.x0 = g.d.x0 + i0 * FINE; p.z0 = g.d.z0 + j0 * FINE;
    p.w = i1 - i0 + 1; p.h = j1 - j0 + 1;
    p.floor.assign((size_t)p.w * p.h, Pool::NONE);
    for (const int c : p_cells) if (g.height(c) < p_level) p.floor[(size_t)(c / FINES - j0) * p.w + (c % FINES - i0)] = g.height(c);
    return p;
}

// The changed ground on the 1 m grid, asked once per sample.
struct Metre {
    struct Tile {
        std::array<float, Domain::TILE * Domain::TILE> height, cut;
        std::array<uint8_t, Domain::TILE * Domain::TILE> wet{};
    };
    const Domain &d;
    const Field &ground, &cut_of;
    std::vector<std::unique_ptr<Tile>> tiles{ (size_t)Domain::TILES * Domain::TILES };
    Metre(const Domain &p_d, const Field &p_ground, const Field &p_cut) : d(p_d), ground(p_ground), cut_of(p_cut) {}
    float x(int c) const { return d.x0 + (float)(c % METRES); }
    float z(int c) const { return d.z0 + (float)(c / METRES); }
    int cell(float px, float pz) const {
        const int i = std::min(METRES - 1, std::max(0, (int)(px - d.x0 + 0.5f))), j = std::min(METRES - 1, std::max(0, (int)(pz - d.z0 + 0.5f)));
        return j * METRES + i;
    }
    bool border(int c) const {
        const int i = c % METRES, j = c / METRES;
        return std::min(std::min(i, j), std::min(METRES - 1 - i, METRES - 1 - j)) < 6;
    }
    Tile &tile(int c, int &r_in) {
        const int i = c % METRES, j = c / METRES;
        std::unique_ptr<Tile> &t = tiles[(size_t)(j / Domain::TILE) * Domain::TILES + i / Domain::TILE];
        if (!t) { t = std::make_unique<Tile>(); t->height.fill(Pool::NONE); t->cut.fill(Pool::NONE); }
        r_in = (j % Domain::TILE) * Domain::TILE + i % Domain::TILE;
        return *t;
    }
    float height(int c) {
        int k;
        Tile &t = tile(c, k);
        if (t.height[(size_t)k] == Pool::NONE) t.height[(size_t)k] = ground(x(c), z(c));
        return t.height[(size_t)k];
    }
    float cut(int c) {
        int k;
        Tile &t = tile(c, k);
        if (t.cut[(size_t)k] == Pool::NONE) t.cut[(size_t)k] = cut_of(x(c), z(c));
        return t.cut[(size_t)k];
    }
    uint8_t &wet(int c) { int k; Tile &t = tile(c, k); return t.wet[(size_t)k]; }
    // Over an edge, never through a corner: two samples that touch by a corner have the wall between them.
    template <typename F> void beside(int c, F &&f) const {
        const int i = c % METRES, j = c / METRES;
        if (i > 0) f(c - 1);
        if (i + 1 < METRES) f(c + 1);
        if (j > 0) f(c - METRES);
        if (j + 1 < METRES) f(c + METRES);
    }
};

struct Settler {
    const Domain &old;  // as generated
    Domain &now;
    const Domain *was;  // on screen until now, `since` seconds after its own change; null: no movement wanted
    float since;
    Ground g;
    Metre fine;
    const std::vector<Changed> &boxes;
    bool changed = false;
    std::vector<int> chain_from;            // first segment of each chain
    std::vector<uint8_t> disturbed;         // nodes: the land at them is not what it was
    std::vector<std::vector<int>> mouths;   // per chain: chains that run into it
    std::vector<int> mouth_at;              // per chain: which node of the other one its mouth is at, -1 a lake
    const int natural;                      // nodes that are not streams of ours

    Settler(const Domain &p_old, Domain &p_now, const Domain *p_was, float p_since, const Field &p_ground, const Field &p_cut, const std::vector<Changed> &p_boxes)
        : old(p_old), now(p_now), was(p_was), since(p_since), g(p_old, p_ground, p_cut), fine(p_old, p_ground, p_cut), boxes(p_boxes), natural((int)p_old.nodes.size()) {}

    float cut(float x, float z) const { return g.cut(x, z); }
    int chain_nodes(int p_chain) const { return old.chain_end[(size_t)p_chain] - chain_from[(size_t)p_chain] + 1; }
    int node_at(int p_chain, int i) const { // i-th node of a chain, downstream
        const int q = chain_from[(size_t)p_chain] + i;
        return q < old.chain_end[(size_t)p_chain] ? old.segments[(size_t)q].a : old.segments[(size_t)q - 1].b;
    }

    void look_round() {
        int from = 0;
        for (const int end : old.chain_end) { chain_from.push_back(from); from = end; }
        mouths.resize(old.chain_end.size());
        mouth_at.assign(old.chain_end.size(), -1);
        disturbed.assign(old.nodes.size(), 0);
        for (int c = 0; c < (int)chain_from.size(); c++) {
            const int count = chain_nodes(c);
            for (int i = 0; i < count; i++) {
                const Node &n = old.nodes[(size_t)node_at(c, i)], &o = old.nodes[(size_t)node_at(c, i ? i - 1 : 1)];
                const float ex = n.x - o.x, ez = n.z - o.z, len = std::max(0.1f, std::hypot(ex, ez)), r = (n.half + 2.0f) / len;
                for (const float back : { 0.0f, 0.5f })
                    for (const float k : { -r, -0.5f * r, 0.0f, 0.5f * r, r })
                        disturbed[(size_t)node_at(c, i)] |= std::abs(cut(n.x - ex * back - ez * k, n.z - ez * back + ex * k)) > NOTICED;
            }
            const Node &mouth = old.nodes[(size_t)node_at(c, count - 1)];
            float shore = -1e6f;
            if (lake_at(old, mouth.x, mouth.z, shore) >= 0 && shore > 0.0f) continue;
            float nearest = mouth.half + 14.0f;
            int into = -1;
            for (int o = 0; o < (int)chain_from.size(); o++) {
                if (o == c) continue;
                for (int i = 0; i < chain_nodes(o); i++) {
                    const Node &n = old.nodes[(size_t)node_at(o, i)];
                    const float far = std::hypot(n.x - mouth.x, n.z - mouth.z);
                    if (far < nearest) { nearest = far; into = o; mouth_at[(size_t)c] = i; }
                }
            }
            if (into >= 0) mouths[(size_t)into].push_back(c);
        }
    }

    // Height of the water that was here a moment ago, -1e6 if there was none.
    float level_was(int p_node) const {
        const Node &n = was->nodes[(size_t)p_node];
        if (n.frozen && since >= n.move.end()) return -1e6f;
        return n.level + n.move.at(since);
    }
    float stream_was(float x, float z) const { // of a stream of ours
        for (size_t k = old.nodes.size(); k < was->nodes.size(); k++) {
            const Node &n = was->nodes[k];
            if (std::hypot(n.x - x, n.z - z) < 5.0f && n.move.at(since) > -0.3f) return n.level + n.move.at(since);
        }
        return -1e6f;
    }

    void settle_pool(Pool &p, float p_flow, float &r_clock) {
        if (!was) return;
        float before = p.level - p.deep;
        for (const Pool &o : was->pools) if (o.has(p.x, p.z)) before = std::max(before, o.level + o.move.at(since));
        const float drop = before - p.level;
        if (std::abs(drop) < 0.05f) return;
        const float share = std::min(1.0f, std::abs(drop) / std::max(0.1f, p.deep));
        p.move = { drop, r_clock, std::min(40.0f, std::max(1.5f, share * p.volume / cubic_metres(p_flow) / HURRY)) };
        if (drop < 0.0f) r_clock = p.move.end(); // nothing runs over before it is full
    }

    // Other water at a point that a stream can run into.
    struct Meeting { bool here = false; float level = 0; int chain = -1, node = -1; };
    Meeting water_near(float x, float z, int p_chain, int p_after, int p_lake) {
        Meeting m;
        float shore = -1e6f;
        const int l = lake_at(old, x, z, shore);
        if (l >= 0 && l != p_lake && shore > 0.0f && !old.lakes[(size_t)l].frozen && g.height(g.cell(x, z)) < now.lakes[(size_t)l].level) return { true, now.lakes[(size_t)l].level };
        for (size_t k = (size_t)natural; k < now.nodes.size(); k++)
            if (std::hypot(now.nodes[k].x - x, now.nodes[k].z - z) < now.nodes[k].half) return { true, now.nodes[k].level };
        for (const Pool &p : now.pools) if (p.has(x, z)) return { true, p.level };
        const int bi = (int)((x - old.x0) / BIN), bj = (int)((z - old.z0) / BIN);
        if (bi < 0 || bj < 0 || bi >= BINS || bj >= BINS) return m;
        for (uint32_t q = old.bin_from[(size_t)bj * BINS + bi]; q < old.bin_from[(size_t)bj * BINS + bi + 1]; q++) {
            const int k = old.bin_items[q];
            const Segment &s = old.segments[(size_t)k];
            if (disturbed[(size_t)s.a] || disturbed[(size_t)s.b] || now.nodes[(size_t)s.a].frozen || now.nodes[(size_t)s.b].frozen) continue;
            if (s.chain == p_chain && k - chain_from[(size_t)s.chain] <= p_after) continue;
            if (p_chain >= 0 && std::find(mouths[(size_t)p_chain].begin(), mouths[(size_t)p_chain].end(), s.chain) != mouths[(size_t)p_chain].end()) continue;
            const Node &a = old.nodes[(size_t)s.a], &b = old.nodes[(size_t)s.b];
            const float ex = b.x - a.x, ez = b.z - a.z, t = clamp01(((x - a.x) * ex + (z - a.z) * ez) / std::max(1e-3f, ex * ex + ez * ez));
            if (std::hypot(x - a.x - ex * t, z - a.z - ez * t) > 0.8f * lerp(a.half, b.half, t)) continue;
            return { true, lerp(now.nodes[(size_t)s.a].level, now.nodes[(size_t)s.b].level, t), s.chain, k - chain_from[(size_t)s.chain] + 1 };
        }
        return m;
    }

    struct Way {
        std::vector<int> cells;  // from the source to other water, or to the middle of the last pond
        std::vector<std::pair<std::vector<int>, float>> ponds; // cells, level of the lip
        Meeting end;
    };

    // Fill and spill from a point. p_most: cells of a pond that the sun drinks dry as fast as it is fed;
    // p_spent: cubic metres that come once and have to lie somewhere.
    Way find_way(float x, float z, int p_chain, int p_after, int p_lake, int p_most, float p_spent = 0.0f) {
        using Item = std::pair<float, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
        std::unordered_map<int, int> parent;
        std::vector<int> taken;
        Way way;
        size_t basin = 0;
        float level = -1e9f, held = 0.0f; // m3 in the pond that is filling
        int last = g.cell(x, z), total = 0;
        parent[last] = -1;
        float lip = 0.0f; // how far inside its own lake the way begins: it does not go back in
        if (p_lake >= 0 && lake_at(old, x, z, lip) != p_lake) lip = 0.0f;
        lip = std::max(0.0f, lip) + 1.0f;
        open.push({ g.height(last), last });
        const auto close = [&](float p_level) {
            std::vector<int> cells(taken.begin() + (ptrdiff_t)basin, taken.end());
            // A pond that rises over the one before it is one with it.
            while (!way.ponds.empty() && way.ponds.back().second <= p_level + 0.02f && cells.size() >= 4) {
                cells.insert(cells.end(), way.ponds.back().first.begin(), way.ponds.back().first.end());
                way.ponds.pop_back();
            }
            p_spent = std::max(0.0f, p_spent - held);
            held = 0.0f;
            float low = p_level;
            for (const int c : cells) low = std::min(low, g.height(c));
            if (cells.size() >= 4 && p_level - low > 0.35f) way.ponds.push_back({ std::move(cells), p_level });
            basin = taken.size();
        };
        level = open.top().first;
        while (!open.empty()) {
            const auto [h, c] = open.top();
            open.pop();
            const int ci = c % FINES, cj = c / FINES;
            if (std::min(std::min(ci, cj), std::min(FINES - 1 - ci, FINES - 1 - cj)) < 3) break; // no water crosses the border of a domain: it seeps away
            if (h < level - 1e-3f) close(level); // over the lip and down
            else held += (h - level) * (float)(taken.size() - basin) * FINE * FINE;
            level = h;
            taken.push_back(c);
            last = c;
            const float px = g.x(c), pz = g.z(c);
            const Meeting m = water_near(px, pz, p_chain, p_after, p_lake);
            if (m.here && m.level < level + 1.5f + (m.chain >= 0 ? 4.0f : 0.0f)) { way.end = m; break; }
            if (((int)(taken.size() - basin) > p_most && held > p_spent) || ++total > MOST_CELLS) break;
            const bool here_dug = std::abs(cut(px, pz)) > NOTICED;
            g.around(c, [&](int n) {
                if (parent.count(n)) return;
                float shore = -1.0f;
                if (p_lake >= 0 && lake_at(old, g.x(n), g.z(n), shore) == p_lake && shore > lip) return;
                float key = g.height(n);
                if (here_dug && key < h + 8.0f && std::abs(cut(g.x(n), g.z(n))) > NOTICED) { // a wall may stand between two dug cells
                    const float between = g.ground(0.5f * (px + g.x(n)), 0.5f * (pz + g.z(n)));
                    if (between > std::max(key, h) + 0.3f) return; // another neighbour may lead there
                }
                parent[n] = c;
                open.push({ key, n });
            });
        }
        close(level);
        if (!way.end.here && !way.ponds.empty()) { // it ends in the last pond, at its deepest
            for (const int c : way.ponds.back().first) if (g.height(c) < g.height(last)) last = c;
        }
        for (int c = last; c >= 0; c = parent[c]) way.cells.push_back(c);
        std::reverse(way.cells.begin(), way.cells.end());
        return way;
    }

    // Lays a stream and its ponds along a way. p_clock: when the water sets out.
    void lay(const Way &p_way, const Node &p_source, float p_flow, float p_clock) {
        const float film = 0.12f + 0.35f * river_depth(p_flow);
        std::vector<Pool> ponds;
        for (const auto &[cells, lip] : p_way.ponds) {
            const float level = lip + (p_way.end.here || &lip != &p_way.ponds.back().second ? 0.6f * film : 0.0f);
            Pool p = make_pool(g, cells, level, p_source.look);
            if (p.cells) ponds.push_back(std::move(p));
        }
        // Every cell is a node, or the stream would hang over the edges of the rock; the corners are rounded off.
        std::vector<std::pair<float, float>> at;
        for (const int c : p_way.cells) at.push_back({ g.x(c), g.z(c) });
        at.front() = { p_source.x, p_source.z };
        for (int it = 0; it < 2; it++) {
            const auto from = at;
            for (size_t i = 1; i + 1 < at.size(); i++)
                at[i] = { 0.5f * from[i].first + 0.25f * (from[i - 1].first + from[i + 1].first), 0.5f * from[i].second + 0.25f * (from[i - 1].second + from[i + 1].second) };
        }
        const int count = (int)at.size();
        std::vector<float> bed((size_t)count);
        std::vector<int> in_pond((size_t)count, -1);
        for (int i = 0; i < count; i++) {
            bed[(size_t)i] = g.ground(at[(size_t)i].first, at[(size_t)i].second);
            for (size_t k = 0; k < ponds.size(); k++) if (ponds[k].has(at[(size_t)i].first, at[(size_t)i].second) && ponds[k].level > bed[(size_t)i]) in_pond[(size_t)i] = (int)k;
        }
        changed = true;

        // The stream comes in pieces: down to the floor of a pond, and on from where that one runs over.
        std::vector<uint8_t> filled(ponds.size(), 0);
        float clock = p_clock, start_level = p_source.level - 0.03f;
        for (int from = 0; from < count;) {
            int to = from; // last node of this piece
            while (to + 1 < count && (in_pond[(size_t)to + 1] < 0 || bed[(size_t)to + 1] <= bed[(size_t)to] + 0.05f)) to++;
            clock = lay_piece(at, bed, from, to, start_level, to + 1 < count ? 1e6f : (p_way.end.here ? p_way.end.level - 0.03f : -1e6f), p_source.look, p_flow, clock, in_pond, ponds, filled);
            if (to + 1 >= count) break;
            const int pond = in_pond[(size_t)to + 1];
            if (!filled[(size_t)pond]) { settle_pool(ponds[(size_t)pond], p_flow, clock); filled[(size_t)pond] = 1; }
            int out = to + 1;
            while (out < count && in_pond[(size_t)out] >= 0) out++;
            if (out >= count) break;
            start_level = ponds[(size_t)in_pond[(size_t)out - 1]].level - 0.03f;
            from = out - 1;
            in_pond[(size_t)from] = -1; // the lip
        }
        for (size_t k = 0; k < ponds.size(); k++) {
            if (!filled[k]) settle_pool(ponds[k], p_flow, clock);
            now.pools.push_back(std::move(ponds[k]));
        }
    }

    // One chain over open ground; returns when the water is at its end.
    float lay_piece(const std::vector<std::pair<float, float>> &p_at, const std::vector<float> &p_bed, int p_from, int p_to, float p_start, float p_end, const Look &p_look,
                    float p_flow, float p_clock, const std::vector<int> &p_in_pond, std::vector<Pool> &p_ponds, std::vector<uint8_t> &p_filled) {
        const int count = p_to - p_from + 1;
        const float film = 0.12f + 0.35f * river_depth(p_flow), half = 0.45f * river_width(p_flow);
        if (count < 2) return p_clock;
        const int first = (int)now.nodes.size();
        for (int i = 0; i < count; i++) {
            Node n;
            n.x = p_at[(size_t)(p_from + i)].first; n.z = p_at[(size_t)(p_from + i)].second;
            n.level = p_bed[(size_t)(p_from + i)] + film;
            n.look = p_look;
            n.half = half; n.depth = film;
            now.nodes.push_back(n);
        }
        Node *n = &now.nodes[(size_t)first];
        n[0].level = std::max(n[0].level, p_start);
        if (p_end > -1e5f && p_end < 1e5f) n[count - 1].level = p_end;
        const bool sinks = p_end < -1e5f && p_in_pond[(size_t)p_to] < 0; // into the ground, thinner and thinner
        if (sinks) for (int i = 0; i < count; i++) n[i].level -= film * std::max(0.0f, 1.0f - (float)(count - 1 - i) / 6.0f);
        for (int i = count - 2; i >= 0; i--) n[i].level = std::max(n[i].level, n[i + 1].level); // never up on the way down
        for (int i = 0; i < count; i++) {
            const Node &a = n[i ? i - 1 : 0], &b = n[i + 1 < count ? i + 1 : i];
            const float wx = b.x - a.x, wz = b.z - a.z, len = std::max(0.5f, std::hypot(wx, wz));
            const float slope = std::max(0.0f, a.level - b.level) / len;
            n[i].speed = river_speed(film, std::min(slope, 0.1f)) + 3.0f * smooth((slope - 0.4f) / 1.2f);
            n[i].rough = smooth((slope - 0.03f) / 0.16f);
            n[i].half = std::max(0.8f, half * (1.0f - 0.35f * smooth(slope / 0.5f))) * (i == 0 ? 0.8f : 1.0f) * (sinks ? std::min(1.0f, (float)(count - i) / 7.0f) : 1.0f);
            n[i].sheet = (int)now.sheets.size();
            Sheet s;
            for (int u = 0; u < 7; u++) {
                const float r = ACROSS[u] * n[i].half / len;
                s[(size_t)u] = g.ground(n[i].x - wz * r, n[i].z + wx * r);
            }
            now.sheets.push_back(s);
            if (i > 0) p_clock += std::hypot(n[i].x - n[i - 1].x, n[i].z - n[i - 1].z) / std::max(FRONT, n[i].speed);
            const int pond = p_in_pond[(size_t)(p_from + i)];
            if (pond >= 0 && !p_filled[(size_t)pond]) { // the pond rises from when the water comes to it; what goes on inside is a detail
                float full = p_clock;
                settle_pool(p_ponds[(size_t)pond], p_flow, full);
                p_filled[(size_t)pond] = 1;
            }
            if (!was) continue;
            const float before = i || p_from ? stream_was(n[i].x, n[i].z) : n[i].level;
            if (before > -1e5f) { // it ran here already
                if (std::abs(before - n[i].level) > 0.05f) n[i].move = { before - n[i].level, 0.0f, 2.0f };
                p_clock = 0.0f;
            } else {
                n[i].move = { -(film + 0.7f), p_clock, 1.5f };
            }
        }
        const int chain = (int)now.chain_end.size();
        for (int i = 0; i + 1 < count; i++) now.segments.push_back({ first + i, first + i + 1, chain, false });
        now.chain_end.push_back((int)now.segments.size());
        // A steep stretch is a fall for the spray and the sound; its water stays on the rock.
        for (int i = 0; i + 1 < count;) {
            int e = i;
            while (e + 1 < count && n[e].level - n[e + 1].level > 0.8f * std::hypot(n[e].x - n[e + 1].x, n[e].z - n[e + 1].z)) e++;
            if (n[i].level - n[e].level >= FALL_DROP) {
                const float ex = n[e].x - n[i].x, ez = n[e].z - n[i].z, len = std::max(0.1f, std::hypot(ex, ez));
                open_falls.push_back({ n[e].x, n[e].z, n[i].level, n[e].level, ex / len, ez / len, n[e].half });
            }
            i = std::max(e, i + 1);
        }
        for (const Pool &p : p_ponds) if (p_to < (int)p_in_pond.size() && p_in_pond[(size_t)p_to] >= 0 && &p == &p_ponds[(size_t)p_in_pond[(size_t)p_to]]) p_clock = std::max(p_clock, p.move.end());
        return p_clock;
    }
    std::vector<Fall> open_falls;

    // Nodes [p_from, p_to) of a chain have lost their water; it runs off downstream.
    void dry(int p_chain, int p_from, int p_to, float p_clock) {
        for (int i = p_from; i < p_to; i++) {
            const int k = node_at(p_chain, i);
            Node &n = now.nodes[(size_t)k];
            if (n.frozen) continue;
            n.frozen = changed = true;
            n.level = std::min(n.level, g.ground(n.x, n.z)) - 0.5f;
            const float before = was ? level_was(k) : -1e6f;
            n.move = {};
            if (before > -1e5f) n.move = { before - n.level, p_clock, 5.0f };
            p_clock += CELL / std::max(0.8f, n.speed);
        }
    }

    // --- OPEN-WAY: what is dug beside water ---

    // The old water at a sample: a lake (k >= 0), a river in its channel (k = -2 - segment), or none (-1).
    struct Old { int kind = -1; float level = 0.0f, t = 0.0f; };
    Old old_water(int c) {
        const float x = fine.x(c), z = fine.z(c), ground = fine.height(c) + fine.cut(c);
        float shore = -1e6f, t = 0.0f;
        const int l = lake_at(old, x, z, shore);
        if (l >= 0 && shore > 0.0f && !old.lakes[(size_t)l].frozen && ground < old.lakes[(size_t)l].level) return { l, old.lakes[(size_t)l].level, 0.0f };
        const int s = river_at(old, x, z, t);
        if (s < 0) return {};
        const float level = level_on(old, s, t);
        return ground < level ? Old{ -2 - s, level, t } : Old{};
    }

    std::vector<int> dug; // samples taken off where the sheets of lakes and rivers may reach

    void find_dug() {
        for (int tj = 0; tj < Domain::TILES; tj++) for (int ti = 0; ti < Domain::TILES; ti++) {
            const float x0 = old.x0 + (float)(ti * Domain::TILE), z0 = old.z0 + (float)(tj * Domain::TILE), side = (float)Domain::TILE;
            bool look = boxes.empty();
            for (const Changed &b : boxes) look |= b.x0 < x0 + side && b.x1 >= x0 && b.z0 < z0 + side && b.z1 >= z0;
            if (!look) continue;
            bool water = false;
            for (int j = 0; j <= Domain::TILE / (int)CELL; j++) for (int i = 0; i <= Domain::TILE / (int)CELL; i++)
                water |= old.lake[(size_t)(tj * Domain::TILE / (int)CELL + j) * NODES + ti * Domain::TILE / (int)CELL + i] != 0;
            for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
                const size_t bin = (size_t)(tj * 2 + j) * BINS + ti * 2 + i;
                water |= old.bin_from[bin + 1] > old.bin_from[bin];
            }
            if (!water) continue;
            if (boxes.empty()) { // nobody said where: a look at every second sample
                look = false;
                for (int j = 0; j < Domain::TILE && !look; j += 2) for (int i = 0; i < Domain::TILE && !look; i += 2) look = cut(x0 + i, z0 + j) != 0.0f;
                if (!look) continue;
            }
            for (int j = 0; j < Domain::TILE; j++) for (int i = 0; i < Domain::TILE; i++) {
                const int c = (tj * Domain::TILE + j) * METRES + ti * Domain::TILE + i;
                if (fine.cut(c) > 0.01f) dug.push_back(c);
            }
        }
    }

    struct Reached { int cell; float key; }; // in the order the water comes to them
    struct Drain { float level; bool breach; std::vector<Reached> cells; float x, z; };

    // A lake and what is dug at its shore are connected vessels: the water rises out there from the lowest place
    // on while the lake gives as much. They meet at one level, or the lake runs out over the lowest edge.
    Drain drain(int p_lake, const std::vector<std::pair<float, int>> &p_seeds, std::unordered_map<int, int> &r_from) {
        const Lake &l = old.lakes[(size_t)p_lake];
        const float area = (float)l.cells * CELL * CELL;
        using Item = std::pair<float, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
        for (const auto &[key, c] : p_seeds) { open.push({ key, c }); r_from[c] = -1; }
        Drain out{ l.level, false, {}, l.x, l.z };
        std::unordered_map<int, bool> done; // a seed may be in the heap several times
        float p = -1e9f, volume = 0.0f;
        size_t wide = 0, before_edge = 0;
        int edge = -1;
        while (true) {
            const bool end = open.empty();
            const float key = end ? l.level : std::min(l.level, open.top().first);
            if (p < -1e8f) { if (end) return out; p = key; edge = open.top().second; }
            if (key > p) { // rises to the next edge: does the lake give that much?
                const float meets = p + std::max(0.0f, area * (l.level - p) - volume) / (area + (float)wide);
                if (meets <= key) { out.level = meets; return out; }
                volume += (float)wide * (key - p);
                p = key;
                if (end || open.top().first >= l.level) { out.level = l.level; return out; }
                edge = open.top().second;
                before_edge = out.cells.size();
            } else if (end) { out.level = p; return out; }
            const int c = open.top().second;
            open.pop();
            if (done.count(c)) continue;
            done[c] = true;
            const Old w = old_water(c);
            const float h = fine.height(c);
            const auto runs_out = [&] {
                out.breach = p < l.level - 0.05f;
                out.level = out.breach ? p : l.level;
                out.x = fine.x(edge); out.z = fine.z(edge);
                if (out.breach) out.cells.resize(before_edge);
            };
            const Meeting other = water_near(fine.x(c), fine.z(c), -1, 0, p_lake);
            if ((other.here && other.level < p - 0.05f) || fine.border(c) || (int)out.cells.size() > MOST_METRES) { runs_out(); return out; }
            out.cells.push_back({ c, p });
            if (w.kind == p_lake) volume += std::min(fine.cut(c), std::max(0.0f, p - h)); // under water already
            else { volume += std::max(0.0f, p - h); wide++; }
            if (volume > area * (l.level - p) + 0.5f && p < l.level - 0.05f) { runs_out(); return out; }
            fine.beside(c, [&](int n) {
                if (r_from.count(n)) return;
                const Old o = old_water(n);
                const float off = fine.cut(n);
                if (o.kind == p_lake && off <= 0.01f) return; // the lake itself
                float over = fine.height(n);
                if (o.kind <= -2) over = std::max(over, o.level - std::max(0.0f, off)); // a river stands in its bed
                r_from[n] = c;
                open.push({ std::max(over, -1e8f), n });
            });
        }
    }

    // A pit full of water of this level, on the 1 m grid. p_from: the way the water took to each sample.
    void add_pit(const std::vector<int> &p_cells, float p_level, const Look &p_look, const std::unordered_map<int, int> &p_from, Move *r_lake = nullptr) {
        int i0 = METRES, j0 = METRES, i1 = 0, j1 = 0, low = -1;
        for (const int c : p_cells) {
            if (fine.height(c) >= p_level) continue;
            i0 = std::min(i0, c % METRES); i1 = std::max(i1, c % METRES);
            j0 = std::min(j0, c / METRES); j1 = std::max(j1, c / METRES);
            if (low < 0 || fine.height(c) < fine.height(low)) low = c;
        }
        if (low < 0) return;
        Pool p;
        p.step = 1.0f; p.dug = p.joined = true;
        p.level = p_level; p.deep = p_level - fine.height(low); p.look = p_look;
        p.x = fine.x(low); p.z = fine.z(low);
        p.x0 = old.x0 + (float)i0 - 0.5f; p.z0 = old.z0 + (float)j0 - 0.5f;
        p.w = i1 - i0 + 1; p.h = j1 - j0 + 1;
        p.floor.assign((size_t)p.w * p.h, Pool::NONE);
        const auto at = [&](int c) { return (size_t)(c / METRES - j0) * p.w + (c % METRES - i0); };
        for (const int c : p_cells) {
            const float h = fine.height(c);
            if (h >= p_level) continue;
            p.floor[at(c)] = h;
            p.cells++;
            p.volume += p_level - h;
            fine.wet(c) = 1;
        }
        changed = true;
        if (was) {
            float before = p.level - p.deep;
            for (const Pool &o : was->pools) { const int c = o.cell(p.x, p.z); if (c >= 0) before = std::max(before, o.level + o.move.at(since)); }
            const float drop = before - p.level;
            if (std::abs(drop) > 0.03f) {
                // The way back from the deepest place: where the least gets through is the weir everything comes over.
                std::vector<int> way;
                for (int c = low; c >= 0;) { way.push_back(c); const auto f = p_from.find(c); c = f == p_from.end() ? -1 : f->second; }
                std::reverse(way.begin(), way.end());
                float flow = 1e9f;
                for (const int on : way) {
                    int broad = 40;
                    for (const int step : { 1, METRES }) {
                        int n = 1;
                        for (const int s : { -step, step })
                            for (int c = on + s; n < 40 && !fine.border(c) && fine.height(c) < p_level; c += s) n++;
                        broad = std::min(broad, n);
                    }
                    flow = std::min(flow, WEIR * (float)broad * std::pow(std::max(0.1f, p_level - fine.height(on)), 1.5f));
                }
                const float share = std::min(1.0f, std::abs(drop) / std::max(0.1f, p.deep));
                const float comes = way.size() > 1 && drop < 0.0f ? (float)way.size() / FRONT : 0.0f;
                p.move = { drop, comes, std::min(60.0f, std::max(1.5f, 2.0f * share * p.volume / flow / HURRY)) }; // it slows down as the levels meet
                if (r_lake && r_lake->lasts > 0.0f) { r_lake->begin = std::max(r_lake->begin, comes); r_lake->lasts = std::max(r_lake->lasts, p.move.lasts); }
                if (way.size() > 1 && drop < 0.0f) { // until then it runs down there over the ground, three samples wide
                    p.film.assign(p.floor.size(), -Pool::NONE);
                    p.arrives.assign(p.floor.size(), 0.0f);
                    for (size_t k = 0; k < way.size(); k++)
                        for (int oj = -1; oj <= 1; oj++) for (int oi = -1; oi <= 1; oi++) {
                            const int c = way[k] + oj * METRES + oi;
                            if (c < 0 || c >= METRES * METRES || c % METRES < i0 || c % METRES > i1 || c / METRES < j0 || c / METRES > j1) continue;
                            const size_t a = at(c);
                            if (p.floor[a] >= Pool::NONE || p.film[a] > -Pool::NONE) continue;
                            p.film[a] = std::min(p_level, p.floor[a] + (oi || oj ? 0.15f : 0.3f));
                            p.arrives[a] = (float)k / FRONT;
                        }
                }
            }
        }
        now.pools.push_back(std::move(p));
    }

    void settle_lakes() {
        std::vector<std::vector<std::pair<float, int>>> seeds(old.lakes.size());
        for (const int c : dug)
            fine.beside(c, [&](int n) {
                if (fine.cut(n) > 0.01f) return;
                const Old w = old_water(n);
                if (w.kind >= 0) seeds[(size_t)w.kind].push_back({ std::max(fine.height(c), fine.height(n)), c });
            });
        std::vector<Drain> drains(old.lakes.size());
        std::vector<std::unordered_map<int, int>> from(old.lakes.size());
        for (size_t k = 0; k < old.lakes.size(); k++) {
            drains[k].level = old.lakes[k].level; drains[k].breach = false;
            if (seeds[k].empty() || old.lakes[k].frozen) continue;
            drains[k] = drain((int)k, seeds[k], from[k]);
            now.lakes[k].level = drains[k].level;
        }
        for (size_t k = 0; k < old.lakes.size(); k++) {
            Lake &l = now.lakes[k];
            const float drop = old.lakes[k].level - l.level;
            if (was) {
                const float before = was->lakes[k].level + was->lakes[k].move.at(since);
                // A tank with a hole in it: h = h0 (1 - t / T)^2, T = 2 A h0 / Q0 (Torricelli), Q0 over a weir of 8 m.
                const float head = before - l.level, area = (float)l.cells * CELL * CELL;
                if (std::abs(head) > 0.005f)
                    l.move = { head, 0.0f, head < 0.0f ? 20.0f : drains[k].breach ? std::min(90.0f, std::max(6.0f, 2.0f * area * head / (WEIR * 8.0f * std::pow(head, 1.5f)) / HURRY)) : 1.5f };
            }
            if (!drains[k].cells.empty() && !l.frozen) {
                std::vector<int> cells; // under the lake's own sheet there is nothing to add
                for (const Reached &r : drains[k].cells) if (old_water(r.cell).kind != (int)k) cells.push_back(r.cell);
                for (std::vector<int> &pit : apart(cells, l.level)) add_pit(pit, l.level, l.look, from[k], drains[k].breach ? nullptr : &l.move);
            }
            changed |= drop > 0.05f;
            if (!drains[k].breach) continue;
            float in = 0.0f;
            for (int c = 0; c < (int)chain_from.size(); c++) {
                const Node &mouth = old.nodes[(size_t)node_at(c, chain_nodes(c) - 1)];
                float shore = -1e6f;
                if (!mouth.frozen && lake_at(old, mouth.x, mouth.z, shore) == (int)k && shore > 0.0f) in += flow_of(old.nodes[(size_t)node_at(c, std::max(0, chain_nodes(c) - 2))]);
            }
            in = std::max(in, 0.4f * RIVER_FROM);
            breaches.push_back({ (int)k, drains[k].x, drains[k].z, in, drop });
        }
    }

    // Samples under a level, sorted into the pits they are of.
    std::vector<std::vector<int>> apart(const std::vector<int> &p_cells, float p_level) {
        std::vector<std::vector<int>> out;
        std::unordered_map<int, bool> left;
        for (const int c : p_cells) if (fine.height(c) < p_level - 0.02f) left[c] = true;
        for (const int first : p_cells) {
            const auto f = left.find(first);
            if (f == left.end() || !f->second) continue;
            f->second = false;
            std::vector<int> pit{ first };
            for (size_t q = 0; q < pit.size(); q++)
                fine.beside(pit[q], [&](int n) {
                    const auto o = left.find(n);
                    if (o != left.end() && o->second) { o->second = false; pit.push_back(n); }
                });
            out.push_back(std::move(pit));
        }
        return out;
    }
    struct Breach { int lake; float x, z, flow, drop; };
    std::vector<Breach> breaches;

    void run_from_lakes() {
        for (const Breach &b : breaches) {
            const Lake &l = now.lakes[(size_t)b.lake];
            const float spent = 0.7f * (float)old.lakes[(size_t)b.lake].cells * CELL * CELL * b.drop; // its shores slope
            Node source;
            source.x = b.x; source.z = b.z; source.level = l.level; source.look = l.look;
            const Way way = find_way(b.x, b.z, -1, 0, b.lake, most_cells(b.flow), spent);
            lay(way, source, b.flow, 0.0f);
        }
    }
    static int most_cells(float p_flow) { return std::max(40, (int)(p_flow * EVAPORATION * (CELL * CELL) / (FINE * FINE))); }

    float lake_drop(const Node &n, int *r_lake = nullptr) const { // how far the lake a node lies in went down; -1 outside of lakes
        float in = -1e6f;
        const int k = lake_at(old, n.x, n.z, in);
        if (r_lake) *r_lake = k;
        return k >= 0 && in > 0.0f ? old.lakes[(size_t)k].level - now.lakes[(size_t)k].level : -1.0f;
    }

    // The rivers that stay in their beds: levels go down with the bed, with the banks and with what they run into.
    void settle_levels() {
        for (int pass = 0; pass < 2; pass++) { // twice: a river may run into one that is worked out after it
            for (int c = 0; c < (int)chain_from.size(); c++) {
                const int count = chain_nodes(c);
                std::vector<float> level((size_t)count);
                for (int i = 0; i < count; i++) {
                    const Node &n = old.nodes[(size_t)node_at(c, i)], &o = old.nodes[(size_t)node_at(c, i ? i - 1 : 1)];
                    const float centre = std::max(cut(n.x, n.z), i ? cut(0.5f * (n.x + o.x), 0.5f * (n.z + o.z)) : 0.0f);
                    float &h = level[(size_t)i];
                    h = n.level;
                    if (centre > NOTICED) h -= centre;
                    const float ex = n.x - o.x, ez = n.z - o.z, side = (n.half + 2.0f) / std::max(0.1f, std::hypot(ex, ez));
                    for (const float s : { -1.0f, 1.0f }) { // no water stands higher than its banks
                        float top = g.ground(n.x, n.z);
                        bool open = false;
                        for (const float out : { 0.5f, 1.0f, 1.5f, 2.0f }) { // the whole bank: a pit behind it takes nothing
                            const float k = s * side * (n.half + out) / (n.half + 2.0f);
                            open |= cut(n.x - ez * k, n.z + ex * k) > NOTICED;
                            top = std::max(top, g.ground(n.x - ez * k, n.z + ex * k));
                        }
                        if (open) h = std::min(h, FILM + top);
                    }
                    const float drop = lake_drop(n);
                    if (drop > 0.0f) h = std::min(h, n.level - drop);
                }
                const Node &mouth = old.nodes[(size_t)node_at(c, count - 1)];
                if (mouth_at[(size_t)c] >= 0) // into another river: it went down as far as that one did
                    for (int o = 0; o < (int)mouths.size(); o++)
                        if (std::find(mouths[(size_t)o].begin(), mouths[(size_t)o].end(), c) != mouths[(size_t)o].end()) {
                            const int k = node_at(o, mouth_at[(size_t)c]);
                            level.back() = std::min(level.back(), mouth.level - (old.nodes[(size_t)k].level - now.nodes[(size_t)k].level));
                        }
                for (int i = count - 2; i >= 0; i--) // a pit fills until it runs over downstream
                    level[(size_t)i] = std::min(old.nodes[(size_t)node_at(c, i)].level, std::max(level[(size_t)i], level[(size_t)i + 1]));
                for (int i = 0; i < count; i++) now.nodes[(size_t)node_at(c, i)].level = level[(size_t)i];
            }
        }
        for (int c = 0; c < (int)chain_from.size(); c++)
            for (int i = 0; i < chain_nodes(c); i++) {
                const int k = node_at(c, i);
                Node &n = now.nodes[(size_t)k];
                changed |= n.level < old.nodes[(size_t)k].level - 0.05f;
                if (!was || n.frozen) continue;
                const float before = level_was(k);
                int lake = -1;
                const float drop = lake_drop(old.nodes[(size_t)k], &lake);
                if (before < -1e5f) n.move = { -(n.depth + 0.6f), (float)i * CELL / std::max(0.8f, n.speed), 2.0f }; // it comes back
                else if (std::abs(before - n.level) > 0.05f) n.move = { before - n.level, 0.0f, drop > 0.0f ? std::max(3.0f, now.lakes[(size_t)lake].move.lasts) : 3.0f };
            }
        for (int c = 0; c < (int)chain_from.size(); c++) { // a lake that no longer reaches its outlet
            const float drop = lake_drop(old.nodes[(size_t)node_at(c, 0)]);
            if (drop > 0.0f && drop > old.nodes[(size_t)node_at(c, 1)].depth) dry(c, 1, runs_again(c, 1), 0.0f);
        }
    }

    int runs_again(int p_chain, int p_from) const { // where another river brings water into a dry bed
        int first = chain_nodes(p_chain);
        for (const int o : mouths[(size_t)p_chain]) {
            const Node &n = now.nodes[(size_t)node_at(o, chain_nodes(o) - 2 > 0 ? chain_nodes(o) - 2 : 0)];
            if (!n.frozen && mouth_at[(size_t)o] >= p_from) first = std::min(first, mouth_at[(size_t)o]);
        }
        return first;
    }

    // Where the land at a river changed: does the water still find the way it had?
    void follow_rivers() {
        for (int c = 0; c < (int)chain_from.size(); c++) {
            const int count = chain_nodes(c);
            for (int i = 0; i < count; i++) {
                if (!disturbed[(size_t)node_at(c, i)]) continue;
                int last = i;
                while (last + 1 < count && (disturbed[(size_t)node_at(c, last + 1)] || (last + 2 < count && disturbed[(size_t)node_at(c, last + 2)]))) last++;
                const int source = std::max(0, i - 1);
                const Node from = now.nodes[(size_t)node_at(c, source)];
                i = last;
                if (from.frozen) continue;
                if (last + 1 >= count) { // a trench at the mouth changes nothing, a heap does
                    bool heaped = false;
                    for (int k = source + 1; k < count; k++) { const Node &n = old.nodes[(size_t)node_at(c, k)]; heaped |= cut(n.x, n.z) < -NOTICED; }
                    if (!heaped) continue;
                }
                if (cut(from.x, from.z) < -NOTICED && g.ground(from.x, from.z) > from.level) { // the way out of a lake is filled up: the lake keeps its water
                    dry(c, source, runs_again(c, source + 1), 0.0f);
                    i = count;
                    continue;
                }
                const float flow = flow_of(old.nodes[(size_t)node_at(c, source)]);
                const Way way = find_way(from.x, from.z, c, last, -1, most_cells(flow));
                if (keeps(way, c, source)) continue;
                const int rejoins = way.end.chain == c ? way.end.node : runs_again(c, last + 1);
                lay(way, from, flow, 0.0f);
                dry(c, source + 1, std::max(source + 1, std::min(rejoins, count)), 0.0f);
                i = std::max(last, way.end.chain == c ? way.end.node : count);
            }
        }
    }

    bool keeps(const Way &p_way, int p_chain, int p_source) const {
        if (p_way.end.chain != p_chain) return false;
        int outside = 0;
        for (const int c : p_way.cells) {
            float nearest = 1e9f;
            for (int i = p_source; i < std::min(chain_nodes(p_chain) - 1, p_way.end.node + 1); i++) {
                const Node &a = old.nodes[(size_t)node_at(p_chain, i)], &b = old.nodes[(size_t)node_at(p_chain, i + 1)];
                const float ex = b.x - a.x, ez = b.z - a.z, t = clamp01(((g.x(c) - a.x) * ex + (g.z(c) - a.z) * ez) / std::max(1e-3f, ex * ex + ez * ez));
                nearest = std::min(nearest, std::hypot(g.x(c) - a.x - ex * t, g.z(c) - a.z - ez * t) - lerp(a.half, b.half, t));
            }
            outside += nearest > 2.0f;
        }
        if (outside > (int)p_way.cells.size() / 5 + 3) return false;
        const float level = now.nodes[(size_t)node_at(p_chain, p_source)].level;
        for (const auto &[cells, lip] : p_way.ponds) if (lip > level + 0.15f) return false; // held up by a heap
        return true;
    }

    // The highest water in each tile and right beside it, now or before. Cut hills are tens of thousands of dug
    // samples high above any water: this is how they are told apart without a search for the water of each.
    std::vector<float> water_tops() const {
        std::vector<float> top((size_t)Domain::TILES * Domain::TILES, -1e6f);
        constexpr int CELLS = Domain::TILE / (int)CELL;
        for (int tj = 0; tj < Domain::TILES; tj++) for (int ti = 0; ti < Domain::TILES; ti++) {
            float &t = top[(size_t)tj * Domain::TILES + ti];
            for (int j = std::max(0, tj * CELLS - 1); j <= std::min(NODES - 1, (tj + 1) * CELLS + 1); j++)
                for (int i = std::max(0, ti * CELLS - 1); i <= std::min(NODES - 1, (ti + 1) * CELLS + 1); i++)
                    if (const uint8_t id = old.lake[(size_t)j * NODES + i]) t = std::max(t, std::max(old.lakes[id - 1u].level, now.lakes[id - 1u].level));
            for (int j = std::max(0, tj * 2 - 1); j <= std::min(BINS - 1, tj * 2 + 2); j++)
                for (int i = std::max(0, ti * 2 - 1); i <= std::min(BINS - 1, ti * 2 + 2); i++)
                    for (uint32_t q = old.bin_from[(size_t)j * BINS + i]; q < old.bin_from[(size_t)j * BINS + i + 1]; q++) {
                        const Segment &s = old.segments[old.bin_items[q]];
                        for (const int n : { s.a, s.b }) t = std::max(t, std::max(old.nodes[(size_t)n].level, now.nodes[(size_t)n].level));
                    }
        }
        return top;
    }
    static size_t tile_of(int c) { return (size_t)(c / METRES / Domain::TILE) * Domain::TILES + (size_t)(c % METRES / Domain::TILE); }

    // Pits under a river that runs on, and beside it where they are open to it.
    void fill_from_rivers() {
        const std::vector<float> top = water_tops();
        std::vector<std::pair<float, int>> seeds; // the lower water first: that is the one a pit across several gets
        const auto offer = [&](int p_water, int p_dug) {
            const Old w = old_water(p_water);
            if (w.kind > -2) return;
            const Segment &s = old.segments[(size_t)(-2 - w.kind)];
            if (now.nodes[(size_t)s.a].frozen || now.nodes[(size_t)s.b].frozen) return;
            const float level = level_on(now, -2 - w.kind, w.t);
            if (std::max(fine.height(p_water), fine.height(p_dug)) < level - 0.05f) seeds.push_back({ level, p_dug });
        };
        for (const int c : dug) {
            if (fine.wet(c) || fine.height(c) >= top[tile_of(c)]) continue;
            if (fine.cut(c) > NOTICED) offer(c, c);
            fine.beside(c, [&](int n) { if (fine.cut(n) <= 0.01f) offer(n, c); });
        }
        std::sort(seeds.begin(), seeds.end());
        for (const auto &[level, first] : seeds) {
            if (fine.wet(first)) continue;
            std::vector<int> pit{ first };
            std::unordered_map<int, int> from{ { first, -1 } };
            for (size_t q = 0; q < pit.size() && (int)pit.size() < MOST_METRES; q++)
                fine.beside(pit[q], [&](int n) {
                    if (from.count(n) || fine.cut(n) <= 0.01f || fine.wet(n) || fine.height(n) >= level - 0.05f) return;
                    from[n] = pit[q];
                    pit.push_back(n);
                });
            const Old w = old_water(first);
            const Look *look = &old.nodes[0].look;
            if (w.kind <= -2) look = &old.nodes[(size_t)old.segments[(size_t)(-2 - w.kind)].a].look;
            else fine.beside(first, [&](int n) { const Old o = old_water(n); if (o.kind <= -2) look = &old.nodes[(size_t)old.segments[(size_t)(-2 - o.kind)].a].look; });
            add_pit(pit, level - 0.02f, *look, from);
        }
    }

    // What a pit held stays in it when its way in is closed. Dug open lower down it runs on into the next hollow.
    void keep(const std::vector<Held> &p_held) {
        for (const Held &h : p_held) {
            const int first = fine.cell(h.x, h.z);
            const auto water = [&](int c) {
                if (fine.wet(c) || old_water(c).kind != -1) return true;
                for (const Pool &p : now.pools) if (p.has(fine.x(c), fine.z(c))) return true;
                return false;
            };
            if (h.volume < 0.3f || fine.cut(first) <= NOTICED || water(first)) continue;
            // Out of a save: nothing of it is on screen yet, and it does not run in anew, it stands there.
            bool stands = was != nullptr;
            if (was) for (const Pool &p : was->pools) stands &= !p.has(h.x, h.z);
            using Item = std::pair<float, int>;
            std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
            std::unordered_map<int, int> from{ { first, -1 } };
            std::vector<int> cells;
            float left = h.volume, in = 0.0f, level = fine.height(first);
            open.push({ level, first });
            bool gone = false;
            while (!open.empty()) {
                const auto [key, c] = open.top();
                if (key > level) {
                    const float full = in + (float)cells.size() * (key - level);
                    if (full >= left) { level += (left - in) / (float)cells.size(); break; }
                    in = full; level = key;
                }
                open.pop();
                if (fine.border(c) || water(c) || (int)from.size() > MOST_METRES) { gone = true; break; }
                if (key < level - 0.01f) { // over the edge: this hollow stays full, the rest runs on
                    if (level > fine.height(cells.front()) + 0.05f && cells.size() > 3) add_held(cells, std::min(level, h.most), from, h.at, stands);
                    left -= in; in = 0.0f; level = key;
                    cells.clear();
                }
                cells.push_back(c);
                fine.beside(c, [&](int n) { if (from.emplace(n, c).second) open.push({ fine.height(n), n }); });
            }
            if (!gone && !cells.empty()) add_held(cells, std::min(level, h.most), from, h.at, stands);
        }
    }
    void add_held(const std::vector<int> &p_cells, float p_level, const std::unordered_map<int, int> &p_from, double p_at, bool p_stands) {
        Look look = old.nodes.empty() ? Look() : old.nodes[0].look;
        float nearest = 1e9f;
        const float x = fine.x(p_cells[0]), z = fine.z(p_cells[0]);
        for (const Lake &l : old.lakes) if (std::hypot(l.x - x, l.z - z) < nearest) { nearest = std::hypot(l.x - x, l.z - z); look = l.look; }
        for (const Node &n : old.nodes) if (std::hypot(n.x - x, n.z - z) < nearest) { nearest = std::hypot(n.x - x, n.z - z); look = n.look; }
        const size_t before = now.pools.size();
        add_pit(p_cells, p_level, look, p_from);
        if (now.pools.size() == before) return;
        Pool &p = now.pools.back();
        p.at = p_at; p.joined = false; p.kept = true;
        if (p_stands) { p.move = Move(); p.film.clear(); p.arrives.clear(); }
    }

    // Where the sheets of lakes and rivers end: at what is dug and was no water before.
    void shut_off() {
        const std::vector<float> top = water_tops();
        for (const int c : dug) {
            if (fine.height(c) > top[tile_of(c)] + 1.0f) continue; // the sheet lies deep under this ground
            if (old_water(c).kind != -1) continue;
            const int i = c % METRES, j = c / METRES;
            if (now.dug_tile.empty()) now.dug_tile.assign((size_t)Domain::TILES * Domain::TILES, -1);
            int16_t &t = now.dug_tile[(size_t)(j / Domain::TILE) * Domain::TILES + i / Domain::TILE];
            if (t < 0) { t = (int16_t)now.dug_bits.size(); now.dug_bits.push_back({}); }
            now.dug_bits[(size_t)t][(size_t)(j % Domain::TILE)] |= 1u << (i % Domain::TILE);
            changed = true;
        }
    }

    void finish() {
        now.falls.clear();
        for (size_t q = 0; q < now.segments.size(); q++) {
            Segment &s = now.segments[q];
            const float drop = now.nodes[(size_t)s.a].level - now.nodes[(size_t)s.b].level;
            if (q < old.segments.size() && std::abs(drop - (old.nodes[(size_t)s.a].level - old.nodes[(size_t)s.b].level)) > 0.05f) s.fall = drop >= FALL_DROP;
            if (now.nodes[(size_t)s.a].frozen != now.nodes[(size_t)s.b].frozen && q < old.segments.size()) s.fall = false;
            if (s.fall) now.note_fall(s);
        }
        now.falls.insert(now.falls.end(), open_falls.begin(), open_falls.end());
        now.settles_in = 0.0f;
        for (const Node &n : now.nodes) now.settles_in = std::max(now.settles_in, n.move.end());
        for (const Lake &l : now.lakes) now.settles_in = std::max(now.settles_in, l.move.end());
        for (Pool &p : now.pools) {
            now.settles_in = std::max(now.settles_in, p.move.end());
            if (p.step > 1.5f) p.dug = cut(p.x, p.z) > NOTICED;
        }
        now.sort_into_bins();
    }
};
} // namespace

std::shared_ptr<Domain> Domain::settled(const Field &p_ground, const Field &p_cut, const Domain *p_was, float p_since,
                                        const std::vector<Held> &p_held, const std::vector<Changed> &p_changed) const {
    auto now = std::make_shared<Domain>(*this);
    Settler s(*this, *now, p_was, p_since, p_ground, p_cut, p_changed);
    s.look_round();
    s.find_dug();
    s.settle_lakes();
    s.settle_levels();
    s.follow_rivers();
    s.run_from_lakes();
    s.fill_from_rivers();
    s.keep(p_held);
    s.shut_off();
    if (!s.changed && !(p_was && p_was->settled_over)) return nullptr;
    now->settled_over = true;
    s.finish();
    return now;
}

std::vector<Held> Domain::held(float p_since) const {
    std::vector<Held> out;
    for (const Pool &p : pools) if (p.dug) out.push_back({ p.x, p.z, p.kept ? p.volume : p.holds(p_since), p.at, p.joined ? p.level + std::max(0.0f, p.move.at(p_since)) : 1e9f });
    return out;
}

} // namespace vivid_hydrology
