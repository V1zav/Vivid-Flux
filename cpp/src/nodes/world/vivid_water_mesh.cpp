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
    }
    if (!p_join) return;
    for (int i = 0; i < 6; i++) {
        const int a = first - 7 + i, b = first + i;
        for (int k : { a, b + 1, a + 1, a, b, b + 1 }) s.index.push_back(k); // clockwise from above
    }
}

void add_rivers(Surface &s, const hy::Domain &d) {
    int from = 0;
    for (const int end : d.chain_end) {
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

// Ponds on their own 2 m grid: a sheet over every wet cell and the ring around it, the ground cuts the shore.
void add_pools(Surface &s, const hy::Domain &d) {
    for (const hy::Pool &p : d.pools) {
        std::vector<int> made((size_t)(p.w + 1) * (p.h + 1), -1);
        const auto wet = [&p](int i, int j) { return i >= 0 && j >= 0 && i < p.w && j < p.h && p.wet[(size_t)j * p.w + i]; };
        const auto corner = [&](int i, int j) {
            int &m = made[(size_t)j * (p.w + 1) + i];
            if (m >= 0) return m;
            const Vector3 at(p.x0 - d.x0 + 2.0f * i, p.level, p.z0 - d.z0 + 2.0f * j);
            return m = s.add(at, Vector3(0, 1, 0), Vector2(), p.look, 0.0f, true, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, p.move);
        };
        for (int j = 0; j < p.h; j++) for (int i = 0; i < p.w; i++) {
            if (!wet(i, j) && !wet(i - 1, j) && !wet(i + 1, j) && !wet(i, j - 1) && !wet(i, j + 1)) continue;
            const int v[4] = { corner(i, j), corner(i + 1, j), corner(i + 1, j + 1), corner(i, j + 1) };
            for (int k : { 0, 1, 2, 0, 2, 3 }) s.index.push_back(v[k]);
        }
    }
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
    add_pools(s, p_domain);
    add_rivers(s, p_domain);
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
