#include "vivid_debris.h"
#include "vivid_sparse_voxel_chunk.h"
#include "vivid_surface_nets_mesher.h"
#include "vivid_terrain_chunk.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/physics_material.hpp>
#include <godot_cpp/classes/physics_server3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/world3d.hpp>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <queue>
#include <unordered_map>

using namespace godot;

namespace {

constexpr int64_t MAX_GRID = 24000000;  // samples of one piece's mesh grid (~100 MB)
constexpr size_t MAX_COLUMNS = 40000;   // a "piece" wider than this is the world itself
constexpr int MAX_SNAPSHOT_CHUNKS = 128;

int64_t key_of(int x, int z) { return ((int64_t)x << 32) | (uint32_t)z; }
constexpr int CLEAR = 3; // samples of air kept around a piece in its grid

int floor_div(int a, int b) { return (int)std::floor((double)a / (double)b); }

template <typename Packed, typename T>
Packed pack(const std::vector<T> &p_from) {
    Packed out;
    out.resize((int64_t)p_from.size());
    if (!p_from.empty()) std::memcpy(out.ptrw(), p_from.data(), sizeof(T) * p_from.size());
    return out;
}

// Support points of a cloud in fixed directions: a hull of at most 42 points, whatever the cloud.
// A cloud with no thickness (a lone sheet of triangles) is given some.
PackedVector3Array hull_points(const std::vector<Vector3> &p_cloud) {
    static const std::vector<Vector3> DIRS = [] {
        std::vector<Vector3> d;
        for (int i = 0; i < 42; i++) { // golden spiral
            const float y = 1.0f - 2.0f * ((float)i + 0.5f) / 42.0f, r = std::sqrt(1.0f - y * y), a = 2.39996323f * (float)i;
            d.push_back(Vector3(std::cos(a) * r, y, std::sin(a) * r));
        }
        return d;
    }();
    std::vector<Vector3> out;
    float thin = 1e9f;
    Vector3 thin_dir(0, 1, 0);
    for (const Vector3 &d : DIRS) {
        float best = -1e9f, least = 1e9f;
        const Vector3 *who = nullptr;
        for (const Vector3 &p : p_cloud) {
            const float s = p.dot(d);
            if (s > best) { best = s; who = &p; }
            least = std::min(least, s);
        }
        if (best - least < thin) { thin = best - least; thin_dir = d; }
        if (who && std::find(out.begin(), out.end(), *who) == out.end()) out.push_back(*who);
    }
    if (thin < 0.2f) {
        const size_t n = out.size();
        for (size_t i = 0; i < n; i++) out.push_back(out[i] + thin_dir * 0.3f);
    }
    return pack<PackedVector3Array>(out);
}

} // namespace

struct VividDebris::Task {
    struct Chunk {
        PackedFloat32Array heights;
        VividVoxelEdits edits;
    };
    uint64_t manager_id = 0;
    Ref<VividBiomeData> biome;
    int chunk_size = 32;
    float sharpness = 0.6f;
    std::vector<Region> regions;
    std::map<std::pair<int, int>, std::unique_ptr<Chunk>> chunks;
    VividGroundSpec specs[VividGroundMaterial::KIND_COUNT];

    const Chunk *chunk_at(int x, int z) const {
        const auto it = chunks.find({ floor_div(x, chunk_size), floor_div(z, chunk_size) });
        return it == chunks.end() ? nullptr : it->second.get();
    }
    float height(int x, int z) const {
        if (const Chunk *c = chunk_at(x, z)) {
            const int lx = x - floor_div(x, chunk_size) * chunk_size, lz = z - floor_div(z, chunk_size) * chunk_size;
            return c->heights.ptr()[lz * (chunk_size + 1) + lx];
        }
        return biome->calculate_height((float)x, (float)z);
    }
    // Solid runs of one column, bottom one first (y0 = INT_MIN: it goes down to bedrock).
    void solids(int x, int z, std::vector<std::pair<int, int>> &r_out) const {
        r_out.clear();
        const float h = height(x, z);
        const int top = (int)std::floor(h);
        // Only the top voxel_max_depth metres carry cave noise; below them the ground is whole.
        const int depth = biome->get_voxel_max_depth() + 1;
        float d[64];
        const int n = std::min(depth, 64);
        biome->fill_density_column(h, (float)x, (float)z, (float)(top - n + 1), 1.0f, n, 1, d);
        r_out.emplace_back(INT_MIN, top - n);
        for (int i = 0; i < n; i++) {
            const int y = top - n + 1 + i;
            if (d[i] < 0.0f) continue;
            if (r_out.back().second == y - 1) r_out.back().second = y;
            else r_out.emplace_back(y, y);
        }
        if (const Chunk *c = chunk_at(x, z)) c->edits.cut_column(x, z, r_out);
    }
    // Top of the ground as it is now.
    float ground(int x, int z) const {
        const Chunk *c = chunk_at(x, z);
        const float h = height(x, z);
        return c ? c->edits.carve_height((float)x, (float)z, h) : h;
    }
};

struct VividDebris::StrikeTask {
    uint64_t manager_id = 0, body_id = 0;
    Ref<VividBiomeData> biome;
    float sharpness = 0.6f, unit_mass = 1000.0f;
    Vector3 centre;
    VividGroundSpec spec;
    std::shared_ptr<const Solid> solid;
    std::shared_ptr<const VividVoxelEdits> marks;
    std::vector<Hit> hits;
};

struct VividDebris::StampTask {
    Task land; // a snapshot, not a search
    uint64_t body_id = 0;
    bool merge = false;
    float depth = 0.0f;
    std::shared_ptr<const Solid> solid;
    Transform3D at; // lattice of the solid -> world
};

// ===== WORKER =====

void VividDebris::_build_piece(const Task &p_task, Built &r_piece) {
    int lo[3] = { INT_MAX, INT_MAX, INT_MAX }, hi[3] = { INT_MIN, INT_MIN, INT_MIN };
    double mass = 0.0;
    int64_t samples = 0;
    int64_t of_kind[VividGroundMaterial::KIND_COUNT] = {};
    for (const VividVoxelEdits::Run &r : r_piece.runs) {
        lo[0] = std::min(lo[0], r.x); hi[0] = std::max(hi[0], r.x);
        lo[1] = std::min(lo[1], r.y0); hi[1] = std::max(hi[1], r.y1);
        lo[2] = std::min(lo[2], r.z); hi[2] = std::max(hi[2], r.z);
    }
    for (const VividVoxelEdits::Run &r : r_piece.runs) {
        const int n = r.y1 - r.y0 + 1;
        const float mid = 0.5f * (float)(r.y0 + r.y1);
        const int kind = p_task.biome->ground_kind_at((float)r.x, (float)r.z, p_task.height(r.x, r.z) - mid);
        of_kind[kind] += n;
        mass += (double)n * p_task.specs[kind].density;
        samples += n;
    }
    r_piece.unit_mass = (float)(mass / (double)samples);
    r_piece.spec = p_task.specs[std::max_element(of_kind, of_kind + VividGroundMaterial::KIND_COUNT) - of_kind];

    // The real density around the piece, with everything that is not the piece turned to air.
    auto solid = std::make_shared<Solid>();
    const int sx = std::max(hi[0] - lo[0], hi[2] - lo[2]) + 1 + 2 * CLEAR, sy = hi[1] - lo[1] + 1 + 2 * CLEAR;
    if ((int64_t)sx * sx * sy > MAX_GRID) return; // too big for a body: rubble
    const int ox = lo[0] - CLEAR, oy = lo[1] - CLEAR, oz = lo[2] - CLEAR;
    solid->sx = sx; solid->sy = sy; solid->ox = ox; solid->oy = oy; solid->oz = oz;
    std::vector<float> &d = solid->d;
    d.resize((size_t)sx * sx * sy);
    for (int z = 0; z < sx; z++)
        for (int x = 0; x < sx; x++)
            p_task.biome->fill_density_column(p_task.height(ox + x, oz + z), (float)(ox + x), (float)(oz + z),
                                              (float)oy, 1.0f, sy, sx, &d[(size_t)z * sy * sx + x]);
    auto marks = std::make_shared<VividVoxelEdits>();
    VividEditBounds box;
    box.min_voxel = Vector3i(ox, oy, oz);
    box.max_voxel = Vector3i(ox + sx, oy + sy, oz + sx);
    box.valid = true;
    for (const auto &c : p_task.chunks) {
        c.second->edits.apply_to_grid(d.data(), sx, sy, Vector3((float)ox, (float)oy, (float)oz), 1.0f);
        marks->add_brushes_from(c.second->edits, box);
    }
    marks->keep_newest(MAX_MARKS);
    std::vector<uint8_t> mine(d.size(), 0);
    for (const VividVoxelEdits::Run &r : r_piece.runs)
        for (int y = r.y0; y <= r.y1; y++) mine[solid->at(r.x - ox, y - oy, r.z - oz)] = 1;
    // CLEAN-CUT: how far it can come straight down before it touches what it was cut from.
    float drop = 1e9f;
    for (const VividVoxelEdits::Run &r : r_piece.runs) {
        int y = r.y0 - oy - 1;
        const size_t foot = solid->at(r.x - ox, y + 1, r.z - oz);
        const float under = d[foot - sx], bottom = (float)(y + 1) - (under < 0.0f ? std::max(d[foot], 0.0f) / (std::max(d[foot], 0.0f) - under) : 0.0f);
        while (y >= 0 && d[solid->at(r.x - ox, y, r.z - oz)] < 0.0f) y--;
        if (y < 0) { drop = std::min(drop, bottom); continue; }
        const size_t top = solid->at(r.x - ox, y, r.z - oz);
        if (mine[top]) continue; // stands over a part of itself
        const float over = d[top + sx];
        drop = std::min(drop, bottom - ((float)y + (over < 0.0f ? d[top] / (d[top] - over) : 1.0f)));
    }
    r_piece.drop = drop < 1e8f ? std::max(0.0f, drop - 0.03f) : 0.0f;
    _keep_part(*solid, mine);
    r_piece.solid = solid;
    r_piece.marks = marks;
    _finish_piece(p_task.biome.ptr(), p_task.sharpness, r_piece);
}

// Mesh, colliders and mass of a piece out of its grid.
void VividDebris::_finish_piece(const VividBiomeData *p_biome, float p_sharpness, Built &r_piece) {
    const Solid &g = *r_piece.solid;
    const int sx = g.sx, sy = g.sy;
    Vector3 sum;
    int64_t samples = 0;
    int far_x = 0, far_z = 0;
    for (int z = 0; z < sx; z++)
        for (int y = 0; y < sy; y++)
            for (int x = 0; x < sx; x++)
                if (g.d[g.at(x, y, z)] >= 0.0f) { sum += Vector3((float)x, (float)y, (float)z); samples++; far_x = std::max(far_x, x); far_z = std::max(far_z, z); }
    if (samples == 0) return;
    const Vector3 origin((float)g.ox, (float)g.oy, (float)g.oz);
    r_piece.samples = (int)samples;
    r_piece.mass = (float)samples * r_piece.unit_mass;
    r_piece.centre = origin + sum / (float)samples;

    VividSurfaceNetsMesher::MeshData mesh = VividSurfaceNetsMesher::generate_mesh(
        g.d.data(), sx, sx - 1, 1, origin.y, sy, p_sharpness, 0, 0);
    const int count = mesh.vertices.size();
    if (count == 0) return;
    r_piece.colors = p_biome->cover_colors(mesh.vertices, origin.x, origin.z);
    r_piece.normals = mesh.normals;
    r_piece.indices = mesh.indices;
    std::vector<Vector3> verts((size_t)count);
    std::vector<Vector2> cut((size_t)count);
    std::vector<float> rest((size_t)count * 3);
    const Vector3 *v = mesh.vertices.ptr();
    for (int i = 0; i < count; i++) {
        const Vector3 w(v[i].x + origin.x, v[i].y, v[i].z + origin.z);
        const float t = r_piece.marks->cut_time_at(w);
        cut[(size_t)i] = t < 0.0f ? Vector2() : Vector2(1.0f, t);
        verts[(size_t)i] = w - r_piece.centre;
        rest[(size_t)i * 3] = w.x; rest[(size_t)i * 3 + 1] = w.y; rest[(size_t)i * 3 + 2] = w.z;
    }

    // One hull per vertical block of the piece (at most 4 x 4): a felled hill keeps its outline.
    const float cell = std::max(4.0f, (float)(std::max(far_x, far_z) - CLEAR + 1) / 4.0f);
    std::map<std::pair<int, int>, std::vector<Vector3>> blocks;
    const int32_t *idx = mesh.indices.ptr();
    for (int t = 0; t + 2 < (int)mesh.indices.size(); t += 3) {
        const Vector3 &a = verts[(size_t)idx[t]], &b = verts[(size_t)idx[t + 1]], &c = verts[(size_t)idx[t + 2]];
        const Vector3 m = (a + b + c) / 3.0f + r_piece.centre - origin;
        std::vector<Vector3> &block = blocks[{ std::clamp((int)((m.x - CLEAR) / cell), 0, 3), std::clamp((int)((m.z - CLEAR) / cell), 0, 3) }];
        block.push_back(a); block.push_back(b); block.push_back(c);
    }
    for (const auto &b : blocks) {
        r_piece.hulls.push_back(hull_points(b.second));
        if (r_piece.samples >= SMALL_SAMPLES) r_piece.faces.push_back(pack<PackedVector3Array>(b.second));
    }
    r_piece.vertices = pack<PackedVector3Array>(verts);
    r_piece.cut = pack<PackedVector2Array>(cut);
    r_piece.rest = pack<PackedFloat32Array>(rest);
}

// Everything but the marked samples becomes air. Where a piece ends inside solid ground its face
// goes half way to the next sample: two pieces parted there touch and do not overlap.
void VividDebris::_keep_part(Solid &r_solid, const std::vector<uint8_t> &p_mine) {
    std::vector<float> &d = r_solid.d;
    const std::vector<float> was = d;
    const int sx = r_solid.sx, sy = r_solid.sy;
    const ptrdiff_t steps[6] = { 1, -1, sx, -sx, (ptrdiff_t)sx * sy, -(ptrdiff_t)sx * sy };
    for (int z = 0; z < sx; z++)
        for (int y = 0; y < sy; y++)
            for (int x = 0; x < sx; x++) {
                const size_t i = r_solid.at(x, y, z);
                if (!p_mine[i]) { if (was[i] >= 0.0f) d[i] = -0.5f; continue; }
                d[i] = std::max(d[i], 0.02f);
                if (x == 0 || y == 0 || z == 0 || x == sx - 1 || y == sy - 1 || z == sx - 1) continue;
                for (const ptrdiff_t step : steps) {
                    const size_t n = (size_t)((ptrdiff_t)i + step);
                    if (!p_mine[n] && was[n] >= 0.0f) { d[i] = std::min(d[i], 0.48f); break; }
                }
            }
}

// Shards around every blow: cells of jittered seeds, never more than there may be bodies.
void VividDebris::_crack(const Solid &g, const StrikeTask &p_task, const std::vector<Hit> &p_hits, bool p_changed, std::vector<int32_t> &label) {
    const int sx = g.sx, sy = g.sy;
    const Vector3 origin((float)g.ox, (float)g.oy, (float)g.oz);
    label.assign(g.d.size(), 0);
    if (p_changed && p_task.spec.shard_size > 0.0f) {
        int32_t base = 1;
        for (const Hit &h : p_hits) {
            if (h.shape != VividTerrainManager::BRUSH_SPHERE) continue;
            const float reach = h.extents.x * 2.2f;
            const Vector3 c = h.centre - origin;
            const int x0 = std::max(1, (int)std::floor(c.x - reach)), x1 = std::min(sx - 2, (int)std::ceil(c.x + reach));
            const int y0 = std::max(1, (int)std::floor(c.y - reach)), y1 = std::min(sy - 2, (int)std::ceil(c.y + reach));
            const int z0 = std::max(1, (int)std::floor(c.z - reach)), z1 = std::min(sx - 2, (int)std::ceil(c.z + reach));
            int64_t inside = 0;
            for (int pass = 0; pass < 2; pass++) {
                // Never more shards than there may be bodies.
                const float cell = std::max(p_task.spec.shard_size, std::cbrt((float)inside / (0.7f * (float)MAX_NEW_PIECES)));
                const int across = (int)std::ceil(2.0f * reach / cell) + 4;
                for (int z = z0; z <= z1; z++)
                    for (int y = y0; y <= y1; y++)
                        for (int x = x0; x <= x1; x++) {
                            const Vector3 q = Vector3((float)x, (float)y, (float)z) - c;
                            if (g.d[g.at(x, y, z)] < 0.0f || q.length_squared() > reach * reach) continue;
                            if (pass == 0) { inside++; continue; }
                            const int bx = (int)std::floor(q.x / cell), by = (int)std::floor(q.y / cell), bz = (int)std::floor(q.z / cell);
                            float best = 1e9f;
                            for (int k = 0; k < 27; k++) { // nearest of the jittered seeds
                                const int ix = bx + k % 3 - 1, iy = by + (k / 3) % 3 - 1, iz = bz + k / 9 - 1;
                                uint32_t n = (uint32_t)(ix * 73856093) ^ (uint32_t)(iy * 19349663) ^ (uint32_t)(iz * 83492791) ^ (uint32_t)(base * 7919);
                                n = (n ^ (n >> 13)) * 1274126177u;
                                const Vector3 seed(((float)ix + (float)(n & 255) / 255.0f) * cell, ((float)iy + (float)((n >> 8) & 255) / 255.0f) * cell,
                                                   ((float)iz + (float)((n >> 16) & 255) / 255.0f) * cell);
                                const float far = seed.distance_squared_to(q);
                                if (far >= best) continue;
                                best = far;
                                label[g.at(x, y, z)] = base + ((iz + across / 2) * across + iy + across / 2) * across + ix + across / 2;
                            }
                        }
                if (pass == 1) base += across * across * across;
            }
        }
    }
}

// PIECE-VOXELS: brushes on a piece. Its grid minus the brushes, cracked where a blow landed, then
// every connected part is a piece of its own.
void VividDebris::_strike(void *p_userdata) {
    std::unique_ptr<StrikeTask, void (*)(StrikeTask *)> t(static_cast<StrikeTask *>(p_userdata), [](StrikeTask *p) { memdelete(p); });
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (!mgr) return; // only after the barrier drained; see _voxelize_chunk_task
    Struck out;
    out.body_id = t->body_id;
    out.centre = t->centre;
    out.hits = t->hits;

    Solid g = *t->solid;
    const int sx = g.sx, sy = g.sy;
    const Vector3 origin((float)g.ox, (float)g.oy, (float)g.oz);
    // PART: a thin blade takes nothing out of a loose piece, it parts it along its middle. Eating
    // the width of the slit made thin pieces disappear under a few cuts.
    struct Blade { Vector3 centre, half; Basis inv; int axis; double time; };
    std::vector<Blade> blades;
    std::vector<Hit> eating;
    for (const Hit &h : t->hits) {
        const int axis = h.extents.min_axis_index();
        const float next = std::min(h.extents[(axis + 1) % 3], h.extents[(axis + 2) % 3]);
        if (h.shape == VividTerrainManager::BRUSH_BOX && h.extents[axis] <= 1.5f && next >= 3.0f * h.extents[axis] && blades.size() < 15)
            blades.push_back({ h.centre - origin, h.extents, h.basis.inverse(), axis, h.time });
        else eating.push_back(h);
    }
    static constexpr float CLOSE = 2.5f; // metres from the plane that decide whether a blade went through
    // Where a sample lies: 0 away from the blade, 1 and 2 its two sides. r_far: signed distance.
    const auto side_of = [](const Blade &b, const Vector3 &p, float &r_far) {
        const Vector3 l = b.inv.xform(p - b.centre);
        r_far = l[b.axis];
        for (int k = 0; k < 3; k++) if (k != b.axis && std::abs(l[k]) > b.half[k]) return 0;
        return std::abs(r_far) > CLOSE ? 0 : (r_far >= 0.0f ? 1 : 2);
    };

    const std::vector<float> was = g.d;
    std::vector<uint32_t> sides;
    std::vector<int32_t> owner; // part a sample belongs to, -1 = none
    std::vector<std::vector<uint32_t>> parts;
    const ptrdiff_t steps[6] = { 1, -1, sx, -sx, (ptrdiff_t)sx * sy, -(ptrdiff_t)sx * sy };
    const auto parted = [&](size_t a, size_t b) { // a blade between two neighbours
        const uint32_t x = sides[a] ^ sides[b];
        for (size_t k = 0; k < blades.size(); k++)
            if (((x >> (2 * k)) & 3u) == 3u) return true; // 1 against 2
        return false;
    };
    std::vector<int32_t> label; // which shard a sample belongs to; 0 = whole
    for (bool again = true; again && !mgr->shutting_down.load();) {
        again = false;
        g.d = was;
        VividVoxelEdits brush;
        for (const Hit &h : eating) {
            if (h.shape == VividTerrainManager::BRUSH_BOX) brush.carve_box(h.centre, h.extents, h.basis, VividEditBounds(), h.time);
            else brush.carve_sphere(h.centre, h.extents.x, VividEditBounds(), h.time);
        }
        brush.apply_to_grid(g.d.data(), sx, sy, origin, 1.0f);
        out.changed = false;
        for (size_t i = 0; i < was.size() && !out.changed; i++) out.changed = was[i] >= 0.0f && g.d[i] < 0.0f;
        sides.assign(g.d.size(), 0u);
        for (size_t k = 0; k < blades.size(); k++)
            for (int z = 0; z < sx; z++)
                for (int y = 0; y < sy; y++)
                    for (int x = 0; x < sx; x++) {
                        const size_t i = g.at(x, y, z);
                        float far;
                        if (g.d[i] >= 0.0f) sides[i] |= (uint32_t)side_of(blades[k], Vector3((float)x, (float)y, (float)z), far) << (2 * k);
                    }
        _crack(g, *t, eating, out.changed, label);

        owner.assign(g.d.size(), -1);
        parts.clear();
        for (size_t i = 0; i < g.d.size() && !mgr->shutting_down.load(); i++) {
            if (owner[i] >= 0 || g.d[i] < 0.0f) continue;
            const int32_t id = (int32_t)parts.size();
            std::vector<uint32_t> part(1, (uint32_t)i);
            owner[i] = id;
            uint32_t touched = 0;
            for (size_t k = 0; k < part.size(); k++) {
                touched |= sides[part[k]];
                for (const ptrdiff_t step : steps) { // the grid's rim is air: never out of bounds
                    const size_t n = (size_t)((ptrdiff_t)part[k] + step);
                    if (owner[n] >= 0 || g.d[n] < 0.0f || label[n] != label[i] || parted(part[k], n)) continue;
                    owner[n] = id;
                    part.push_back((uint32_t)n);
                }
            }
            parts.push_back(std::move(part));
            for (size_t k = blades.size(); k-- > 0;) {
                if (((touched >> (2 * k)) & 3u) != 3u) continue;
                // It did not go all the way through: that is a slit, and a slit has a width.
                const Blade b = blades[k];
                Hit h;
                h.shape = VividTerrainManager::BRUSH_BOX;
                h.centre = b.centre + origin; h.extents = b.half; h.basis = b.inv.inverse(); h.time = b.time;
                eating.push_back(h);
                blades.erase(blades.begin() + (ptrdiff_t)k);
                again = true;
                break;
            }
            if (again) break;
        }
    }
    out.changed = out.changed || parts.size() > 1;

    auto marks = std::make_shared<VividVoxelEdits>();
    marks->copy_from(*t->marks);
    for (const Hit &h : eating) {
        if (h.shape == VividTerrainManager::BRUSH_BOX) marks->carve_box(h.centre, h.extents, h.basis, VividEditBounds(), h.time);
        else marks->carve_sphere(h.centre, h.extents.x, VividEditBounds(), h.time);
    }
    for (const Blade &b : blades) {
        Vector3 thin = b.half;
        thin[b.axis] = 0.1f;
        marks->carve_box(b.centre + origin, thin, b.inv.inverse(), VividEditBounds(), b.time);
    }
    marks->keep_newest(MAX_MARKS);

    if (out.changed) {
        // What is too small for a body of its own stays with a neighbour it touches.
        std::vector<int32_t> order(parts.size());
        for (size_t i = 0; i < order.size(); i++) order[i] = (int32_t)i;
        std::sort(order.begin(), order.end(), [&](int32_t a, int32_t b) { return parts[(size_t)a].size() < parts[(size_t)b].size(); });
        size_t alive = parts.size();
        for (const int32_t id : order) {
            std::vector<uint32_t> &part = parts[(size_t)id];
            if (part.size() >= 12 && alive <= (size_t)MAX_NEW_PIECES) break;
            int32_t to = -1;
            for (size_t k = 0; k < part.size() && to < 0; k++)
                for (const ptrdiff_t step : steps) {
                    const size_t n = (size_t)((ptrdiff_t)part[k] + step);
                    if (owner[n] >= 0 && owner[n] != id && !parted(part[k], n)) { to = owner[n]; break; }
                }
            alive--;
            if (to < 0) { if (part.size() < (size_t)CRUMB_SAMPLES) part.clear(); continue; }
            for (const uint32_t i : part) { owner[i] = to; parts[(size_t)to].push_back(i); }
            part.clear();
        }
        parts.erase(std::remove_if(parts.begin(), parts.end(), [](const auto &p) { return p.empty(); }), parts.end());
        std::sort(parts.begin(), parts.end(), [](const auto &a, const auto &b) { return a.size() > b.size(); });
        if (parts.size() > (size_t)MAX_NEW_PIECES) parts.resize((size_t)MAX_NEW_PIECES);
        for (const std::vector<uint32_t> &part : parts) {
            int lo[3] = { INT_MAX, INT_MAX, INT_MAX }, hi[3] = { INT_MIN, INT_MIN, INT_MIN };
            for (const uint32_t i : part) {
                const int at[3] = { (int)i % sx, ((int)i / sx) % sy, (int)i / (sx * sy) };
                for (int k = 0; k < 3; k++) { lo[k] = std::min(lo[k], at[k]); hi[k] = std::max(hi[k], at[k]); }
            }
            auto own = std::make_shared<Solid>();
            own->sx = std::max(hi[0] - lo[0], hi[2] - lo[2]) + 1 + 2 * CLEAR;
            own->sy = hi[1] - lo[1] + 1 + 2 * CLEAR;
            own->ox = g.ox + lo[0] - CLEAR; own->oy = g.oy + lo[1] - CLEAR; own->oz = g.oz + lo[2] - CLEAR;
            own->d.assign((size_t)own->sx * own->sx * own->sy, -1.0f);
            for (int z = 0; z < own->sx; z++)
                for (int y = 0; y < own->sy; y++)
                    for (int x = 0; x < own->sx; x++) {
                        const int gx = x + lo[0] - CLEAR, gy = y + lo[1] - CLEAR, gz = z + lo[2] - CLEAR;
                        if (gx >= 0 && gx < sx && gy >= 0 && gy < sy && gz >= 0 && gz < sx) own->d[own->at(x, y, z)] = g.d[g.at(gx, gy, gz)];
                    }
            uint32_t touched = 0;
            for (const uint32_t i : part) touched |= sides[i];
            for (size_t k = 0; k < blades.size(); k++) { // the face a blade left is flat, not stepped
                const uint32_t side = (touched >> (2 * k)) & 3u;
                if (side == 0) continue;
                for (int z = 0; z < own->sx; z++)
                    for (int y = 0; y < own->sy; y++)
                        for (int x = 0; x < own->sx; x++) {
                            float far;
                            if (side_of(blades[k], Vector3((float)(x + own->ox - g.ox), (float)(y + own->oy - g.oy), (float)(z + own->oz - g.oz)), far) == 0) continue;
                            float &d = own->d[own->at(x, y, z)];
                            d = std::min(d, (side == 1 ? far : -far) - 0.03f);
                        }
            }
            std::vector<uint8_t> mine(own->d.size(), 0);
            for (const uint32_t i : part)
                mine[own->at((int)i % sx - lo[0] + CLEAR, ((int)i / sx) % sy - lo[1] + CLEAR, (int)i / (sx * sy) - lo[2] + CLEAR)] = 1;
            _keep_part(*own, mine);
            Built piece;
            piece.solid = own;
            piece.marks = marks;
            piece.unit_mass = t->unit_mass;
            piece.spec = t->spec;
            _finish_piece(t->biome.ptr(), t->sharpness, piece);
            if (piece.vertices.size() > 0) out.parts.push_back(std::move(piece));
        }
    }
    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.struck.push_back(std::move(out));
    }
    t.reset(); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

// EDIT-LAYER: what a piece leaves in the land. A heap (merge): its volume poured over the ground
// under it, slumped to a slope it can hold. A print: the ground pressed down to its underside,
// a part of it raised around.
void VividDebris::_stamp(void *p_userdata) {
    std::unique_ptr<StampTask, void (*)(StampTask *)> t(static_cast<StampTask *>(p_userdata), [](StampTask *p) { memdelete(p); });
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->land.manager_id));
    if (!mgr) return;
    Stamped out;
    out.body_id = t->body_id;
    out.merge = t->merge;

    const Solid &g = *t->solid;
    std::vector<Vector3> points;
    Vector3 lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
    for (int z = 0; z < g.sx; z++)
        for (int y = 0; y < g.sy; y++)
            for (int x = 0; x < g.sx; x++) {
                if (g.d[g.at(x, y, z)] < 0.0f) continue;
                const Vector3 p = t->at.xform(Vector3((float)(g.ox + x), (float)(g.oy + y), (float)(g.oz + z)));
                points.push_back(p);
                lo = lo.min(p);
                hi = hi.max(p);
            }
    const int margin = t->merge ? 10 : 4;
    const int ox = (int)std::floor(lo.x) - margin, oz = (int)std::floor(lo.z) - margin;
    const int w = (int)std::ceil(hi.x) + margin - ox + 1, n = (int)std::ceil(hi.z) + margin - oz + 1;
    const auto at = [&](int x, int z) { return (size_t)z * w + x; };
    std::vector<float> amount((size_t)w * n, 0.0f), under((size_t)w * n, 1e9f), ground((size_t)w * n);
    for (const Vector3 &p : points) {
        const size_t i = at((int)std::lround(p.x) - ox, (int)std::lround(p.z) - oz);
        amount[i] += 1.0f;
        under[i] = std::min(under[i], p.y - 0.5f);
    }
    for (int z = 0; z < n; z++)
        for (int x = 0; x < w; x++) ground[at(x, z)] = t->land.ground(ox + x, oz + z);

    if (t->merge) {
        size_t hangs = 0, all = 0;
        for (size_t i = 0; i < amount.size(); i++) {
            if (amount[i] <= 0.0f) continue;
            all++;
            hangs += under[i] - ground[i] > 3.0f || ground[i] - under[i] > 6.0f; // on another piece, in a cave
        }
        const float hold = 0.8f; // slope of a fresh heap
        for (int pass = 0; pass < 80 && hangs * 4 < all; pass++) {
            for (int z = 1; z < n - 1; z++)
                for (int x = 1; x < w - 1; x++) {
                    const size_t i = at(x, z);
                    for (const size_t k : { at(x + 1, z), at(x - 1, z), at(x, z + 1), at(x, z - 1) }) {
                        const float over = (ground[i] + amount[i]) - (ground[k] + amount[k]) - hold;
                        if (over <= 0.0f || amount[i] <= 0.0f) continue;
                        const float move = std::min(amount[i], over * 0.25f);
                        amount[i] -= move;
                        amount[k] += move;
                    }
                }
        }
        for (int z = 0; z < n && hangs * 4 < all; z++)
            for (int x = 0; x < w; x++) {
                const size_t i = at(x, z);
                if (amount[i] > 0.08f) out.layers.push_back({ ox + x, oz + z, ground[i] - 1.0f, ground[i] + amount[i], true });
            }
    } else {
        std::vector<float> pressed(amount.size(), 0.0f);
        for (int z = 1; z < n - 1; z++)
            for (int x = 1; x < w - 1; x++) {
                const size_t i = at(x, z);
                float bottom = 1e9f; // a sample wide all round, or the boulder would jam in its own print
                for (int dz = -1; dz <= 1; dz++)
                    for (int dx = -1; dx <= 1; dx++) bottom = std::min(bottom, under[at(x + dx, z + dz)]);
                if (bottom > ground[i] + 1.5f || bottom < ground[i] - 6.0f) continue;
                const float want = std::min(t->depth, ground[i] - (bottom - t->depth));
                const float natural = t->land.height(ox + x, oz + z);
                float deep = 0.0f;
                while (deep < want) { // stops at the first hard layer
                    const float y = ground[i] - deep - 0.25f;
                    const float soft = t->land.specs[t->land.biome->ground_kind_at((float)(ox + x), (float)(oz + z), natural - y)].softness;
                    if (soft <= 0.0f) break;
                    deep += 0.25f * std::min(1.0f, 2.0f * soft);
                }
                pressed[i] = std::min(deep, want);
            }
        for (int z = 2; z < n - 2; z++)
            for (int x = 2; x < w - 2; x++) {
                const size_t i = at(x, z);
                if (pressed[i] > 0.1f) { out.layers.push_back({ ox + x, oz + z, ground[i] - pressed[i], ground[i] + 3.0f, false }); continue; }
                if (pressed[i] > 0.0f) continue;
                float around = 0.0f;
                for (int dz = -2; dz <= 2; dz++)
                    for (int dx = -2; dx <= 2; dx++) around += pressed[at(x + dx, z + dz)] / 25.0f;
                if (around > 0.12f) out.layers.push_back({ ox + x, oz + z, ground[i] - 1.0f, ground[i] + around, true });
            }
    }
    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.stamped.push_back(std::move(out));
    }
    t.reset();
    mgr->jobs.background_in_flight.fetch_sub(1);
}

void VividDebris::_search(void *p_userdata) {
    std::unique_ptr<Task, void (*)(Task *)> t(static_cast<Task *>(p_userdata), [](Task *p) { memdelete(p); });
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (!mgr) return; // only after the barrier drained; see _voxelize_chunk_task
    const uint64_t t0 = vivid_prof::now_usec();

    struct Column {
        std::vector<std::pair<int, int>> runs;
        std::vector<int> mark; // 0 = unseen, else the id of the fill that reached it
    };
    std::unordered_map<int64_t, Column> columns;
    auto column = [&](int x, int z) -> Column & {
        const auto at = columns.try_emplace(key_of(x, z));
        Column &c = at.first->second;
        if (at.second) {
            t->solids(x, z, c.runs);
            c.mark.assign(c.runs.size(), 0);
        }
        return c;
    };

    std::vector<Built> found;
    int broke = 0; // columns that broke off under their own weight
    std::vector<char> tied(1, 0); // by fill id: reached bedrock
    struct Node { int x, z, run; };
    std::vector<Node> open;
    for (const Region &region : t->regions) {
        for (int z = region.lo.y; z <= region.hi.y && !mgr->shutting_down.load(); z++) {
            for (int x = region.lo.x; x <= region.hi.x; x++) {
                const size_t runs = column(x, z).runs.size();
                for (size_t k = 1; k < runs; k++) { // run 0 is bedrock
                    if (column(x, z).mark[k] != 0) continue;
                    const int id = (int)tied.size();
                    tied.push_back(0);
                    Built piece;
                    column(x, z).mark[k] = id;
                    open.assign(1, Node{ x, z, (int)k });
                    while (!open.empty() && !tied[(size_t)id]) {
                        const Node n = open.back();
                        open.pop_back();
                        const std::pair<int, int> run = column(n.x, n.z).runs[(size_t)n.run];
                        piece.runs.push_back({ n.x, n.z, run.first, run.second });
                        if (piece.runs.size() > MAX_COLUMNS) tied[(size_t)id] = 1;
                        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) {
                            Column &c = column(n.x + step.x, n.z + step.y);
                            for (size_t j = 0; j < c.runs.size(); j++) {
                                if (c.runs[j].first > run.second || c.runs[j].second < run.first) continue;
                                // Bedrock, or a run an earlier fill already tied to it.
                                if (j == 0 || (c.mark[j] != 0 && c.mark[j] != id)) { tied[(size_t)id] = 1; break; }
                                if (c.mark[j] == id) continue;
                                c.mark[j] = id;
                                open.push_back(Node{ n.x + step.x, n.z + step.y, (int)j });
                            }
                        }
                    }
                    if (!tied[(size_t)id]) found.push_back(std::move(piece));
                }
            }
        }
    }

    // Gone from the picture before the rest is judged.
    const auto drop_run = [&](const VividVoxelEdits::Run &r) {
        Column &c = columns[key_of(r.x, r.z)];
        for (size_t k = 0; k < c.runs.size(); k++) {
            if (c.runs[k].first != r.y0 || c.runs[k].second != r.y1) continue;
            c.runs.erase(c.runs.begin() + (ptrdiff_t)k);
            c.mark.erase(c.mark.begin() + (ptrdiff_t)k);
            break;
        }
    };
    for (const Built &piece : found) for (const auto &r : piece.runs) drop_run(r);

    // SUPPORT: ground that hangs out from its support further than its material can carry. The way
    // from the support is measured through the runs: a metre of thin ground counts for several, a
    // metre of thick ground for less. What reaches too far breaks off close to the root.
    struct Beam { int x, z, y0, y1; float span, far; };
    std::vector<Beam> beams;
    std::unordered_map<int64_t, std::vector<int>> beams_at;
    const auto span_at = [&](int x, int z, float y) {
        return t->specs[t->biome->ground_kind_at((float)x, (float)z, t->height(x, z) - y)].span;
    };
    const auto add_beam = [&](int x, int z, int y0, int y1) {
        beams.push_back({ x, z, y0, y1, span_at(x, z, 0.5f * (float)(y0 + y1)), 1e9f });
        beams_at[key_of(x, z)].push_back((int)beams.size() - 1);
        return (int)beams.size() - 1;
    };
    // A pillar: bedrock that stands above everything three samples wide around it.
    for (const Region &region : t->regions) {
        for (int z = region.lo.y; z <= region.hi.y && !mgr->shutting_down.load(); z++) {
            for (int x = region.lo.x; x <= region.hi.x; x++) {
                if (beams_at.count(key_of(x, z))) continue;
                const int top = column(x, z).runs[0].second;
                int wide = INT_MIN;
                for (int wz = z - 2; wz <= z && wide < top - 1; wz++)
                    for (int wx = x - 2; wx <= x && wide < top - 1; wx++) {
                        int least = INT_MAX;
                        for (int k = 0; k < 9; k++) least = std::min(least, column(wx + k % 3, wz + k / 3).runs[0].second);
                        wide = std::max(wide, least);
                    }
                if (top - wide <= 2) continue;
                beams[(size_t)add_beam(x, z, wide + 1, top)].far = (float)(top - wide);
            }
        }
    }
    std::vector<int> grow;
    for (const Region &region : t->regions)
        for (int z = region.lo.y; z <= region.hi.y; z++)
            for (int x = region.lo.x; x <= region.hi.x; x++)
                for (size_t k = 1; k < column(x, z).runs.size(); k++) {
                    Column &c = column(x, z);
                    if (c.mark[k] == -1) continue;
                    c.mark[k] = -1;
                    grow.push_back(add_beam(x, z, c.runs[k].first, c.runs[k].second));
                }
    while (!grow.empty() && (int)beams.size() < MAX_HANGING) {
        const Beam b = beams[(size_t)grow.back()];
        grow.pop_back();
        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) {
            Column &c = column(b.x + step.x, b.z + step.y);
            for (size_t k = 1; k < c.runs.size(); k++) {
                if (c.mark[k] == -1 || c.runs[k].first > b.y1 || c.runs[k].second < b.y0) continue;
                c.mark[k] = -1;
                grow.push_back(add_beam(b.x + step.x, b.z + step.y, c.runs[k].first, c.runs[k].second));
            }
        }
    }
    if (!beams.empty() && (int)beams.size() < MAX_HANGING && !mgr->shutting_down.load()) {
        const auto cost = [](float span, int y0, int y1) { return std::clamp(0.25f * span / (float)(y1 - y0 + 1), 0.4f, 8.0f); };
        std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int>>, std::greater<std::pair<float, int>>> next;
        for (size_t i = 0; i < beams.size(); i++) {
            Beam &b = beams[i];
            for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) {
                int top = column(b.x + step.x, b.z + step.y).runs[0].second;
                const auto split = beams_at.find(key_of(b.x + step.x, b.z + step.y));
                if (split != beams_at.end())
                    for (const int k : split->second) if (beams[(size_t)k].y1 == top) top = beams[(size_t)k].y0 - 1; // a pillar is no bedrock
                if (top >= b.y0) b.far = std::min(b.far, cost(b.span, b.y0, std::min(top, b.y1)));
            }
            if (b.far < 1e8f) next.push({ b.far, (int)i });
        }
        const auto touching = [&](const Beam &b, const auto &p_do) {
            for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) {
                const auto it = beams_at.find(key_of(b.x + step.x, b.z + step.y));
                if (it == beams_at.end()) continue;
                for (const int k : it->second) if (beams[(size_t)k].y0 <= b.y1 && beams[(size_t)k].y1 >= b.y0) p_do(k);
            }
        };
        while (!next.empty()) {
            const auto [far, i] = next.top();
            next.pop();
            const Beam b = beams[(size_t)i];
            if (far > b.far) continue;
            touching(b, [&](int k) {
                Beam &o = beams[(size_t)k];
                const float to = far + cost(std::min(b.span, o.span), std::max(b.y0, o.y0), std::min(b.y1, o.y1));
                if (to < o.far) { o.far = to; next.push({ to, k }); }
            });
        }
        std::vector<char> seen(beams.size(), 0);
        for (size_t i = 0; i < beams.size(); i++) {
            if (seen[i] || beams[i].span <= 0.0f || beams[i].far <= beams[i].span) continue;
            Built piece;
            std::vector<int> part(1, (int)i);
            seen[i] = 1;
            for (size_t k = 0; k < part.size(); k++) {
                const Beam b = beams[(size_t)part[k]];
                piece.runs.push_back({ b.x, b.z, b.y0, b.y1 });
                touching(b, [&](int n) {
                    if (seen[(size_t)n] || beams[(size_t)n].far <= 0.3f * beams[(size_t)n].span) return;
                    seen[(size_t)n] = 1;
                    part.push_back(n);
                });
            }
            for (const auto &r : piece.runs) { // a pillar is the top of the bedrock run
                Column &c = columns[key_of(r.x, r.z)];
                if (c.runs[0].second == r.y1) c.runs[0].second = r.y0 - 1;
                else drop_run(r);
            }
            Vector2 lo(1e9f, 1e9f), hi(-1e9f, -1e9f);
            float low = 1e9f, high = -1e9f;
            for (const auto &r : piece.runs) {
                lo = lo.min(Vector2((float)r.x, (float)r.z)); hi = hi.max(Vector2((float)r.x, (float)r.z));
                low = std::min(low, (float)r.y0); high = std::max(high, (float)r.y1);
            }
            const Vector2 size = hi - lo + Vector2(1, 1);
            if (high - low > 2.0f * std::min(size.x, size.y)) piece.topple = size.x < size.y ? Vector3(0, 0, 0.5f) : Vector3(0.5f, 0, 0);
            broke += (int)piece.runs.size();
            found.push_back(std::move(piece));
        }
    }

    // Loose ground does not fall as one block.
    std::vector<Built> parts;
    for (Built &piece : found) {
        int64_t samples = 0;
        for (const auto &r : piece.runs) samples += r.y1 - r.y0 + 1;
        piece.samples = (int)std::min<int64_t>(samples, INT_MAX);
        const auto &r0 = piece.runs[piece.runs.size() / 2];
        const int kind = t->biome->ground_kind_at((float)r0.x, (float)r0.z, t->height(r0.x, r0.z) - 0.5f * (float)(r0.y0 + r0.y1));
        if (!t->specs[kind].loose() || samples <= 27) { parts.push_back(std::move(piece)); continue; }
        const int cell = std::max(3, (int)std::ceil(std::cbrt((double)samples / (double)MAX_NEW_PIECES)));
        std::map<std::tuple<int, int, int>, Built> clumps;
        for (const auto &r : piece.runs) {
            for (int y = r.y0; y <= r.y1;) {
                const int cy = floor_div(y, cell), end = std::min(r.y1, (cy + 1) * cell - 1);
                Built &c = clumps[{ floor_div(r.x, cell), cy, floor_div(r.z, cell) }];
                c.runs.push_back({ r.x, r.z, y, end });
                c.samples += end - y + 1;
                y = end + 1;
            }
        }
        for (auto &c : clumps) parts.push_back(std::move(c.second));
    }

    // Everything found leaves the terrain; only the largest ones get a body.
    std::sort(parts.begin(), parts.end(), [](const Built &a, const Built &b) { return a.samples > b.samples; });
    for (size_t i = 0; i < parts.size() && i < (size_t)MAX_NEW_PIECES && parts[i].samples >= CRUMB_SAMPLES && !mgr->shutting_down.load(); i++) _build_piece(*t, parts[i]);
    // The rest is rubble: it drops onto the ground below and slumps, or a pillar would stand again.
    struct Pile { int x, z; float ground, amount; };
    std::unordered_map<int64_t, Pile> piles;
    const auto pile_at = [&](int x, int z, float below) -> Pile & {
        const auto at = piles.try_emplace(key_of(x, z), Pile{ x, z, 0.0f, 0.0f });
        if (at.second) {
            const Column &c = column(x, z);
            int top = c.runs[0].second;
            for (const auto &run : c.runs) if ((float)run.second < below) top = std::max(top, run.second);
            at.first->second.ground = (float)top + 0.5f;
        }
        return at.first->second;
    };
    Built *rubble = nullptr;
    for (Built &part : parts) {
        if (part.vertices.size() > 0 || part.samples < CRUMB_SAMPLES) continue;
        rubble = &part;
        for (const auto &r : part.runs) pile_at(r.x, r.z, (float)r.y0).amount += (float)(r.y1 - r.y0 + 1);
    }
    std::vector<int64_t> steep;
    for (int pass = 0; pass < 60 && !mgr->shutting_down.load(); pass++) {
        steep.clear();
        for (const auto &p : piles) if (p.second.amount > 1.0f) steep.push_back(p.first);
        if (steep.empty()) break;
        for (const int64_t k : steep) {
            const Pile from = piles.at(k);
            float left = from.amount;
            for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) {
                Pile &to = pile_at(from.x + step.x, from.z + step.y, from.ground + from.amount);
                const float move = std::min(left, 0.2f * (from.ground + from.amount - to.ground - to.amount - 0.8f));
                if (move <= 0.0f) continue;
                to.amount += move;
                left -= move;
            }
            piles.at(k).amount += left - from.amount;
        }
    }
    if (rubble)
        for (const auto &p : piles)
            if (p.second.amount > 0.1f) rubble->rubble.push_back({ p.second.x, p.second.z, p.second.ground - 1.5f, p.second.ground + p.second.amount, true });
    if (!parts.empty()) {
        vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[DEBRIS] %d piece(s), largest %d m3, %d column(s) broke off by weight, %d columns read, %.1f ms on a worker",
                             (int)parts.size(), parts[0].samples, broke, (int)columns.size(), (double)(vivid_prof::now_usec() - t0) / 1000.0);
    }

    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.result = std::move(parts);
        mgr->debris.result_ready = true;
    }
    t.reset(); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

// ===== MAIN THREAD =====

void VividDebris::request_check(const Vector2i &p_min, const Vector2i &p_max) {
    if (manager->is_editor_mode || manager->shutting_down.load()) return;
    pending.push_back({ p_min, p_max });
    _stir(p_min, p_max);
}

// The physics engine does not wake a body whose support was carved away: it would hang there.
// What rests on it is woken by the piece itself, if it does move (see process): waking the whole
// heap at once kept dozens of bodies awake for every pebble that melted into the land.
void VividDebris::_stir(const Vector2i &p_min, const Vector2i &p_max, float p_above) {
    ground_timer = 0.0f; // a settled piece had none under it
    for (Piece &p : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || p.merging) continue;
        const Vector3 at = body->get_global_position();
        if (at.y < p_above || at.x + p.radius < (float)p_min.x || at.x - p.radius > (float)p_max.x ||
            at.z + p.radius < (float)p_min.y || at.z - p.radius > (float)p_max.y) continue;
        p.stir = STIR_SECONDS;
        p.still = 0.0f;
        if (!p.released || p.drop > 0.0f) continue;
        if (p.settled) _settle(p, body, false);
        p.no_merge = false;
        body->set_can_sleep(false);
        body->set_sleeping(false);
    }
}

// Copies one edited chunk for a worker; the untouched land needs no copy, the generator knows it.
void VividDebris::_snapshot(Task &r_task, const Vector2i &p_chunk) const {
    const int full = (manager->chunk_size + 1) * (manager->chunk_size + 1);
    if (!manager->active_chunks.has(p_chunk)) return;
    const VividTerrainChunk *chunk = manager->active_chunks[p_chunk];
    if (!chunk || !chunk->sparse_voxel_chunk || chunk->get_cached_heightmap().size() != full) return;
    auto copy = std::make_unique<Task::Chunk>();
    copy->heights = chunk->get_cached_heightmap();
    copy->edits.copy_from(chunk->sparse_voxel_chunk->get_edits());
    r_task.chunks[{ p_chunk.x, p_chunk.y }] = std::move(copy);
}

void VividDebris::strike(int p_shape, const Vector3 &p_centre, const Vector3 &p_extents, const Basis &p_basis, double p_time) {
    if (p_shape == VividTerrainManager::BRUSH_CONE) return; // slumping is for ground in place
    const VividEditBounds b = p_shape == VividTerrainManager::BRUSH_BOX ? VividVoxelEdits::box_bounds(p_centre, p_extents, p_basis)
                                                                        : VividVoxelEdits::sphere_bounds(p_centre, p_extents.x);
    for (Piece &p : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || p.merging) continue;
        const Transform3D xf = body->get_global_transform();
        const Vector3 near = xf.origin.clamp(Vector3(b.min_voxel), Vector3(b.max_voxel));
        if (near.distance_to(xf.origin) > p.radius) continue;
        Hit h;
        h.shape = p_shape;
        h.centre = p.centre + xf.affine_inverse().xform(p_centre);
        h.extents = p_extents;
        h.basis = xf.basis.inverse() * p_basis;
        h.time = p_time;
        p.hits.push_back(h);
    }
}

void VividDebris::_dispatch_strike(Piece &p_piece) {
    StrikeTask *t = memnew(StrikeTask);
    t->manager_id = manager->get_instance_id();
    t->body_id = p_piece.body_id;
    t->biome = manager->biome_data;
    t->sharpness = manager->surface_nets_sharpness;
    t->unit_mass = p_piece.unit_mass;
    t->centre = p_piece.centre;
    t->spec = p_piece.spec;
    t->solid = p_piece.solid;
    t->marks = p_piece.marks;
    t->hits.swap(p_piece.hits);
    p_piece.striking = true;
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_strike, t);
}

void VividDebris::_dispatch_stamp(Piece &p_piece, const Transform3D &p_at, bool p_merge, float p_depth) {
    StampTask *t = memnew(StampTask);
    t->land.manager_id = manager->get_instance_id();
    t->land.biome = manager->biome_data;
    t->land.chunk_size = manager->chunk_size;
    for (int k = 0; k < VividGroundMaterial::KIND_COUNT; k++) t->land.specs[k] = manager->ground_spec(k);
    const float cs = (float)manager->chunk_size, reach = p_piece.radius + 12.0f;
    for (int z = (int)std::floor((p_at.origin.z - reach) / cs); z <= (int)std::floor((p_at.origin.z + reach) / cs); z++)
        for (int x = (int)std::floor((p_at.origin.x - reach) / cs); x <= (int)std::floor((p_at.origin.x + reach) / cs); x++) _snapshot(t->land, Vector2i(x, z));
    t->body_id = p_piece.body_id;
    t->merge = p_merge;
    t->depth = p_depth;
    t->solid = p_piece.solid;
    t->at = p_at.translated_local(-p_piece.centre);
    p_piece.stamping = true;
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_stamp, t);
}

void VividDebris::_wait_for_chunks(Piece &p_piece, const std::vector<Vector2i> &p_columns) const {
    std::map<std::pair<int, int>, bool> seen;
    for (const Vector2i &c : p_columns) seen[{ floor_div(c.x, manager->chunk_size), floor_div(c.y, manager->chunk_size) }] = true;
    p_piece.waiting.clear();
    p_piece.wait = 0.0;
    for (const auto &c : seen) {
        const Vector2i coords(c.first.first, c.first.second);
        if (!manager->active_chunks.has(coords)) continue;
        const VividTerrainChunk *chunk = manager->active_chunks[coords];
        if (chunk && chunk->sparse_voxel_chunk) p_piece.waiting.emplace_back(coords, chunk->sparse_voxel_chunk->get_edit_revision());
    }
}

void VividDebris::_apply_struck() {
    const uint64_t t0 = vivid_prof::now_usec();
    while (vivid_prof::now_usec() - t0 < SPAWN_BUDGET_USEC) { // the rest waits for the next frame
        Struck r;
        {
            std::lock_guard<std::mutex> lock(result_mutex);
            if (struck.empty()) break;
            r = std::move(struck.front());
            struck.erase(struck.begin());
        }
        const auto old = std::find_if(pieces.begin(), pieces.end(), [&](const Piece &p) { return p.body_id == r.body_id; });
        RigidBody3D *body = old == pieces.end() ? nullptr : Object::cast_to<RigidBody3D>(ObjectDB::get_instance(r.body_id));
        if (!body) continue;
        old->striking = false;
        if (!r.changed) continue;
        const Piece was = *old;
        const Transform3D xf = body->get_global_transform();
        const Vector3 v = body->get_linear_velocity(), spin = body->get_angular_velocity();
        pieces.erase(old);
        body->queue_free();
        body->set_collision_layer(vivid_layers::NONE); // gone for physics at once
        body->set_collision_mask(vivid_layers::NONE);
        body->hide();
        for (Built &part : r.parts) {
            const Vector3 arm = xf.basis.xform(part.centre - was.centre);
            Piece *p = _spawn(part, Transform3D(xf.basis, xf.origin + arm));
            p->cut = was.cut;
            p->grounded = was.grounded;
            p->waiting = was.waiting;
            p->wait = was.wait;
            p->drop = was.drop;
            p->sink = was.sink;
            p->hits = was.hits;
            p->released = was.released;
            if (!was.released || was.drop > 0.0f) continue;
            RigidBody3D *b = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p->body_id));
            b->set_freeze_enabled(false);
            Vector3 push;
            for (const Hit &h : r.hits)
                if (h.shape == VividTerrainManager::BRUSH_SPHERE) push += xf.basis.xform((part.centre - h.centre).normalized()) * MIN(2.5f, 40.0f / std::cbrt((float)part.samples) / 4.0f);
            b->set_linear_velocity(v + spin.cross(arm) + push);
            b->set_angular_velocity(spin);
        }
        const float reach = was.radius;
        _stir(Vector2i((int)(xf.origin.x - reach), (int)(xf.origin.z - reach)), Vector2i((int)(xf.origin.x + reach), (int)(xf.origin.z + reach)), xf.origin.y);
        VIVID_LOG("[DEBRIS] a piece of ", was.samples, " m3 struck: ", (int)r.parts.size(), " left");
    }
}

void VividDebris::_apply_stamped() {
    std::vector<Stamped> done;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        done.swap(stamped);
    }
    for (const Stamped &r : done) {
        for (Piece &p : pieces) {
            if (p.body_id != r.body_id) continue;
            p.stamping = false;
            if (r.merge && !p.settled) break; // something moved it meanwhile
            if (r.layers.empty()) { p.no_merge = p.no_merge || r.merge; break; }
            manager->add_terrain_layers(r.layers);
            if (r.merge) {
                std::vector<Vector2i> columns;
                for (const auto &l : r.layers) columns.push_back(Vector2i(l.x, l.z));
                _wait_for_chunks(p, columns);
                p.merging = true;
                VIVID_LOG("[DEBRIS] ", p.samples, " m3 merge with the land");
            } else {
                // Awake until the ground it presses in has really given way.
                p.stir = 1.0f;
                p.still = 0.0f;
                if (RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id))) {
                    if (p.settled) _settle(p, body, false);
                    body->set_can_sleep(false);
                    body->set_sleeping(false);
                }
            }
            break;
        }
    }
}

// At rest a piece is static ground: it collides by its real surface, hollows included.
void VividDebris::_settle(Piece &p_piece, RigidBody3D *p_body, bool p_on) {
    const uint64_t t0 = vivid_prof::now_usec();
    p_piece.settled = p_on;
    p_piece.restless = 0.0f;
    if (p_on) p_body->set_freeze_enabled(true);
    if (!p_on && p_piece.exact_on > 0) { // a triangle mesh may not move: never both this and unfrozen
        for (const uint64_t id : p_piece.exact) Object::cast_to<CollisionShape3D>(ObjectDB::get_instance(id))->set_disabled(true);
        for (const uint64_t id : p_piece.hulls) Object::cast_to<CollisionShape3D>(ObjectDB::get_instance(id))->set_disabled(false);
        p_piece.exact_on = 0;
    }
    if (!p_on) p_body->set_freeze_enabled(p_piece.held);
    const uint64_t t1 = vivid_prof::now_usec();
    if (t1 - t0 > 3000) VIVID_LOG("[SLOW-DEBRIS] settle ", p_on, " ", (double)(t1 - t0) / 1000.0, " ms, ", p_piece.samples, " m3");
}

void VividDebris::_dispatch() {
    const int cs = manager->chunk_size;
    std::unique_ptr<Task, void (*)(Task *)> t(memnew(Task), [](Task *p) { memdelete(p); });
    t->manager_id = manager->get_instance_id();
    t->biome = manager->biome_data;
    t->chunk_size = cs;
    t->sharpness = manager->surface_nets_sharpness;
    for (int k = 0; k < VividGroundMaterial::KIND_COUNT; k++) t->specs[k] = manager->ground_spec(k);

    // Snapshot of the edited chunks under the cut and of the edited ones they touch: a hanging
    // piece consists of columns with edits below it, so it cannot reach past them.
    std::vector<Vector2i> open;
    std::vector<Region> later;
    for (const Region &r : pending) {
        if (t->regions.size() >= 32) { later.push_back(r); continue; }
        t->regions.push_back(r);
        for (int z = floor_div(r.lo.y, cs); z <= floor_div(r.hi.y, cs); z++)
            for (int x = floor_div(r.lo.x, cs); x <= floor_div(r.hi.x, cs); x++) open.push_back(Vector2i(x, z));
    }
    pending.swap(later);
    const int full = (cs + 1) * (cs + 1);
    while (!open.empty() && (int)t->chunks.size() < MAX_SNAPSHOT_CHUNKS) {
        const Vector2i c = open.back();
        open.pop_back();
        if (t->chunks.count({ c.x, c.y }) || !manager->active_chunks.has(c)) continue;
        const VividTerrainChunk *chunk = manager->active_chunks[c];
        if (!chunk || !chunk->sparse_voxel_chunk || chunk->sparse_voxel_chunk->get_edits().is_empty() ||
            chunk->get_cached_heightmap().size() != full) continue;
        _snapshot(*t, c);
        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) open.push_back(c + step);
    }
    if (t->chunks.empty()) return;

    in_flight = true;
    task_seed = manager->seed;
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_search, t.release());
}

void VividDebris::_apply() {
    std::vector<Built> parts;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        if (!result_ready) return;
        parts.swap(result);
        result_ready = false;
    }
    if (task_seed != manager->seed || parts.empty()) { in_flight = false; return; }
    spawning = std::move(parts);
    spawn_next = 0;
    fresh.clear();
}

// Every body exists (a few per frame): now the ground may lose them.
void VividDebris::_finish_apply() {
    std::vector<VividVoxelEdits::Run> all;
    for (const Built &p : spawning) all.insert(all.end(), p.runs.begin(), p.runs.end());
    const uint64_t t0 = vivid_prof::now_usec();
    if (!all.empty()) manager->remove_terrain_runs(all);
    std::vector<VividVoxelEdits::Layer> rubble;
    for (const Built &p : spawning) rubble.insert(rubble.end(), p.rubble.begin(), p.rubble.end());
    manager->add_terrain_layers(rubble);
    remove_ms = (double)(vivid_prof::now_usec() - t0) / 1000.0;
    // Let a piece go once every chunk that lost a part of it shows and collides without it.
    for (size_t k = 0; k < fresh.size(); k++) {
        Piece *piece = nullptr;
        for (Piece &p : pieces) if (p.body_id == fresh[k]) piece = &p;
        if (!piece) continue;
        std::vector<Vector2i> columns;
        for (const auto &r : spawning[k].runs) columns.push_back(Vector2i(r.x, r.z));
        _wait_for_chunks(*piece, columns);
        piece->cut = true;
        ground_timer = 0.0f;
    }
    spawning.clear();
    fresh.clear();
    in_flight = false;
}

VividDebris::Piece *VividDebris::_spawn(Built &p_piece, const Transform3D &p_at) {
    if (material.is_null()) {
        const Ref<ShaderMaterial> source = manager->terrain_material;
        if (source.is_valid()) {
            material = source->duplicate();
            material->set_shader_parameter("detached", true);
        }
    }
    // Over the limit: the smallest piece at rest makes room.
    while ((int)pieces.size() >= MAX_PIECES) {
        size_t victim = 0;
        for (size_t i = 1; i < pieces.size(); i++)
            if (std::make_pair(!pieces[i].settled, pieces[i].samples) < std::make_pair(!pieces[victim].settled, pieces[victim].samples)) victim = i;
        if (Node *n = Object::cast_to<Node>(ObjectDB::get_instance(pieces[victim].body_id))) n->queue_free();
        pieces.erase(pieces.begin() + (ptrdiff_t)victim);
    }

    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = p_piece.vertices;
    arrays[Mesh::ARRAY_NORMAL] = p_piece.normals;
    arrays[Mesh::ARRAY_COLOR] = p_piece.colors;
    arrays[Mesh::ARRAY_TEX_UV] = p_piece.cut;
    arrays[Mesh::ARRAY_CUSTOM0] = p_piece.rest;
    arrays[Mesh::ARRAY_INDEX] = p_piece.indices;
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(),
                                  (uint64_t)Mesh::ARRAY_CUSTOM_RGB_FLOAT << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT);
    MeshInstance3D *look = memnew(MeshInstance3D);
    look->set_mesh(mesh);
    if (material.is_valid()) look->set_material_override(material);

    RigidBody3D *body = memnew(RigidBody3D);
    body->set_name("Debris");
    body->set_collision_layer(vivid_layers::DEBRIS);
    float radius = 0.0f;
    for (const PackedVector3Array &points : p_piece.hulls)
        for (int i = 0; i < points.size(); i++) radius = MAX(radius, points[i].length());
    body->set_collision_mask((radius >= BIG_RADIUS ? vivid_layers::COARSE_GROUND : vivid_layers::TERRAIN | vivid_layers::FAR_GROUND) |
                             vivid_layers::DEBRIS | vivid_layers::BARRIER | vivid_layers::PLAYER | vivid_layers::ENEMY);
    body->set_mass(MAX(1.0f, p_piece.mass));
    body->set_center_of_mass_mode(RigidBody3D::CENTER_OF_MASS_MODE_CUSTOM);
    body->set_center_of_mass(Vector3());
    body->set_gravity_scale(p_piece.spec.gravity_scale);
    if (std::abs(p_piece.spec.gravity_scale) < 0.01f) { // floats: drifts to a stop instead of forever
        body->set_linear_damp(0.6f);
        body->set_angular_damp(0.6f);
    }
    Ref<PhysicsMaterial> surface;
    surface.instantiate();
    surface->set_friction(p_piece.spec.friction);
    surface->set_bounce(p_piece.spec.bounce);
    body->set_physics_material_override(surface);
    body->set_freeze_mode(RigidBody3D::FREEZE_MODE_STATIC);
    body->set_freeze_enabled(true);
    body->add_child(look);
    std::vector<uint64_t> hulls, blocks;
    for (const PackedVector3Array &points : p_piece.hulls) {
        Ref<ConvexPolygonShape3D> hull;
        hull.instantiate();
        hull->set_points(points);
        CollisionShape3D *shape = memnew(CollisionShape3D);
        shape->set_shape(hull);
        body->add_child(shape);
        hulls.push_back(shape->get_instance_id());
    }
    for (const PackedVector3Array &faces : p_piece.faces) {
        Ref<ConcavePolygonShape3D> exact;
        exact.instantiate();
        exact->set_faces(faces);
        CollisionShape3D *shape = memnew(CollisionShape3D);
        shape->set_shape(exact);
        shape->set_disabled(true);
        body->add_child(shape);
        blocks.push_back(shape->get_instance_id());
    }
    body->set_transform(p_at); // before entering the tree: never a step at the origin
    manager->add_child(body);

    Piece piece;
    piece.body_id = body->get_instance_id();
    piece.samples = p_piece.samples;
    piece.radius = radius;
    piece.gravity_scale = p_piece.spec.gravity_scale;
    piece.look_id = look->get_instance_id();
    piece.before = piece.now = p_at;
    piece.hulls = std::move(hulls);
    piece.exact = std::move(blocks);
    piece.centre = p_piece.centre;
    piece.spec = p_piece.spec;
    piece.unit_mass = p_piece.unit_mass;
    piece.solid = p_piece.solid;
    piece.marks = p_piece.marks;
    piece.drop = p_piece.spec.gravity_scale > 0.0f ? p_piece.drop : 0.0f;
    piece.topple = p_piece.topple;
    pieces.push_back(std::move(piece));
    return &pieces.back();
}

bool VividDebris::_ready_to_fall(Piece &p_piece) {
    if (!p_piece.cut && !p_piece.merging) return false;
    if (p_piece.wait > RELEASE_TIMEOUT) return true;
    if (!p_piece.grounded) return false;
    for (const auto &w : p_piece.waiting) {
        if (!manager->active_chunks.has(w.first)) continue;
        const VividTerrainChunk *chunk = manager->active_chunks[w.first];
        if (!chunk || !chunk->sparse_voxel_chunk) continue;
        if ((int32_t)(chunk->sparse_voxel_chunk->applied_edit_revision() - w.second) < 0) return false;
    }
    return true;
}

void VividDebris::_free_ground(Ground &p_ground) {
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    if (ps && p_ground.body.is_valid()) ps->free_rid(p_ground.body);
    if (ps && p_ground.shape.is_valid()) ps->free_rid(p_ground.shape);
    p_ground.body = p_ground.shape = RID();
}

void VividDebris::_update_ground() {
    const int cs = manager->chunk_size;
    for (Ground &g : grounds) g.used = false;
    int built = 0; // patches per call
    constexpr int PATCHES = 6;
    for (Piece &piece : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(piece.body_id));
        if (!body || !piece.cut || piece.settled) continue;
        bool complete = true;
        const Vector3 at = body->get_global_position();
        const float reach = piece.radius + 4.0f;
        // Hold a piece only when its own middle is over nothing. Asking for its whole outline kept
        // every big slab near the edge of the loaded land hanging in the air.
        const Vector2i middle((int)std::floor(at.x / cs), (int)std::floor(at.z / cs));
        const bool on_loaded_land = manager->active_chunks.has(middle) && manager->active_chunks[middle]->get_cached_heightmap().size() == (cs + 1) * (cs + 1);
        for (int z = (int)std::floor((at.z - reach) / cs); z <= (int)std::floor((at.z + reach) / cs); z++) {
            for (int x = (int)std::floor((at.x - reach) / cs); x <= (int)std::floor((at.x + reach) / cs); x++) {
                const Vector2i coords(x, z);
                const VividTerrainChunk *chunk = manager->active_chunks.has(coords) ? manager->active_chunks[coords] : nullptr;
                const int full = cs + 1;
                if (!chunk || chunk->get_cached_heightmap().size() != full * full) continue;
                const bool far = !chunk->has_voxel_collision();
                if (!far && piece.radius < BIG_RADIUS) continue;
                const uint32_t revision = chunk->sparse_voxel_chunk ? chunk->sparse_voxel_chunk->get_edit_revision() : 0;
                Ground *have = nullptr;
                for (Ground &g : grounds) if (g.coords == coords) have = &g;
                if (have) {
                    have->used = true;
                    if (have->far != far && have->body.is_valid())
                        PhysicsServer3D::get_singleton()->body_set_collision_layer(have->body, vivid_layers::COARSE_GROUND | (far ? vivid_layers::FAR_GROUND : 0u));
                    have->far = far;
                    if (have->revision == revision) continue;
                    if (++built > PATCHES) { ground_timer = 0.0f; continue; }
                    _free_ground(*have);
                } else {
                    if (++built > PATCHES && !piece.released) { complete = false; ground_timer = 0.0f; continue; }
                    grounds.push_back(Ground());
                    have = &grounds.back();
                    have->coords = coords;
                    have->used = true;
                }
                have->revision = revision;
                have->far = far;
                const float *h = chunk->get_cached_heightmap().ptr();
                const bool edited = chunk->sparse_voxel_chunk && !chunk->sparse_voxel_chunk->get_edits().is_empty();
                Vector3 p[COARSE_CELLS + 1][COARSE_CELLS + 1];
                for (int j = 0; j <= COARSE_CELLS; j++)
                    for (int i = 0; i <= COARSE_CELLS; i++) {
                        const int lx = i * cs / COARSE_CELLS, lz = j * cs / COARSE_CELLS;
                        float y = h[lz * full + lx];
                        if (edited) y = chunk->sparse_voxel_chunk->get_edits().carve_height((float)(x * cs + lx), (float)(z * cs + lz), y);
                        p[j][i] = Vector3((float)lx, y, (float)lz);
                    }
                PackedVector3Array faces;
                faces.resize(COARSE_CELLS * COARSE_CELLS * 6);
                Vector3 *f = faces.ptrw();
                for (int j = 0; j < COARSE_CELLS; j++)
                    for (int i = 0; i < COARSE_CELLS; i++)
                        for (const Vector3 &corner : { p[j][i], p[j][i + 1], p[j + 1][i], p[j][i + 1], p[j + 1][i + 1], p[j + 1][i] }) *f++ = corner;
                PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
                Dictionary data;
                data["faces"] = faces;
                data["backface_collision"] = true;
                have->shape = ps->concave_polygon_shape_create();
                ps->shape_set_data(have->shape, data);
                have->body = ps->body_create();
                ps->body_set_mode(have->body, PhysicsServer3D::BODY_MODE_STATIC);
                ps->body_set_collision_layer(have->body, vivid_layers::COARSE_GROUND | (far ? vivid_layers::FAR_GROUND : 0u));
                ps->body_set_collision_mask(have->body, vivid_layers::NONE);
                ps->body_add_shape(have->body, have->shape);
                ps->body_set_state(have->body, PhysicsServer3D::BODY_STATE_TRANSFORM,
                                   Transform3D(Basis(), Vector3((float)(x * cs), 0.0f, (float)(z * cs))));
                ps->body_set_space(have->body, manager->get_world_3d()->get_space());
            }
        }
        // Over land that is not loaded there is nothing to fall on: hold it until it is.
        if (complete) piece.grounded = true;
        if (!piece.released || piece.drop > 0.0f) continue;
        if (at.y < manager->ground_height(at.x, at.z) - 40.0f) piece.lost = true; // fell into a slit out of collider range
        piece.held = !on_loaded_land;
        if (body->is_freeze_enabled() != piece.held) body->set_freeze_enabled(piece.held);
    }
    for (size_t i = 0; i < grounds.size();) {
        if (grounds[i].used) { i++; continue; }
        _free_ground(grounds[i]);
        grounds.erase(grounds.begin() + (ptrdiff_t)i);
    }
}

// The body moves 60 times a second, the screen refreshes more often: draw it in between.
void VividDebris::_smooth(Piece &p_piece, RigidBody3D *p_body, bool p_new_tick, float p_fraction) {
    const Transform3D xf = p_body->get_global_transform();
    if (p_new_tick) { p_piece.before = p_piece.now; p_piece.now = xf; }
    if (MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(p_piece.look_id)))
        look->set_global_transform(p_piece.before.interpolate_with(p_piece.now, p_fraction));
}

void VividDebris::process(double delta) {
    if (manager->shutting_down.load() || manager->biome_data.is_null()) return;
    VIVID_PROF_SCOPE(DEBRIS);
    const uint64_t t0 = vivid_prof::now_usec();
    if (in_flight && spawning.empty()) _apply();
    if (!spawning.empty()) {
        if (task_seed != manager->seed) { spawning.clear(); fresh.clear(); in_flight = false; }
        const uint64_t s0 = vivid_prof::now_usec();
        while (spawn_next < spawning.size() && spawn_next < (size_t)MAX_NEW_PIECES && spawning[spawn_next].vertices.size() > 0) {
            Built &next = spawning[spawn_next++];
            fresh.push_back(_spawn(next, Transform3D(Basis(), next.centre))->body_id);
            if (vivid_prof::now_usec() - s0 > SPAWN_BUDGET_USEC) break;
        }
        if (!spawning.empty() && (spawn_next >= spawning.size() || spawn_next >= (size_t)MAX_NEW_PIECES || spawning[spawn_next].vertices.size() == 0)) _finish_apply();
    }
    const uint64_t ts = vivid_prof::now_usec();
    _apply_struck();
    _apply_stamped();
    if (vivid_prof::now_usec() - ts > 3000) VIVID_LOG("[SLOW-DEBRIS] struck/stamped ", (double)(vivid_prof::now_usec() - ts) / 1000.0, " ms");
    const uint64_t t1 = vivid_prof::now_usec();
    if (!in_flight && !pending.empty()) _dispatch();
    const uint64_t t2 = vivid_prof::now_usec();
    if (t2 - t0 > 4000) VIVID_LOG("[SLOW-DEBRIS] apply ", (double)(t1 - t0) / 1000.0, " (terrain ", remove_ms, ") dispatch ", (double)(t2 - t1) / 1000.0, " ms");
    if (pieces.empty() && grounds.empty()) return;

    const uint64_t tick = Engine::get_singleton()->get_physics_frames();
    const bool new_tick = tick != last_tick;
    last_tick = tick;
    const float fraction = (float)Engine::get_singleton()->get_physics_interpolation_fraction();
    bool let_go = false, exact_built = false;
    for (size_t i = 0; i < pieces.size();) {
        Piece &p = pieces[i];
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || body->is_queued_for_deletion()) { pieces.erase(pieces.begin() + (ptrdiff_t)i); continue; }
        if (!p.released) {
            p.wait += delta;
            if (_ready_to_fall(p)) {
                p.released = let_go = true;
                body->set_freeze_enabled(p.drop > 0.0f);
                if (p.drop <= 0.0f) body->set_angular_velocity(p.topple);
                VIVID_LOG("[DEBRIS] let go of ", p.samples, " m3 after ", p.wait * 1000.0, " ms");
            }
        }
        p.age += (float)delta;
        if (p.merging) {
            p.wait += delta;
            if (_ready_to_fall(p)) {
                const Vector3 at = body->get_global_position();
                const Vector2i lo((int)(at.x - p.radius), (int)(at.z - p.radius)), hi((int)(at.x + p.radius), (int)(at.z + p.radius));
                body->queue_free();
                pieces.erase(pieces.begin() + (ptrdiff_t)i);
                _stir(lo, hi, at.y); // what lay on it
                continue;
            }
            i++;
            continue;
        }
        if (!p.hits.empty() && p.cut && !p.striking && !p.stamping) _dispatch_strike(p);
        if (p.released && p.drop > 0.0f) {
            // CLEAN-CUT: the slit closes under its own weight and the piece is on its bed with no
            // blow. From there friction decides whether it slides or stays.
            const Vector3 pull = manager->get_world_3d()->get_space().is_valid() ? body->get_gravity() : Vector3();
            const bool down = pull.length() < 0.1f || pull.y < -0.9f * pull.length(); // a static body may be told nothing
            p.sink += 9.8f * p.gravity_scale * (float)delta;
            const float step = MIN(p.drop, p.sink * (float)delta);
            p.drop = down ? p.drop - step : 0.0f;
            if (down) body->set_global_position(body->get_global_position() - Vector3(0, step, 0));
            if (p.drop < 0.002f) {
                p.drop = 0.0f;
                body->set_freeze_enabled(false);
                body->set_angular_velocity(p.topple);
                p.before = p.now = body->get_global_transform();
            }
            i++;
            continue;
        }
        if (p.stir > 0.0f && (p.stir -= (float)delta) <= 0.0f) body->set_can_sleep(true);
        if (p.released && !p.settled) {
            _smooth(p, body, new_tick, fraction);
            p.dent_pause -= (float)delta;
            if (new_tick) {
                const float speed = body->get_linear_velocity().length();
                const float depth = MIN(2.5f, 0.02f * p.speed * std::cbrt((float)p.samples));
                if (p.speed - speed > DENT_SPEED && depth > 0.3f && p.dent_pause <= 0.0f && !p.stamping && !p.striking && p.spec.softness <= 0.0f) {
                    p.dent_pause = 1.5f;
                    _dispatch_stamp(p, body->get_global_transform(), false, depth);
                }
                p.speed = speed;
                p.wake_pause -= 1.0f / 60.0f;
                if (speed > 0.6f && p.wake_pause <= 0.0f) {
                    p.wake_pause = 1.0f;
                    const auto box = [](const Piece &of) {
                        const MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(of.look_id));
                        return look ? look->get_global_transform().xform(look->get_aabb()) : AABB();
                    };
                    const AABB mine = box(p).grow(0.5f);
                    for (Piece &q : pieces) { // what may lie on it loses its support
                        RigidBody3D *other = &q == &p || !q.settled || q.merging ? nullptr : Object::cast_to<RigidBody3D>(ObjectDB::get_instance(q.body_id));
                        if (!other) continue;
                        if (other->get_global_position().y < body->get_global_position().y || !mine.intersects(box(q))) continue;
                        _settle(q, other, false);
                        q.still = 0.0f;
                        other->set_sleeping(false);
                    }
                }
            }
            // A heap that has been creeping for long is called at rest sooner: nobody watches it
            // any more, and every body awake in it costs a share of each physics step.
            p.restless += (float)delta;
            const float ease = CLAMP(p.restless / 4.0f, 1.0f, 3.0f);
            const bool slow = body->get_linear_velocity().length() < SETTLE_SPEED * ease && body->get_angular_velocity().length() < SETTLE_SPIN * ease;
            // A piece that floats is free to be pushed; one that only just began to fall is slow too.
            p.still = slow && !p.held && p.stir <= 0.0f && p.gravity_scale > 0.0f ? p.still + (float)delta : 0.0f;
            if (body->is_sleeping() || p.still > SETTLE_SECONDS) {
                if (!p.held && p.gravity_scale > 0.0f) {
                    _settle(p, body, true);
                    _smooth(p, body, true, 1.0f);
                    if (MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(p.look_id))) look->set_transform(Transform3D());
                }
            }
        }
        if (p.settled && p.spec.merges && !p.no_merge && !p.stamping && !p.striking && p.hits.empty())
            _dispatch_stamp(p, body->get_global_transform(), true, 0.0f);
        // The physics engine builds a block of triangles when it is first switched on: one a frame.
        if (p.settled && !p.stamping && !exact_built && p.exact_on < p.exact.size()) {
            exact_built = true;
            Object::cast_to<CollisionShape3D>(ObjectDB::get_instance(p.exact[p.exact_on++]))->set_disabled(false);
            if (p.exact_on == p.exact.size())
                for (const uint64_t id : p.hulls) Object::cast_to<CollisionShape3D>(ObjectDB::get_instance(id))->set_disabled(true);
        }
        const bool lost = p.lost;
        if (lost || (p.samples < SMALL_SAMPLES && !p.stamping && p.age > SMALL_LIFETIME && p.settled)) {
            body->queue_free();
            pieces.erase(pieces.begin() + (ptrdiff_t)i);
            continue;
        }
        i++;
    }
    ground_timer -= (float)delta;
    if (let_go || ground_timer <= 0.0f) { // the ground is there before the piece moves
        ground_timer = 0.2f;
        const uint64_t t3 = vivid_prof::now_usec();
        _update_ground();
        const uint64_t t4 = vivid_prof::now_usec();
        if (t4 - t3 > 4000) VIVID_LOG("[SLOW-DEBRIS] far ground ", (double)(t4 - t3) / 1000.0, " ms");
    }
}

void VividDebris::clear() {
    for (const Piece &p : pieces)
        if (Node *n = Object::cast_to<Node>(ObjectDB::get_instance(p.body_id))) n->queue_free();
    pieces.clear();
    if (!spawning.empty()) { spawning.clear(); fresh.clear(); in_flight = false; }
    for (Ground &g : grounds) _free_ground(g);
    grounds.clear();
    pending.clear();
}
