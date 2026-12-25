#include "vivid_water_mesh.h"

#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace godot {

namespace {

namespace hy = vivid_hydrology;

struct Surface {
    std::vector<Vector3> v, n;
    std::vector<Vector2> flow, kind;
    std::vector<Color> look;
    std::vector<float> custom, motion;
    std::vector<int32_t> index;

    int add(const Vector3 &p_at, const Vector3 &p_normal, const Vector2 &p_flow, const hy::Look &p_look, float p_edge, bool p_still,
            float p_across, float p_along, float p_fall, float p_rough, float p_wave, const hy::Move &p_move) {
        v.push_back(p_at);
        n.push_back(p_normal);
        flow.push_back(p_flow);
        kind.push_back(Vector2(p_edge, p_still ? 1.0f : 0.0f));
        look.push_back(Color(p_look.r * 2.0f, p_look.g * 2.0f, p_look.b * 2.0f, p_look.clarity));
        for (float f : { p_across, p_along, p_fall, p_rough }) custom.push_back(f);
        for (float f : { p_move.from, p_move.begin, p_move.lasts, p_wave }) motion.push_back(f);
        return (int)v.size() - 1;
    }
};

template <typename Packed, typename T>
Packed pack(const std::vector<T> &p_from) {
    Packed out;
    out.resize((int64_t)p_from.size());
    if (!p_from.empty()) std::memcpy(out.ptrw(), p_from.data(), sizeof(T) * p_from.size());
    return out;
}

constexpr float UNDER_BANK = 1.5f; // the ribbon goes on into the bank, the ground cuts the waterline
constexpr float UNDERLAP = 0.05f;  // a river's end slips under the water it runs into
constexpr int FALL_ROWS = 8;
constexpr float PULL = 9.8f; // for the length of a wave and the look of a fall only

// A row of vertices across the river; joined to the row before it when p_join.
struct Course { float seconds = 0.0f, wave = 0.0f; };

void add_row(Surface &s, const Vector3 &p_centre, const Vector2 &p_way, float p_half, float p_speed, const Course &p_along,
             float p_fall, float p_rough, const hy::Look &p_look, const Vector3 &p_normal, bool p_join, const hy::Move &p_move,
             float p_bulge = 0.0f, const hy::Sheet *p_ground = nullptr) {
    const Vector2 side(-p_way.y, p_way.x); // to the right of the current
    const float wide = p_ground ? p_half : p_half + UNDER_BANK * (1.0f - p_fall);
    const int first = (int)s.v.size();
    for (int k7 = 0; k7 < 7; k7++) {
        const float u = hy::ACROSS[k7];
        Vector3 at = p_centre + Vector3(side.x, 0.0f, side.y) * (u * wide);
        const float bulge = p_bulge * (1.0f - u * u); // the middle of a fall carries more and flies farther
        at += Vector3(p_way.x, 0.0f, p_way.y) * bulge;
        if (p_ground) { // over open ground it lies on it like a skin, thinner to the sides
            const float ground = (*p_ground)[(size_t)k7];
at.y = std::min(p_centre.y + 0.1f, ground + std::max(0.12f, p_centre.y - (*p_ground)[3]) * (1.0f - u * u) - 0.12f * u * u);
        }
        const float k = std::min(1.0f, std::fabs(u) * wide / p_half);
        s.add(at, p_normal, p_way * (p_speed * (1.0f - 0.7f * k * k)), p_look, u, false, u * wide, p_along.seconds, p_fall, p_rough, p_along.wave, p_move);
        if (p_ground) s.kind.back().y = -1.0f; // the shader: this one has no bank to hide its edge in
    }
    if (!p_join) return;
    for (int i = 0; i < 6; i++) {
        const int a = first - 7 + i, b = first + i;
        for (int k : { a, b + 1, a + 1, a, b, b + 1 }) s.index.push_back(k); // clockwise from above
    }
}

// p_open: the streams over open ground, or the rivers in their beds.
void add_rivers(Surface &s, const hy::Domain &d, bool p_open) {
    int from = 0;
    for (const int end : d.chain_end) {
        if ((d.nodes[(size_t)d.segments[(size_t)from].a].sheet >= 0) != p_open) { from = end; continue; }
        bool open = false; // is there a row to go on from
        Course along;
        // A wave that stands still against the current v is 2 pi v^2 / g long.
        const auto pass = [&along](float p_metres, float p_from, float p_to) {
            const float v = std::max(0.3f, 0.5f * (p_from + p_to));
            along.seconds += p_metres / v;
            along.wave += p_metres * PULL / (v * v);
        };
        for (int q = from; q < end; q++) {
            const hy::Segment &g = d.segments[q];
            const hy::Node &a = d.nodes[g.a], &b = d.nodes[g.b];
            const Vector2 pa(a.x - d.x0, a.z - d.z0), pb(b.x - d.x0, b.z - d.z0);
            const float len = std::max(0.01f, (pb - pa).length());
            const Vector2 way = (pb - pa) / len;
            if (!a.runs() && !b.runs()) { open = false; pass(len, a.speed, b.speed); continue; }
            auto turned = [&](int p_other) { // the way at a node, shared by its two segments
                if (p_other < from || p_other >= end) return way;
                const hy::Node &u = d.nodes[d.segments[p_other].a], &v = d.nodes[d.segments[p_other].b];
                const Vector2 w = way + Vector2(v.x - u.x, v.z - u.z).normalized();
                return w.length_squared() > 0.01f ? w.normalized() : way;
            };
            const Vector3 up(0, 1, 0);
            const auto ground = [&d](const hy::Node &p_node) { return p_node.sheet >= 0 ? &d.sheets[(size_t)p_node.sheet] : nullptr; };
            if (!open) {
                add_row(s, Vector3(pa.x, a.level - (q == from ? UNDERLAP : 0.0f), pa.y), q == from ? way : turned(q - 1),
                        a.half, a.speed, along, 0.0f, a.rough, a.look, up, false, a.move, 0.0f, ground(a));
                open = true;
            }
            if (g.fall) {
                // Thrown water: x = v t, y = g t^2 / 2, so the drop goes with the square of the way.
                // The ground behind it runs the same metres as a straight incline, always inside.
                const float drop = a.level - b.level;
                const float reach = std::min(4.4f + 0.05f * drop, (1.0f - hy::LIP) * len);
                const float half = 0.5f * (a.half + b.half) * 0.95f;
                pass(hy::LIP * len, a.speed, a.speed);
                for (int i = 0; i <= FALL_ROWS; i++) {
                    const float f = (float)i / FALL_ROWS;
                    const float x = hy::LIP * len + reach * f;
                    const Vector2 at = pa + way * x;
                    const float steep = 2.0f * drop * f / reach;
                    const float speed = a.speed + std::sqrt(2.0f * PULL * drop) * f;
                    if (i > 0) pass(std::hypot(reach, drop * (2.0f * f - 1.0f / FALL_ROWS)) / FALL_ROWS, speed, speed);
                    const Vector3 normal = Vector3(way.x * steep, 1.0f, way.y * steep).normalized();
                    add_row(s, Vector3(at.x, a.level - drop * f * f, at.y), way, i == 0 ? a.half : half,
                            speed, along, i == 0 ? 0.35f : 1.0f, 1.0f, a.look, normal, true, i < FALL_ROWS / 2 ? a.move : b.move, 0.9f * std::sqrt(f));
                }
                // The pool under it starts a new sheet, flat and white.
                const Vector2 foot = pa + way * (hy::LIP * len + reach * 0.75f);
                add_row(s, Vector3(foot.x, b.level, foot.y), way, b.half, 1.5f, along, 0.0f, 1.0f, b.look, up, false, b.move);
            }
            // Over open ground a steep stretch is white from side to side but stays on the rock.
            const float steep = b.sheet >= 0 ? 0.9f * std::min(1.0f, std::max(0.0f, (a.level - b.level) / len - 0.6f)) : 0.0f;
            pass(g.fall ? std::max(0.0f, (1.0f - hy::LIP) * len - 4.4f) : len, g.fall ? 1.5f : a.speed, b.speed);
            // On a wall the film is measured across it, not upwards, and the ground is only as true as its metre grid.
            const float off_rock = b.sheet >= 0 ? 0.35f * std::min(5.0f, std::max(0.0f, (a.level - b.level) / len - 0.3f)) : 0.0f;
            add_row(s, Vector3(pb.x, b.level + off_rock - (q + 1 == end ? UNDERLAP : 0.0f), pb.y), turned(q + 1), b.half,
                    q + 1 == end ? b.speed * 0.4f : b.speed, along, steep, b.rough, b.look, up, true, b.move, 0.0f, ground(b));
        }
        from = end;
    }
}

void add_lakes(Surface &s, const hy::Domain &d) {
    std::vector<int> made((size_t)hy::NODES * hy::NODES, -1);
    auto corner = [&](int i, int j) {
        const int c = j * hy::NODES + i;
        if (made[c] >= 0) return made[c];
        const hy::Lake &l = d.lakes[(size_t)d.lake[c] - 1];
        const float out = std::max(0.0f, -d.shore[c] - 3.5f); // outside the shore the sheet dives into the ground
        const hy::Water w = d.water_at(d.x0 + i * hy::CELL, d.z0 + j * hy::CELL);
        return made[c] = s.add(Vector3(i * hy::CELL, l.level - out, j * hy::CELL), Vector3(0, 1, 0), Vector2(w.vx, w.vz),
                               l.look, 0.0f, true, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, l.move);
    };
    for (int j = 0; j < hy::GRID; j++) {
        for (int i = 0; i < hy::GRID; i++) {
            const int c = j * hy::NODES + i;
            const int four[4] = { c, c + 1, c + hy::NODES + 1, c + hy::NODES };
            float inside = -1e6f;
            bool whole = true;
            for (int k : four) {
                whole &= d.lake[k] != 0 && d.lake[k] == d.lake[c];
                inside = std::max(inside, d.shore[k]);
            }
            if (!whole || inside < -5.0f || d.lakes[(size_t)d.lake[c] - 1].frozen) continue;
            const int v[4] = { corner(i, j), corner(i + 1, j), corner(i + 1, j + 1), corner(i, j + 1) };
            for (int k : { 0, 1, 2, 0, 2, 3 }) s.index.push_back(v[k]);
        }
    }
}

// Ponds: a sheet over every wet cell and the ring around it, the ground cuts the shore. A pit has its vertices
// where the ground has its samples; while it fills they carry the stream that runs down into it (film).
void add_pools(Surface &s, const hy::Domain &d) {
    for (const hy::Pool &p : d.pools) {
        const bool pit = p.step < 1.5f;
        const int off = pit ? 1 : 0; // corners are samples: one more ring
        const int w = p.w + 1 + off, h = p.h + 1 + off;
        std::vector<int> made((size_t)w * h, -1);
        const auto cell = [&p](int i, int j) { return i >= 0 && j >= 0 && i < p.w && j < p.h ? j * p.w + i : -1; };
        const auto wet = [&](int i, int j) { const int c = cell(i, j); return c >= 0 && p.floor[(size_t)c] < hy::Pool::NONE; };
        const auto film = [&](int i, int j) { const int c = cell(i, j); return c >= 0 && !p.film.empty() ? p.film[(size_t)c] : -hy::Pool::NONE; };
        const auto corner = [&](int i, int j) {
            int &m = made[(size_t)j * w + i];
            if (m >= 0) return m;
            const float half = pit ? -0.5f : 0.0f;
            const Vector3 at(p.x0 - d.x0 + p.step * i + half, p.level, p.z0 - d.z0 + p.step * j + half);
            Vector2 flow;
            float over = 0.0f, comes = 0.0f, rough = 0.0f;
            const float here = pit ? film(i - 1, j - 1) : -hy::Pool::NONE;
            if (here > -hy::Pool::NONE) {
                over = std::min(-0.001f, here - p.level);
                comes = p.arrives[(size_t)cell(i - 1, j - 1)];
                for (const auto &[ox, oz] : { std::pair<int, int>{ 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }) {
                    const float there = film(i - 1 + ox, j - 1 + oz);
                    if (there > -hy::Pool::NONE) flow += Vector2((float)ox, (float)oz) * CLAMP(here - there, -2.0f, 2.0f);
                }
                rough = std::min(0.45f, 0.05f + 0.3f * flow.length());
                flow = flow.normalized() * (1.2f + 1.5f * std::min(1.0f, flow.length()));
            }
            return m = s.add(at, Vector3(0, 1, 0), flow, p.look, 0.0f, true, 0.0f, comes, 0.0f, rough, over, p.move);
        };
        for (int j = 0; j + 1 < h; j++) for (int i = 0; i + 1 < w; i++) {
            if (pit ? !wet(i - 1, j - 1) && !wet(i, j - 1) && !wet(i - 1, j) && !wet(i, j)
                    : !wet(i, j) && !wet(i - 1, j) && !wet(i + 1, j) && !wet(i, j - 1) && !wet(i, j + 1)) continue;
            const int v[4] = { corner(i, j), corner(i + 1, j), corner(i + 1, j + 1), corner(i, j + 1) };
            for (int k : { 0, 1, 2, 0, 2, 3 }) s.index.push_back(v[k]);
        }
    }
}

// OPEN-WAY: takes the triangles from p_from on out of the squares of dug ground (Domain::shut). A large one is
// halved along its longest side until its pieces are smaller than a wall is thick.
void cut_out(Surface &s, const hy::Domain &d, size_t p_from) {
    if (d.dug_tile.empty()) return;
    const auto beyond = [&d](float x, float z) { // no lake was here before: the sheet only runs on under the bank
        const int i = CLAMP((int)(x / hy::CELL), 0, hy::GRID - 1), j = CLAMP((int)(z / hy::CELL), 0, hy::GRID - 1);
        const size_t c = (size_t)j * hy::NODES + i;
        if (!d.lake[c] || !d.lake[c + 1] || !d.lake[c + hy::NODES] || !d.lake[c + hy::NODES + 1]) return true;
        const float u = x / hy::CELL - i, v = z / hy::CELL - j;
        return Math::lerp(Math::lerp(d.shore[c], d.shore[c + 1], u), Math::lerp(d.shore[c + hy::NODES], d.shore[c + hy::NODES + 1], u), v) < 0.0f;
    };
    const auto closed = [&](float x, float z, bool p_lake) { // the square of four samples a point lies in: one is dug
        const float i = std::floor(x), j = std::floor(z);
        bool any = false;
        for (const float oj : { 0.0f, 1.0f }) for (const float oi : { 0.0f, 1.0f }) any |= d.shut(d.x0 + i + oi, d.z0 + j + oj);
        if (any && p_lake && beyond(x, z)) return true;
        return any && d.shut(d.x0 + std::floor(x + 0.5f), d.z0 + std::floor(z + 0.5f));
    };
    const auto near = [&d](const Vector3 &a, const Vector3 &b, const Vector3 &c) {
        const int T = hy::Domain::TILE, N = hy::Domain::TILES;
        const int i0 = CLAMP((int)(MIN(a.x, MIN(b.x, c.x)) - 1.0f) / T, 0, N - 1), i1 = CLAMP((int)(MAX(a.x, MAX(b.x, c.x)) + 1.0f) / T, 0, N - 1);
        const int j0 = CLAMP((int)(MIN(a.z, MIN(b.z, c.z)) - 1.0f) / T, 0, N - 1), j1 = CLAMP((int)(MAX(a.z, MAX(b.z, c.z)) + 1.0f) / T, 0, N - 1);
        for (int j = j0; j <= j1; j++) for (int i = i0; i <= i1; i++) if (d.dug_tile[(size_t)j * N + i] >= 0) return true;
        return false;
    };
    const auto middle = [&s](int a, int b) {
        s.v.push_back((s.v[(size_t)a] + s.v[(size_t)b]) * 0.5f);
        s.n.push_back((s.n[(size_t)a] + s.n[(size_t)b]).normalized());
        s.flow.push_back((s.flow[(size_t)a] + s.flow[(size_t)b]) * 0.5f);
        s.kind.push_back((s.kind[(size_t)a] + s.kind[(size_t)b]) * 0.5f);
        s.look.push_back(s.look[(size_t)a].lerp(s.look[(size_t)b], 0.5f));
        for (int k = 0; k < 4; k++) {
            const float custom = 0.5f * (s.custom[(size_t)a * 4 + k] + s.custom[(size_t)b * 4 + k]), motion = 0.5f * (s.motion[(size_t)a * 4 + k] + s.motion[(size_t)b * 4 + k]);
            s.custom.push_back(custom);
            s.motion.push_back(motion);
        }
        return (int)s.v.size() - 1;
    };
    struct Triangle { int a, b, c; };
    std::vector<Triangle> work;
    std::vector<int32_t> kept(s.index.begin(), s.index.begin() + (ptrdiff_t)p_from);
    std::unordered_map<uint64_t, int> halves; // an edge is halved once for both its triangles
    for (size_t t = p_from; t + 2 < s.index.size(); t += 3) work.push_back({ s.index[t], s.index[t + 1], s.index[t + 2] });
    while (!work.empty()) {
        const Triangle t = work.back();
        work.pop_back();
        const Vector3 a = s.v[(size_t)t.a], b = s.v[(size_t)t.b], c = s.v[(size_t)t.c];
        const auto keep = [&] { for (const int k : { t.a, t.b, t.c }) kept.push_back(k); };
        if (!near(a, b, c)) { keep(); continue; }
        const auto side = [](const Vector3 &p, const Vector3 &q) { return (p.x - q.x) * (p.x - q.x) + (p.z - q.z) * (p.z - q.z); };
        const float ab = side(a, b), bc = side(b, c), ca = side(c, a);
        if (MAX(ab, MAX(bc, ca)) < 0.6f) {
            const Vector3 m = (a + b + c) / 3.0f;
            if (!closed(m.x, m.z, s.kind[(size_t)t.a].y > 0.5f)) keep();
            continue;
        }
        const auto half = [&](int p, int q) {
            const uint64_t key = ((uint64_t)(uint32_t)MIN(p, q) << 32) | (uint32_t)MAX(p, q);
            const auto f = halves.find(key);
            if (f != halves.end()) return f->second;
            return halves[key] = middle(p, q);
        };
        if (ab >= bc && ab >= ca) { const int m = half(t.a, t.b); work.push_back({ t.a, m, t.c }); work.push_back({ m, t.b, t.c }); }
        else if (bc >= ca) { const int m = half(t.b, t.c); work.push_back({ t.a, t.b, m }); work.push_back({ t.a, m, t.c }); }
        else { const int m = half(t.c, t.a); work.push_back({ t.a, t.b, m }); work.push_back({ m, t.b, t.c }); }
    }
    s.index.swap(kept);
}

// Gradient noise on a torus of p_period cells.
float wrapped(float x, float y, int p_period, uint32_t p_seed) {
    const int ix = (int)std::floor(x), iy = (int)std::floor(y);
    const float u = x - ix, v = y - iy;
    auto g = [&](int ox, int oy) {
        uint32_t h = (uint32_t)(((ix + ox) % p_period + p_period) % p_period) * 0x85EBCA77u ^
                     (uint32_t)(((iy + oy) % p_period + p_period) % p_period) * 0xC2B2AE3Du ^ p_seed * 0x9E3779B1u;
        h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
        const float a = (float)(h >> 8) * (6.2831853f / 16777216.0f);
        return std::cos(a) * (u - ox) + std::sin(a) * (v - oy);
    };
    const float su = u * u * u * (u * (u * 6 - 15) + 10), sv = v * v * v * (v * (v * 6 - 15) + 10);
    const float a = g(0, 0) + (g(1, 0) - g(0, 0)) * su, b = g(0, 1) + (g(1, 1) - g(0, 1)) * su;
    return 1.5f * (a + (b - a) * sv);
}

} // namespace

Ref<ArrayMesh> build_water_mesh(const vivid_hydrology::Domain &p_domain) {
    Surface s;
    add_lakes(s, p_domain);
    add_rivers(s, p_domain, false);
    cut_out(s, p_domain, 0);
    add_pools(s, p_domain);
    add_rivers(s, p_domain, true);
    if (s.index.empty()) return Ref<ArrayMesh>();
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = pack<PackedVector3Array>(s.v);
    arrays[Mesh::ARRAY_NORMAL] = pack<PackedVector3Array>(s.n);
    arrays[Mesh::ARRAY_TEX_UV] = pack<PackedVector2Array>(s.flow);
    arrays[Mesh::ARRAY_TEX_UV2] = pack<PackedVector2Array>(s.kind);
    arrays[Mesh::ARRAY_COLOR] = pack<PackedColorArray>(s.look);
    arrays[Mesh::ARRAY_CUSTOM0] = pack<PackedFloat32Array>(s.custom);
    arrays[Mesh::ARRAY_CUSTOM1] = pack<PackedFloat32Array>(s.motion);
    arrays[Mesh::ARRAY_INDEX] = pack<PackedInt32Array>(s.index);
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, TypedArray<Array>(), Dictionary(),
                                  ((uint64_t)Mesh::ARRAY_CUSTOM_RGBA_FLOAT << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
                                      ((uint64_t)Mesh::ARRAY_CUSTOM_RGBA_FLOAT << Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT));
    return mesh;
}

Ref<Image> bake_ripples(int p_size) {
    std::vector<float> h((size_t)p_size * p_size);
    for (int y = 0; y < p_size; y++) {
        for (int x = 0; x < p_size; x++) {
            const float u = (float)x / p_size, v = (float)y / p_size;
            float sum = 0.0f, amp = 0.5f;
            for (int o = 0, p = 5; o < 4; o++, p *= 2, amp *= 0.5f) {
                const float n = wrapped(u * p, v * p, p, 40u + o);
                sum += amp * (1.0f - 2.0f * std::fabs(n)); // crests are sharper than troughs
            }
            h[(size_t)y * p_size + x] = sum;
        }
    }
    PackedByteArray bytes;
    bytes.resize((int64_t)p_size * p_size * 4);
    uint8_t *b = bytes.ptrw();
    auto at = [&](int x, int y) { return h[(size_t)((y + p_size) % p_size) * p_size + (x + p_size) % p_size]; };
    auto byte = [](float f) { return (uint8_t)std::min(255.0f, std::max(0.0f, f * 255.0f + 0.5f)); };
    for (int y = 0; y < p_size; y++) {
        for (int x = 0; x < p_size; x++) {
            uint8_t *o = b + ((size_t)y * p_size + x) * 4;
            const float k = (float)p_size / 256.0f * 6.0f;
            o[0] = byte(0.5f - 0.5f * k * (at(x + 1, y) - at(x - 1, y)));
            o[1] = byte(0.5f - 0.5f * k * (at(x, y + 1) - at(x, y - 1)));
            o[2] = byte(0.5f + 0.5f * at(x, y));
            const float u = (float)x / p_size, v = (float)y / p_size; // foam: a net of bubbles
            const float cells = std::fabs(wrapped(u * 9, v * 9, 9, 71u)) + 0.6f * std::fabs(wrapped(u * 21, v * 21, 21, 72u)) + 0.35f * std::fabs(wrapped(u * 43, v * 43, 43, 73u));
            o[3] = byte(1.0f - 1.5f * cells);
        }
    }
    Ref<Image> image = Image::create_from_data(p_size, p_size, false, Image::FORMAT_RGBA8, bytes);
    image->generate_mipmaps();
    return image;
}

Ref<Image> bake_hollows(int p_size) {
    std::vector<float> h((size_t)p_size * p_size);
    for (int y = 0; y < p_size; y++) {
        for (int x = 0; x < p_size; x++) {
            const float u = (float)x / p_size, v = (float)y / p_size;
            h[(size_t)y * p_size + x] = wrapped(u * 6, v * 6, 6, 91u) + 0.45f * wrapped(u * 15, v * 15, 15, 92u) + 0.2f * wrapped(u * 34, v * 34, 34, 93u);
        }
    }
    // Rank instead of value: a flood of 0.2 covers exactly a fifth of the flat ground.
    std::vector<float> order = h;
    std::sort(order.begin(), order.end());
    PackedByteArray bytes;
    bytes.resize((int64_t)p_size * p_size);
    uint8_t *b = bytes.ptrw();
    for (size_t i = 0; i < h.size(); i++)
        b[i] = (uint8_t)(255.0 * (double)(std::lower_bound(order.begin(), order.end(), h[i]) - order.begin()) / (double)h.size());
    Ref<Image> image = Image::create_from_data(p_size, p_size, false, Image::FORMAT_R8, bytes);
    image->generate_mipmaps();
    return image;
}

} // namespace godot
