#include "vivid_debris.h"
#include "vivid_ground_statics.h"
#include "vivid_sparse_voxel_chunk.h"
#include "vivid_surface_nets_mesher.h"
#include "vivid_terrain_chunk.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_fluid.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"
#include "../../data/resources/vivid_biome_data.h"
#include "../world/vivid_gravity_zone.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/physics_material.hpp>
#include <godot_cpp/classes/physics_direct_body_state3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/physics_server3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/world3d.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <functional>
#include <memory>
#include <queue>
#include <thread>
#include <tuple>
#include <unordered_map>

using namespace godot;

namespace {

constexpr int64_t MAX_GRID = 24000000;  // samples of one piece's mesh grid (~100 MB)
constexpr size_t MAX_COLUMNS = 600000;  // a "piece" wider than this is the world itself
constexpr int MAX_SNAPSHOT_CHUNKS = 2048;

int64_t key_of(int x, int z) { return ((int64_t)x << 32) | (uint32_t)z; }
// A search that waits for tasks of its own pool can take the last worker from itself: these are
// threads of its own, for the second or less that a blow through a mountain takes.
void in_parallel(int p_count, const std::function<void(int)> &p_do) {
    const int threads = std::min(p_count, std::clamp((int)std::thread::hardware_concurrency() / 2 - 1, 1, 7));
    if (threads < 2) { for (int i = 0; i < p_count; i++) p_do(i); return; }
    std::atomic<int> next{ 0 };
    const auto work = [&] { for (int i = next++; i < p_count; i = next++) p_do(i); };
    std::vector<std::thread> crew;
    for (int i = 1; i < threads; i++) crew.emplace_back(work);
    work();
    for (std::thread &t : crew) t.join();
}

constexpr int CLEAR = 3; // samples of air kept around a piece in its grid

int floor_div(int a, int b) { return (int)std::floor((double)a / (double)b); }

template <typename Packed, typename T>
Packed pack(const std::vector<T> &p_from) {
    Packed out;
    out.resize((int64_t)p_from.size());
    if (!p_from.empty()) std::memcpy(out.ptrw(), p_from.data(), sizeof(T) * p_from.size());
    return out;
}

// ONE-COLLIDER: a piece keeps the same hulls lying and moving. They used to give way to its exact mesh
// at rest; every switch moved its surface by metres, and what lay in a hollow was shot out of it.
const std::vector<Vector3> &hull_dirs() {
    static const std::vector<Vector3> DIRS = [] {
        std::vector<Vector3> d;
        for (int x = -1; x <= 1; x++) for (int y = -1; y <= 1; y++) for (int z = -1; z <= 1; z++)
            if (x || y || z) d.push_back(Vector3((float)x, (float)y, (float)z).normalized());
        for (int i = 0; i < 24; i++) { // golden spiral
            const float y = 1.0f - 2.0f * ((float)i + 0.5f) / 24.0f, r = std::sqrt(1.0f - y * y), a = 2.39996323f * (float)i;
            d.push_back(Vector3(std::cos(a) * r, y, std::sin(a) * r));
        }
        return d;
    }();
    return DIRS;
}

struct HullBlock {
    int lo[3], hi[3];
    std::vector<Vector3> verts;   // of the mesh, in grid coordinates
    std::vector<Vector3> corners; // support points of what is solid in it
    float air = 0.0f;             // m3 the hull claims and the piece does not fill
    int solid = 0;
};

// Support points in fixed directions, and how much air the hull of them would take in.
void fit_hull(const std::vector<float> &p_d, int p_sx, int p_sy, HullBlock &r_b) {
    const std::vector<Vector3> &dirs = hull_dirs();
    std::vector<float> best(dirs.size(), -1e9f);
    std::vector<Vector3> who(dirs.size());
    const auto at = [&](int x, int y, int z) { return p_d[(size_t)((z * p_sy + y) * p_sx + x)]; };
    const auto take = [&](const Vector3 &p) {
        for (size_t k = 0; k < dirs.size(); k++) {
            const float s = p.dot(dirs[k]);
            if (s > best[k]) { best[k] = s; who[k] = p; }
        }
    };
    r_b.solid = 0;
    for (int z = r_b.lo[2]; z <= r_b.hi[2]; z++)
        for (int y = r_b.lo[1]; y <= r_b.hi[1]; y++)
            for (int x = r_b.lo[0]; x <= r_b.hi[0]; x++) {
                if (at(x, y, z) < 0.0f) continue;
                r_b.solid++;
                // Only the first and last of a row can be a corner.
                if (x > r_b.lo[0] && x < r_b.hi[0] && at(x - 1, y, z) >= 0.0f && at(x + 1, y, z) >= 0.0f) continue;
                take(Vector3((float)x, (float)y, (float)z));
            }
    if (r_b.solid == 0) return;
    for (const Vector3 &v : r_b.verts) take(v);
    const int64_t box = (int64_t)(r_b.hi[0] - r_b.lo[0] + 1) * (r_b.hi[1] - r_b.lo[1] + 1) * (r_b.hi[2] - r_b.lo[2] + 1);
    const int step = box > 60000 ? 3 : box > 8000 ? 2 : 1;
    int air = 0;
    for (int z = r_b.lo[2]; z <= r_b.hi[2]; z += step)
        for (int y = r_b.lo[1]; y <= r_b.hi[1]; y += step)
            for (int x = r_b.lo[0]; x <= r_b.hi[0]; x += step) {
                if (at(x, y, z) >= 0.0f) continue;
                const Vector3 p((float)x, (float)y, (float)z);
                bool in = true;
                for (size_t k = 0; k < dirs.size() && in; k++) in = p.dot(dirs[k]) < best[k] - 0.4f;
                air += in;
            }
    r_b.air = (float)air * (float)(step * step * step);
    r_b.corners.clear();
    float thin = 1e9f;
    Vector3 thin_dir(0, 1, 0);
    for (size_t k = 0; k < dirs.size(); k++) {
        if (std::find(r_b.corners.begin(), r_b.corners.end(), who[k]) == r_b.corners.end()) r_b.corners.push_back(who[k]);
        float least = 1e9f;
        for (const Vector3 &p : who) least = std::min(least, p.dot(dirs[k]));
        if (best[k] - least < thin) { thin = best[k] - least; thin_dir = dirs[k]; }
    }
    if (thin < 0.2f) { // a hull needs some thickness
        const size_t n = r_b.corners.size();
        for (size_t i = 0; i < n; i++) r_b.corners.push_back(r_b.corners[i] - thin_dir * 0.3f);
    }
}

// The edges of convex hulls as one mesh. The engine's own picture is a mesh for every hull: 30 ms on
// the main thread for a slab, and thousands of draw calls for a heap.
Ref<ArrayMesh> hull_lines(const std::vector<PackedVector3Array> &p_hulls) {
    std::vector<Vector3> ends;
    for (const PackedVector3Array &hull : p_hulls) {
        const Vector3 *p = hull.ptr();
        const int n = hull.size();
        std::vector<uint8_t> drawn((size_t)(n * n), 0);
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++)
                for (int k = j + 1; k < n; k++) { // a face, if all the rest is on one side of it
                    const Vector3 out = (p[j] - p[i]).cross(p[k] - p[i]).normalized();
                    if (out == Vector3()) continue;
                    bool over = false, under = false;
                    for (int m = 0; m < n && !(over && under); m++) {
                        const float d = out.dot(p[m] - p[i]);
                        over = over || d > 0.001f;
                        under = under || d < -0.001f;
                    }
                    if (over && under) continue;
                    for (const auto &e : { std::make_pair(i, j), std::make_pair(j, k), std::make_pair(i, k) }) {
                        uint8_t &seen = drawn[(size_t)(e.first * n + e.second)];
                        if (!seen) { ends.push_back(p[e.first]); ends.push_back(p[e.second]); }
                        seen = 1;
                    }
                }
    }
    Ref<ArrayMesh> mesh;
    if (ends.empty()) return mesh;
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = pack<PackedVector3Array>(ends);
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_LINES, arrays);
    return mesh;
}

// Halves the block that claims most air until the hulls follow the piece.
std::vector<HullBlock> fit_hulls(const std::vector<float> &p_d, int p_sx, int p_sy, std::vector<Vector3> &&p_verts, int p_most) {
    std::vector<HullBlock> blocks(1);
    HullBlock &whole = blocks[0];
    for (int k = 0; k < 3; k++) { whole.lo[k] = INT_MAX; whole.hi[k] = 0; }
    for (const Vector3 &v : p_verts)
        for (int k = 0; k < 3; k++) {
            whole.lo[k] = std::min(whole.lo[k], std::max(0, (int)std::floor(v[k])));
            whole.hi[k] = std::max(whole.hi[k], std::min((k == 1 ? p_sy : p_sx) - 1, (int)std::ceil(v[k])));
        }
    whole.verts = std::move(p_verts);
    fit_hull(p_d, p_sx, p_sy, whole);
    while ((int)blocks.size() < p_most) {
        size_t worst = 0;
        for (size_t i = 1; i < blocks.size(); i++) if (blocks[i].air > blocks[worst].air) worst = i;
        HullBlock &b = blocks[worst];
        if (b.air < 2.0f + 0.04f * (float)b.solid) break;
        int axis = 0;
        for (int k = 1; k < 3; k++) if (b.hi[k] - b.lo[k] > b.hi[axis] - b.lo[axis]) axis = k;
        if (b.hi[axis] - b.lo[axis] < 4) { b.air = 0.0f; continue; }
        const int mid = (b.lo[axis] + b.hi[axis]) / 2;
        HullBlock half[2];
        for (int s = 0; s < 2; s++) {
            for (int k = 0; k < 3; k++) { half[s].lo[k] = b.lo[k]; half[s].hi[k] = b.hi[k]; }
            (s ? half[s].lo : half[s].hi)[axis] = mid; // both have the samples of the plane between them
            for (const Vector3 &v : b.verts) if (s ? v[axis] >= (float)mid : v[axis] <= (float)mid) half[s].verts.push_back(v);
            fit_hull(p_d, p_sx, p_sy, half[s]);
        }
        blocks.erase(blocks.begin() + (ptrdiff_t)worst);
        for (HullBlock &h : half) if (h.solid > 0) blocks.push_back(std::move(h));
    }
    return blocks;
}

} // namespace

struct VividDebris::Task {
    struct Chunk {
        PackedFloat32Array heights; // empty: the chunk is not in the scene, the generator knows them
        VividVoxelEdits edits;
        std::vector<VividVoxelEdits::Blade> blades;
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
        const Chunk *c = chunk_at(x, z);
        if (c && !c->heights.is_empty()) {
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
        const Chunk *c = chunk_at(x, z);
        if (!c) return;
        c->edits.cut_column(x, z, r_out);
        for (const VividVoxelEdits::Blade &b : c->blades) { // BLADE: a run it crosses is two runs that touch
            if (std::abs(b.normal.y) < 1e-3f) continue;
            const float level = b.center.y - b.side(Vector3((float)x, b.center.y, (float)z)) / b.normal.y;
            if (!b.covers(Vector3((float)x, level, (float)z))) continue;
            int under = (int)std::floor(level);
            const auto upper = [&](int y) { return (b.side(Vector3((float)x, (float)y, (float)z)) >= 0.0f) == (b.normal.y > 0.0f); };
            if (upper(under)) under--; // the sample in the plane itself belongs to one side only
            else if (!upper(under + 1)) under++;
            if (std::min(c->edits.laid_at(x, under, z), c->edits.laid_at(x, under + 1, z)) > (float)b.time) continue; // ground heaped over the slit, on both its sides, is whole
            for (size_t k = 0; k < r_out.size(); k++) {
                const std::pair<int, int> r = r_out[k];
                if (r.first > under || r.second <= under) continue;
                r_out[k].second = under;
                r_out.insert(r_out.begin() + (ptrdiff_t)k + 1, { under + 1, r.second });
                break;
            }
        }
    }
    // Do two neighbouring columns hold together anywhere between these heights?
    bool linked(int ax, int az, int bx, int bz, int y0, int y1) const {
        const Chunk *c = chunk_at(ax, az);
        if (!c || c->blades.empty()) return true;
        for (int y = y0; y <= y1; y++) {
            const Vector3 a((float)ax, (float)y, (float)az), b((float)bx, (float)y, (float)bz);
            if (std::none_of(c->blades.begin(), c->blades.end(), [&](const VividVoxelEdits::Blade &q) { return q.parts(a, b) && std::min(c->edits.laid_at(ax, y, az), c->edits.laid_at(bx, y, bz)) <= (float)q.time; })) return true;
        }
        return false;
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
    int samples = 0;
    Vector3 centre;
    VividGroundSpec spec;
    std::shared_ptr<const Solid> solid;
    std::shared_ptr<const VividVoxelEdits> marks;
    std::vector<Hit> hits;
};

struct VividDebris::LandTask {
    Task land; // a snapshot of one chunk
    Vector2i coords;
    uint32_t revision = 0;
};

struct VividDebris::GroundTask {
    Task land; // a snapshot of one chunk
    PackedFloat32Array heights; // of it, before the edits; empty: the generator knows them
    Vector2i coords;
    uint32_t revision = 0;
    uint64_t ticket = 0;
};

struct VividDebris::StampTask {
    Task land; // a snapshot, not a search
    uint64_t body_id = 0;
    bool merge = false, crush = false;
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
    for (const VividVoxelEdits::Run &r : r_piece.whole ? *r_piece.whole : r_piece.runs) {
        if (r.x < ox || r.x >= ox + sx || r.z < oz || r.z >= oz + sx) continue;
        for (int y = std::max(r.y0, oy); y <= std::min(r.y1, oy + sy - 1); y++) mine[solid->at(r.x - ox, y - oy, r.z - oz)] = 1;
    }
    _keep_part(*solid, mine);
    if (r_piece.whole) { // its share of a giant: flat faces half way to the neighbours' middles
        const Vector3 own = r_piece.seeds[r_piece.share], first((float)ox, (float)oy, (float)oz);
        std::vector<std::pair<Vector3, float>> planes; // towards the neighbour, how far the face is
        for (size_t k = 0; k < r_piece.seeds.size(); k++) {
            if (k == r_piece.share) continue;
            const Vector3 to = r_piece.seeds[k] - own;
            planes.emplace_back(to.normalized(), 0.5f * to.length());
        }
        for (int z = 0; z < sx; z++)
            for (int y = 0; y < sy; y++)
                for (int x = 0; x < sx; x++) {
                    float &v = d[solid->at(x, y, z)];
                    if (v < 0.0f) continue;
                    const Vector3 q = first + Vector3((float)x, (float)y, (float)z) - own;
                    for (const auto &face : planes) v = std::min(v, face.second - q.dot(face.first));
                }
    }
    for (const VividVoxelEdits::Blade &b : marks->blades()) {
        b.flatten(d.data(), sx, sy, Vector3((float)ox, (float)oy, (float)oz), 1.0f);
        r_piece.clean = true;
    }
    r_piece.solid = solid;
    r_piece.marks = marks;
    _finish_piece(p_task.biome.ptr(), p_task.sharpness, r_piece);
}

// GIANT: hundreds of metres do not hold together as one block, nor fit one grid. Parted into big
// cells that move as one until they land; the faces between them are planes.
void VividDebris::_part_giant(Built &p_piece, std::vector<Built> &r_out) {
    int lo[3] = { INT_MAX, INT_MAX, INT_MAX }, hi[3] = { INT_MIN, INT_MIN, INT_MIN };
    int64_t samples = 0;
    for (const auto &r : p_piece.runs) {
        lo[0] = std::min(lo[0], r.x); hi[0] = std::max(hi[0], r.x);
        lo[1] = std::min(lo[1], r.y0); hi[1] = std::max(hi[1], r.y1);
        lo[2] = std::min(lo[2], r.z); hi[2] = std::max(hi[2], r.z);
        samples += r.y1 - r.y0 + 1;
    }
    const int64_t wide = std::max(hi[0] - lo[0], hi[2] - lo[2]) + 1, tall = hi[1] - lo[1] + 1;
    const int want = std::min(MAX_NEW_PIECES - 2, (int)(wide * wide * tall / GIANT_GRID));
    if (want < 2) { r_out.push_back(std::move(p_piece)); return; }
    // Middles spread through the piece itself: each new one as far as can be from the others.
    std::vector<Vector3> seeds, some;
    uint32_t dice = (uint32_t)(p_piece.runs[0].x * 73856093) ^ (uint32_t)(p_piece.runs[0].z * 19349663);
    const auto roll = [&](int64_t n) { dice = dice * 1664525u + 1013904223u; return (int64_t)((uint64_t)dice * (uint64_t)n >> 32); };
    for (int i = 0; i < 160; i++) {
        const auto &r = p_piece.runs[(size_t)roll((int64_t)p_piece.runs.size())];
        some.push_back(Vector3((float)r.x, (float)(r.y0 + roll(r.y1 - r.y0 + 1)), (float)r.z));
    }
    seeds.push_back(some[0]);
    while ((int)seeds.size() < want) {
        float best = -1.0f;
        Vector3 at;
        for (size_t i = seeds.size(); i < some.size(); i += 2) { // not the very farthest: cells of all sizes
            float near = 1e18f;
            for (const Vector3 &s : seeds) near = std::min(near, s.distance_squared_to(some[i]));
            if (near > best) { best = near; at = some[i]; }
        }
        seeds.push_back(at);
    }
    auto whole = std::make_shared<std::vector<VividVoxelEdits::Run>>(std::move(p_piece.runs));
    std::vector<Built> shares(seeds.size());
    for (const auto &r : *whole)
        for (size_t s = 0; s < seeds.size(); s++) { // the stretch of the column nearer to s than to any other
            float a = (float)r.y0, b = (float)r.y1;
            for (size_t k = 0; k < seeds.size() && a <= b; k++) {
                if (k == s) continue;
                const Vector3 to = seeds[k] - seeds[s], mid = (seeds[k] + seeds[s]) * 0.5f;
                const float flat = (mid.x - (float)r.x) * to.x + (mid.z - (float)r.z) * to.z; // y * to.y <= flat + mid.y * to.y
                if (std::abs(to.y) < 1e-3f) { if (flat < 0.0f) b = a - 1.0f; continue; }
                const float y = mid.y + flat / to.y;
                if (to.y > 0.0f) b = std::min(b, y); else a = std::max(a, y);
            }
            const int y0 = (int)std::ceil(a), y1 = (int)std::floor(b);
            if (y0 <= y1) { shares[s].runs.push_back({ r.x, r.z, y0, y1 }); shares[s].samples += y1 - y0 + 1; }
        }
    for (size_t s = 0; s < shares.size(); s++) {
        if (shares[s].runs.empty()) continue;
        shares[s].whole = whole;
        shares[s].seeds = seeds;
        shares[s].share = s;
        shares[s].spin = p_piece.spin;
        r_out.push_back(std::move(shares[s]));
    }
}

// Mesh, colliders and mass of a piece out of its grid.
void VividDebris::_finish_piece(const VividBiomeData *p_biome, float p_sharpness, Built &r_piece, bool p_look_only) {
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

    std::vector<Vector3> in_grid((size_t)count);
    for (int i = 0; i < count; i++) in_grid[(size_t)i] = verts[(size_t)i] + r_piece.centre - origin;
    const int most = r_piece.samples < 100 ? 2 : r_piece.samples < 1000 ? 5 : r_piece.samples < 8000 ? 16 : 32; // the engine builds them when the body enters the world: 40 took 3.3 ms
    if (!p_look_only) for (HullBlock &b : fit_hulls(g.d, sx, sy, std::move(in_grid), most)) {
        for (Vector3 &p : b.corners) p += origin - r_piece.centre;
        r_piece.hulls.push_back(pack<PackedVector3Array>(b.corners));
    }
    r_piece.vertices = pack<PackedVector3Array>(verts);
    float radius = 0.0f;
    for (const Vector3 &p : verts) radius = std::max(radius, p.length());
    if (!p_look_only && radius >= BIG_RADIUS && r_piece.samples >= BIG_SAMPLES) _shape_block(g, mesh.normals, r_piece);
    r_piece.cut = pack<PackedVector2Array>(cut);
    r_piece.rest = pack<PackedFloat32Array>(rest);
    // Packing the vertices is most of the price of a mesh, and the engine lets any thread do it; the
    // rendering server takes the bytes over on its own thread.
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = r_piece.vertices;
    arrays[Mesh::ARRAY_NORMAL] = r_piece.normals;
    arrays[Mesh::ARRAY_COLOR] = r_piece.colors;
    arrays[Mesh::ARRAY_TEX_UV] = r_piece.cut;
    arrays[Mesh::ARRAY_CUSTOM0] = r_piece.rest;
    arrays[Mesh::ARRAY_INDEX] = r_piece.indices;
    if (hulls_shown.load()) r_piece.lines = hull_lines(r_piece.hulls);
    r_piece.look.instantiate();
    r_piece.look->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(),
                                          (uint64_t)Mesh::ARRAY_CUSTOM_RGB_FLOAT << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT);
}

// What a block meets the world with: its surface in patches, a point for each, and its inertia.
void VividDebris::_shape_block(const Solid &g, const PackedVector3Array &p_normals, Built &r_piece) {
    const Vector3 *v = r_piece.vertices.ptr(), *n = p_normals.ptr();
    const int32_t *index = r_piece.indices.ptr();
    const int count = r_piece.vertices.size();
    auto shape = std::make_shared<vivid_blocks::Shape>();
    std::vector<float> area((size_t)count, 0.0f);
    for (int i = 0; i + 2 < r_piece.indices.size(); i += 3) {
        const float third = (v[index[i + 1]] - v[index[i]]).cross(v[index[i + 2]] - v[index[i]]).length() / 6.0f;
        for (int k = 0; k < 3; k++) area[(size_t)index[i + k]] += third;
    }
    float radius = 0.0f;
    for (int i = 0; i < count; i++) radius = std::max(radius, v[i].length());
    const float grain = shape->grain = std::clamp(radius / 6.0f, 1.5f, 12.0f);
    struct Patch { Vector3 turn; float area = 0.0f, most = -1e9f, out = -1.0f; int at = 0; };
    std::map<std::array<int, 4>, Patch> patches;
    std::vector<Patch *> of((size_t)count);
    for (int i = 0; i < count; i++) {
        const int axis = std::abs(n[i].x) > std::abs(n[i].y) ? (std::abs(n[i].x) > std::abs(n[i].z) ? 0 : 2) : (std::abs(n[i].y) > std::abs(n[i].z) ? 1 : 2);
        Patch &p = patches[{ (int)std::floor(v[i].x / grain), (int)std::floor(v[i].y / grain), (int)std::floor(v[i].z / grain), axis * 2 + (n[i][axis] > 0.0f) }];
        of[(size_t)i] = &p;
        p.turn += n[i] * area[(size_t)i];
        p.area += area[(size_t)i];
    }
    // The point that sticks out; of several, the one furthest out: a base reaches to its rim.
    for (int i = 0; i < count; i++) of[(size_t)i]->most = std::max(of[(size_t)i]->most, v[i].dot(of[(size_t)i]->turn.normalized()));
    for (int i = 0; i < count; i++) {
        Patch &p = *of[(size_t)i];
        if (v[i].dot(p.turn.normalized()) < p.most - 0.35f || v[i].length_squared() <= p.out) continue;
        p.out = v[i].length_squared();
        p.at = i;
    }
    for (const auto &e : patches)
        if (e.second.area > 0.05f) shape->points.push_back({ v[e.second.at], e.second.turn.normalized(), e.second.area, e.second.turn.length() / e.second.area });
    double xx = 0.0, yy = 0.0, zz = 0.0, xy = 0.0, xz = 0.0, yz = 0.0, all = 0.0;
    std::vector<Vector3> cubes;
    cubes.reserve((size_t)r_piece.samples);
    const Vector3 middle = r_piece.centre - Vector3((float)g.ox, (float)g.oy, (float)g.oz);
    for (int z = 0; z < g.sx; z++)
        for (int y = 0; y < g.sy; y++)
            for (int x = 0; x < g.sx; x++) {
                if (g.d[g.at(x, y, z)] < 0.0f) continue;
                const Vector3 p = Vector3((float)x, (float)y, (float)z) - middle;
                cubes.push_back(p);
                xx += p.x * p.x; yy += p.y * p.y; zz += p.z * p.z; xy += p.x * p.y; xz += p.x * p.z; yz += p.y * p.z;
                all += 1.0;
            }
    const auto part = [&](double p_v) { return (float)(p_v / all); };
    shape->unturn = Basis(part(yy + zz) + 0.2f, -part(xy), -part(xz), -part(xy), part(xx + zz) + 0.2f, -part(yz), -part(xz), -part(yz), part(xx + yy) + 0.2f).inverse();
    vivid_blocks::cut_up(cubes, *shape);
    r_piece.block = shape;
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
                if (!p_mine[i]) { if (was[i] >= 0.0f) d[i] = VividVoxelEdits::GONE; continue; }
                d[i] = std::max(d[i], 0.02f);
                if (x == 0 || y == 0 || z == 0 || x == sx - 1 || y == sy - 1 || z == sx - 1) continue;
                for (const ptrdiff_t step : steps) {
                    const size_t n = (size_t)((ptrdiff_t)i + step);
                    if (!p_mine[n] && was[n] >= 0.0f) { d[i] = std::min(d[i], -0.97f * VividVoxelEdits::GONE); break; }
                }
            }
}

// Shards around every blow: cells of jittered seeds, never more than there may be bodies.
void VividDebris::_crack(const Solid &g, const StrikeTask &p_task, const std::vector<Hit> &p_hits, bool p_changed, std::vector<int32_t> &label, std::unordered_map<int32_t, Vector3> &r_seeds) {
    const int sx = g.sx, sy = g.sy;
    const Vector3 origin((float)g.ox, (float)g.oy, (float)g.oz);
    label.assign(g.d.size(), 0);
    if (p_changed && p_task.spec.shard_size > 0.0f) {
        int32_t base = 1;
        for (const Hit &h : p_hits) {
            const bool landed = h.shape == BRUSH_CRACK; // all through, h.extents.x = how many shards
            if (!landed && h.shape != VividTerrainManager::BRUSH_SPHERE) continue;
            const float reach = landed ? (float)(sx + sy) * 1.5f : h.extents.x * 2.2f;
            const Vector3 c = h.centre - origin;
            const int x0 = std::max(1, (int)std::floor(c.x - reach)), x1 = std::min(sx - 2, (int)std::ceil(c.x + reach));
            const int y0 = std::max(1, (int)std::floor(c.y - reach)), y1 = std::min(sy - 2, (int)std::ceil(c.y + reach));
            const int z0 = std::max(1, (int)std::floor(c.z - reach)), z1 = std::min(sx - 2, (int)std::ceil(c.z + reach));
            int64_t inside = 0;
            for (int pass = 0; pass < 2; pass++) {
                // Never more shards than there may be bodies.
                const float cell = landed && h.extents.y > 0.0f ? std::max(p_task.spec.shard_size, h.extents.y) // BEND: a sheet, see _snap
                                          : std::max(p_task.spec.shard_size, std::cbrt((float)inside / (landed ? h.extents.x : 0.7f * (float)MAX_NEW_PIECES)));
                const int across = (int)std::ceil(2.0f * reach / cell) + 4;
                for (int z = z0; z <= z1; z++)
                    for (int y = y0; y <= y1; y++)
                        for (int x = x0; x <= x1; x++) {
                            const Vector3 q = Vector3((float)x, (float)y, (float)z) - c;
                            if (g.d[g.at(x, y, z)] < 0.0f || q.length_squared() > reach * reach) continue;
                            if (pass == 0) { inside++; continue; }
                            const int bx = (int)std::floor(q.x / cell), by = (int)std::floor(q.y / cell), bz = (int)std::floor(q.z / cell);
                            float best = 1e9f;
                            Vector3 nearest;
                            for (int k = 0; k < 27; k++) { // nearest of the jittered seeds
                                const int ix = bx + k % 3 - 1, iy = by + (k / 3) % 3 - 1, iz = bz + k / 9 - 1;
                                uint32_t n = (uint32_t)(ix * 73856093) ^ (uint32_t)(iy * 19349663) ^ (uint32_t)(iz * 83492791) ^ (uint32_t)(base * 7919);
                                n = (n ^ (n >> 13)) * 1274126177u;
                                const Vector3 seed(((float)ix + (float)(n & 255) / 255.0f) * cell, ((float)iy + (float)((n >> 8) & 255) / 255.0f) * cell,
                                                   ((float)iz + (float)((n >> 16) & 255) / 255.0f) * cell);
                                const float far = seed.distance_squared_to(q);
                                if (far >= best) continue;
                                best = far;
                                nearest = seed;
                                label[g.at(x, y, z)] = base + ((iz + across / 2) * across + iy + across / 2) * across + ix + across / 2;
                            }
                            r_seeds[label[g.at(x, y, z)]] = nearest + c;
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
    // PART: blades take nothing, they part. The slits of earlier ones that did not go through are
    // still there, and a new one may meet them.
    std::vector<Hit> eating;
    bool cracked = false;
    auto marks = std::make_shared<VividVoxelEdits>();
    marks->copy_from(*t->marks);
    for (const Hit &h : t->hits) {
        if (h.shape == BRUSH_CRACK) { cracked = true; continue; }
        if (h.shape == VividTerrainManager::BRUSH_BLADE) { marks->part(h.centre, Vector2(h.extents.x, h.extents.z), h.basis, VividEditBounds(), h.time); continue; }
        eating.push_back(h);
        if (h.shape == VividTerrainManager::BRUSH_SPHERE) { // a blast bites a small piece and throws it, it does not evaporate it
            for (size_t i = 0; i < g.d.size() && !cracked; i++)
                cracked = g.d[i] >= 0.0f && (origin + Vector3((float)(i % sx), (float)(i / sx % sy), (float)(i / ((size_t)sx * sy)))).distance_to(h.centre) < h.extents.x;
            const float bite = std::min(h.extents.x, 0.35f * std::cbrt((float)t->samples));
            eating.back().extents = Vector3(bite, bite, bite);
        }
        if (h.shape == VividTerrainManager::BRUSH_BOX) marks->carve_box(h.centre, h.extents, h.basis, VividEditBounds(), h.time);
        else marks->carve_sphere(h.centre, eating.back().extents.x, VividEditBounds(), h.time);
    }
    marks->keep_newest(MAX_MARKS);
    out.marks = marks;
    std::vector<VividVoxelEdits::Blade> blades = marks->blades();
    if (blades.size() > 16) blades.erase(blades.begin(), blades.end() - 16); // two bits each

    const std::vector<float> was = g.d;
    std::vector<uint32_t> sides(g.d.size(), 0u); // of each blade: 0 away from it, 1 and 2 its two sides
    std::vector<int32_t> owner(g.d.size(), -1); // part a sample belongs to, -1 = none
    std::vector<std::vector<uint32_t>> parts;
    const ptrdiff_t steps[6] = { 1, -1, sx, -sx, (ptrdiff_t)sx * sy, -(ptrdiff_t)sx * sy };
    const auto parted = [&](size_t a, size_t b) { // a blade between two neighbours
        const uint32_t x = sides[a] ^ sides[b];
        return (x & (x >> 1) & 0x55555555u) != 0u; // 1 against 2 somewhere
    };
    std::vector<int32_t> label; // which shard a sample belongs to; 0 = whole
    std::unordered_map<int32_t, Vector3> seeds; // of each shard, in the grid
    {
        VividVoxelEdits brush;
        for (const Hit &h : eating) {
            if (h.shape == VividTerrainManager::BRUSH_BOX) brush.carve_box(h.centre, h.extents, h.basis, VividEditBounds(), h.time);
            else brush.carve_sphere(h.centre, h.extents.x, VividEditBounds(), h.time);
        }
        brush.apply_to_grid(g.d.data(), sx, sy, origin, 1.0f);
        for (size_t i = 0; i < was.size() && !out.changed; i++) out.changed = was[i] >= 0.0f && g.d[i] < 0.0f;
        for (size_t k = 0; k < blades.size(); k++)
            for (int z = 0; z < sx; z++)
                for (int y = 0; y < sy; y++)
                    for (int x = 0; x < sx; x++) {
                        const Vector3 p = origin + Vector3((float)x, (float)y, (float)z);
                        const float far = blades[k].side(p);
                        if (std::abs(far) <= 1.01f && blades[k].covers(p)) sides[g.at(x, y, z)] |= (far >= 0.0f ? 1u : 2u) << (2 * k);
                    }
        _crack(g, *t, t->hits, cracked, label, seeds);

        for (size_t i = 0; i < g.d.size() && !mgr->shutting_down.load(); i++) {
            if (owner[i] >= 0 || g.d[i] < 0.0f) continue;
            const int32_t id = (int32_t)parts.size();
            std::vector<uint32_t> part(1, (uint32_t)i);
            owner[i] = id;
            for (size_t k = 0; k < part.size(); k++) {
                for (const ptrdiff_t step : steps) { // the grid's rim is air: never out of bounds
                    const size_t n = (size_t)((ptrdiff_t)part[k] + step);
                    if (owner[n] >= 0 || g.d[n] < 0.0f || label[n] != label[i] || parted(part[k], n)) continue;
                    owner[n] = id;
                    part.push_back((uint32_t)n);
                }
            }
            parts.push_back(std::move(part));
        }
    }
    out.changed = out.changed || parts.size() > 1;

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
            std::vector<uint8_t> mine(own->d.size(), 0);
            for (const uint32_t i : part)
                mine[own->at((int)i % sx - lo[0] + CLEAR, ((int)i / sx) % sy - lo[1] + CLEAR, (int)i / (sx * sy) - lo[2] + CLEAR)] = 1;
            _keep_part(*own, mine);
            if (!seeds.empty()) { // two shards meet in the plane half way between their seeds: flat faces, sharp edges
                const int32_t id = owner[part[0]];
                const Vector3 shift((float)(lo[0] - CLEAR), (float)(lo[1] - CLEAR), (float)(lo[2] - CLEAR));
                const auto across = [&](const Vector3 &p, int32_t a, int32_t b) { // metres into a's cell, away from b's
                    const Vector3 &sa = seeds.at(a), &sb = seeds.at(b);
                    return (p.distance_squared_to(sb) - p.distance_squared_to(sa)) / (2.0f * sa.distance_to(sb));
                };
                for (int z = 1; z < own->sx - 1; z++)
                    for (int y = 1; y < own->sy - 1; y++)
                        for (int x = 1; x < own->sx - 1; x++) {
                            const Vector3 p = shift + Vector3((float)x, (float)y, (float)z);
                            const Vector3i at(p);
                            if (at.x < 1 || at.y < 1 || at.z < 1 || at.x > sx - 2 || at.y > sy - 2 || at.z > sx - 2) continue;
                            const size_t i = g.at(at.x, at.y, at.z);
                            float &d = own->d[own->at(x, y, z)];
                            const bool here = owner[i] == id;
                            if (label[i] == 0 || (!here && d != VividVoxelEdits::GONE)) continue;
                            float deep = here ? 1e9f : 0.0f;
                            for (int k = 0; k < 27; k++) {
                                const size_t n = g.at(at.x + k % 3 - 1, at.y + (k / 3) % 3 - 1, at.z + k / 9 - 1);
                                if (label[n] == 0 || label[n] == label[i] || g.d[n] < 0.0f || (owner[n] == id) == here) continue;
                                const float far = std::max(0.02f, across(p, label[i], label[n]));
                                deep = here ? std::min(deep, far) : std::max(deep, far);
                            }
                            if (here && deep < 1e8f) d = std::min(d > 0.96f && d < 0.98f ? 1e9f : d, deep); // instead of half way
                            else if (!here && deep > 0.0f) d = -deep;
                        }
            }
            for (const VividVoxelEdits::Blade &b : blades) b.flatten(own->d.data(), own->sx, own->sy, Vector3((float)own->ox, (float)own->oy, (float)own->oz), 1.0f);
            Built piece;
            piece.solid = own;
            piece.marks = marks;
            piece.unit_mass = t->unit_mass;
            piece.spec = t->spec;
            piece.clean = std::any_of(t->hits.begin(), t->hits.end(), [](const Hit &h) { return h.shape == VividTerrainManager::BRUSH_BLADE; });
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
    } else if (t->crush) {
        // CRUSH: what the block has sunk through is powder. It goes out from under it and fills the
        // hollows beside: the block ends up lying on the ground and not on an edge.
        std::vector<float> gone(amount.size(), 0.0f);
        for (size_t i = 0; i < amount.size(); i++)
            if (amount[i] > 0.0f && ground[i] - under[i] > 0.15f && ground[i] - under[i] < t->depth) gone[i] = ground[i] - under[i];
        for (int z = 3; z < n - 3; z++)
            for (int x = 3; x < w - 3; x++) {
                const size_t i = at(x, z);
                if (gone[i] > 0.0f) { out.layers.push_back({ ox + x, oz + z, ground[i] - gone[i], ground[i] + 3.0f, false }); continue; }
                float around = 0.0f;
                for (int dz = -3; dz <= 3; dz++)
                    for (int dx = -3; dx <= 3; dx++) around += gone[at(x + dx, z + dz)] / 49.0f;
                if (amount[i] > 0.0f) around = std::min(around, under[i] - ground[i]);
                if (around > 0.12f) out.layers.push_back({ ox + x, oz + z, ground[i] - 1.0f, ground[i] + around, true });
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
    // In tiles: a cut through a mountain reads hundreds of thousands of columns.
    constexpr int TILE = 32;
    struct Tile { Column c[TILE * TILE]; bool read[TILE * TILE] = {}; };
    std::unordered_map<int64_t, std::unique_ptr<Tile>> tiles;
    int columns_read = 0;
    const auto tile_at = [&](int x, int z) -> Tile & {
        std::unique_ptr<Tile> &tile = tiles[key_of(floor_div(x, TILE), floor_div(z, TILE))];
        if (!tile) tile = std::make_unique<Tile>();
        return *tile;
    };
    const auto read = [&](Tile &tile, int x, int z) {
        const size_t i = (size_t)((z & (TILE - 1)) * TILE + (x & (TILE - 1)));
        Column &c = tile.c[i];
        t->solids(x, z, c.runs);
        c.mark.assign(c.runs.size(), 0);
        tile.read[i] = true;
    };
    Tile *last_tile = nullptr;
    int last_x = INT_MIN, last_z = INT_MIN;
    auto column = [&](int x, int z) -> Column & {
        const int tx = x >> 5, tz = z >> 5;
        if (!last_tile || tx != last_x || tz != last_z) { last_tile = &tile_at(x, z); last_x = tx; last_z = tz; }
        const size_t i = (size_t)((z & (TILE - 1)) * TILE + (x & (TILE - 1)));
        if (!last_tile->read[i]) { read(*last_tile, x, z); columns_read++; }
        return last_tile->c[i];
    };
    for (const Region &region : t->regions) { // wide ones by several threads
        const int64_t area = (int64_t)(region.hi.x - region.lo.x + 1) * (region.hi.y - region.lo.y + 1);
        if (area < 8000) continue;
        std::vector<std::pair<Vector2i, Tile *>> todo;
        for (int z = region.lo.y >> 5; z <= region.hi.y >> 5; z++)
            for (int x = region.lo.x >> 5; x <= region.hi.x >> 5; x++) todo.push_back({ Vector2i(x * TILE, z * TILE), &tile_at(x * TILE, z * TILE) });
        in_parallel((int)todo.size(), [&](int i) {
            if (mgr->shutting_down.load()) return;
            const Vector2i at = todo[(size_t)i].first;
            for (int z = std::max(at.y, region.lo.y); z <= std::min(at.y + TILE - 1, region.hi.y); z++)
                for (int x = std::max(at.x, region.lo.x); x <= std::min(at.x + TILE - 1, region.hi.x); x++)
                    if (!todo[(size_t)i].second->read[(size_t)((z & (TILE - 1)) * TILE + (x & (TILE - 1)))]) read(*todo[(size_t)i].second, x, z);
        });
        columns_read += (int)area;
    }

    // What a part mostly consists of: a hill of rock is not soil because its middle column is.
    const auto kind_of = [&](const Built &p) {
        float much[VividGroundMaterial::KIND_COUNT] = {};
        const size_t step = p.runs.size() / 200 + 1;
        for (size_t i = 0; i < p.runs.size(); i += step) {
            const auto &r = p.runs[i];
            const float h = t->height(r.x, r.z), tall = (float)(r.y1 - r.y0 + 1);
            for (int k = 0; k < 4; k++) much[t->biome->ground_kind_at((float)r.x, (float)r.z, h - (float)r.y0 - tall * ((float)k + 0.5f) / 4.0f)] += tall;
        }
        return (int)(std::max_element(much, much + VividGroundMaterial::KIND_COUNT) - much);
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
                                if (!t->linked(n.x, n.z, n.x + step.x, n.z + step.y, std::max(c.runs[j].first, run.first), std::min(c.runs[j].second, run.second))) continue;
                                // Bedrock, or a run an earlier fill already tied to it.
                                if (j == 0 || (c.mark[j] != 0 && c.mark[j] != id)) { tied[(size_t)id] = 1; break; }
                                if (c.mark[j] == id) continue;
                                c.mark[j] = id;
                                open.push_back(Node{ n.x + step.x, n.z + step.y, (int)j });
                            }
                        }
                    }
                    // Loose ground lying on a slit stays where it lies: there is nothing for it to fall off.
                    if (!tied[(size_t)id] && !piece.runs.empty()) {
                        if (t->specs[kind_of(piece)].loose()) {
                            size_t lies = 0;
                            for (const auto &r : piece.runs) {
                                const std::vector<std::pair<int, int>> &runs = column(r.x, r.z).runs;
                                for (size_t j = 1; j < runs.size(); j++) lies += runs[j].first == r.y0 && runs[j - 1].second == r.y0 - 1;
                            }
                            if (lies * 10 >= piece.runs.size() * 7) tied[(size_t)id] = 1;
                        }
                    }
                    if (!tied[(size_t)id]) found.push_back(std::move(piece));
                }
            }
        }
    }

    // Gone from the picture before the rest is judged.
    const auto drop_run = [&](const VividVoxelEdits::Run &r) {
        Column &c = column(r.x, r.z);
        for (size_t k = 0; k < c.runs.size(); k++) {
            if (c.runs[k].first != r.y0 || c.runs[k].second != r.y1) continue;
            c.runs.erase(c.runs.begin() + (ptrdiff_t)k);
            c.mark.erase(c.mark.begin() + (ptrdiff_t)k);
            break;
        }
    };
    for (const Built &piece : found) for (const auto &r : piece.runs) drop_run(r);

    // STATICS: what still holds on by a side, if the joint bears it.
    struct Beam { int x, z, y0, y1; bool pillar; };
    std::vector<Beam> beams;
    std::unordered_map<int64_t, std::vector<int>> beams_at;
    const auto spec_at = [&](int x, int z, float y) -> const VividGroundSpec & {
        return t->specs[t->biome->ground_kind_at((float)x, (float)z, t->height(x, z) - y)];
    };
    const auto add_beam = [&](int x, int z, int y0, int y1, bool pillar) {
        beams.push_back({ x, z, y0, y1, pillar });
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
                add_beam(x, z, wide + 1, top, true);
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
                    grow.push_back(add_beam(x, z, c.runs[k].first, c.runs[k].second, false));
                }
    while (!grow.empty() && (int)beams.size() < MAX_HANGING) {
        const Beam b = beams[(size_t)grow.back()];
        grow.pop_back();
        const Column &own = column(b.x, b.z);
        if (own.runs.size() == 2 && own.runs[0].second == b.y0 - 1) continue; // lies on its bed: what is behind it is not in doubt
        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) {
            Column &c = column(b.x + step.x, b.z + step.y);
            for (size_t k = 1; k < c.runs.size(); k++) {
                if (c.mark[k] == -1 || c.runs[k].first > b.y1 || c.runs[k].second < b.y0) continue;
                c.mark[k] = -1;
                grow.push_back(add_beam(b.x + step.x, b.z + step.y, c.runs[k].first, c.runs[k].second, false));
            }
        }
    }
    if ((int)beams.size() >= MAX_HANGING) vivid_log::write_fmt(vivid_log::LEVEL_WARN, "[DEBRIS] an overhang of more than %d columns is not judged", MAX_HANGING);
    if (!beams.empty() && (int)beams.size() < MAX_HANGING && !mgr->shutting_down.load()) {
        constexpr float WEIGHT = 9.8f; // N per kg: how strong ground is does not depend on a gravity zone
        std::vector<vivid_statics::Slab> slabs;
        std::vector<vivid_statics::Joint> joints;
        std::vector<float> bears; // Pa
        slabs.reserve(beams.size());
        for (const Beam &b : beams) {
            const VividGroundSpec &spec = spec_at(b.x, b.z, 0.5f * (float)(b.y0 + b.y1));
            const float tall = (float)(b.y1 - b.y0 + 1), mpa = spec.strength > 0.0f ? spec.strength : 1e6f;
            const int below = column(b.x, b.z).runs[0].second;
            // A needle stands up to a height; what only has a slit under it lies on its bed.
            const bool rests = b.pillar ? tall <= 2.0f + 4.0f * std::sqrt(mpa) : below == b.y0 - 1 && beams_at[key_of(b.x, b.z)].size() < 2;
            slabs.push_back({ b.x, b.z, b.y0, b.y1, tall * spec.density * WEIGHT, rests });
            bears.push_back(mpa * 1e6f);
        }
        for (size_t i = 0; i < beams.size(); i++) {
            const Beam &b = beams[i];
            for (const int k : beams_at[key_of(b.x, b.z)])
                if (beams[(size_t)k].y0 == b.y1 + 1) joints.push_back({ k, (int)i, 50.0f, 1e12f }); // across a slit, one on the other
            for (int s = 0; s < 4; s++) {
                const int nx = b.x + (s == 0) - (s == 1), nz = b.z + (s == 2) - (s == 3);
                int top = column(nx, nz).runs[0].second;
                const auto side = beams_at.find(key_of(nx, nz));
                if (side != beams_at.end())
                    for (const int k : side->second) {
                        const Beam &o = beams[(size_t)k];
                        if (o.pillar && o.y1 == top) top = o.y0 - 1; // a pillar is no bedrock
                        const int lo = std::max(b.y0, o.y0), hi = std::min(b.y1, o.y1);
                        if (k > (int)i && lo <= hi && t->linked(b.x, b.z, nx, nz, lo, hi)) joints.push_back({ (int)i, k, (float)(hi - lo + 1), std::min(bears[i], bears[(size_t)k]) });
                    }
                const int hi = std::min(top, b.y1);
                if (hi >= b.y0 && t->linked(b.x, b.z, nx, nz, b.y0, hi)) joints.push_back({ (int)i, -1, (float)(hi - b.y0 + 1), bears[i] });
            }
        }
        const std::vector<int> part_of = vivid_statics::broken_parts(slabs, joints, [mgr] { return mgr->shutting_down.load(); });
        std::map<int, std::vector<int>> gone;
        for (size_t i = 0; i < beams.size(); i++) if (part_of[i] >= 0) gone[part_of[i]].push_back((int)i);
        std::map<int, std::pair<Vector2, int>> roots; // where it broke, joints there
        for (const vivid_statics::Joint &j : joints) {
            if (!j.cut) continue;
            for (const int s : { j.a, j.b }) {
                if (s < 0 || part_of[(size_t)s] < 0) continue;
                auto &root = roots[part_of[(size_t)s]];
                root.first += Vector2((float)beams[(size_t)s].x, (float)beams[(size_t)s].z);
                root.second++;
            }
        }
        for (const auto &one : gone) {
            const std::vector<int> &part = one.second;
            Built piece;
            for (const int k : part) piece.runs.push_back({ beams[(size_t)k].x, beams[(size_t)k].z, beams[(size_t)k].y0, beams[(size_t)k].y1 });
            for (const auto &r : piece.runs) { // a pillar is the top of the bedrock run
                Column &c = column(r.x, r.z);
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
            if (high - low > 2.0f * std::min(size.x, size.y)) piece.spin = size.x < size.y ? Vector3(0, 0, 0.5f) : Vector3(0.5f, 0, 0);
            else if (roots.count(one.first)) { // it goes down about the edge it broke from
                const Vector2 out = 0.5f * (lo + hi) - roots[one.first].first / (float)roots[one.first].second;
                if (out.length() > 1.0f) piece.spin = Vector3(out.x, 0, out.y).normalized().cross(Vector3(0, -1, 0)) * 0.3f;
            }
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
        const int kind = kind_of(piece);
        if (!t->specs[kind].loose() || samples <= 27) { _part_giant(piece, parts); continue; }
        const int cell = std::max(3, (int)std::ceil(std::cbrt((double)samples / (double)MAX_NEW_PIECES)));
        // Lumps of all shapes: cells around points thrown at random, not a grid of cubes.
        const auto middle_of = [&](int cx, int cy, int cz) {
            const uint32_t h = (uint32_t)(cx * 73856093) ^ (uint32_t)(cy * 19349663) ^ (uint32_t)(cz * 83492791);
            const auto off = [&](uint32_t salt) { uint32_t v = (h ^ salt) * 2654435761u; v ^= v >> 15; v *= 2246822519u; return (float)((v >> 8) & 0xffff) / 65536.0f; };
            return Vector3((float)cx + off(0x1f3u), (float)cy + off(0x9e1u), (float)cz + off(0x5b7u)) * (float)cell;
        };
        const auto lump_of = [&](int x, int y, int z) {
            const Vector3 p((float)x, (float)y, (float)z);
            const int cx = floor_div(x, cell), cy = floor_div(y, cell), cz = floor_div(z, cell);
            std::tuple<int, int, int> nearest;
            float best = 1e18f;
            for (int k = 0; k < 27; k++) {
                const int nx = cx + k % 3 - 1, ny = cy + k / 3 % 3 - 1, nz = cz + k / 9 - 1;
                const float far = middle_of(nx, ny, nz).distance_squared_to(p);
                if (far < best) { best = far; nearest = { nx, ny, nz }; }
            }
            return nearest;
        };
        std::map<std::tuple<int, int, int>, Built> clumps;
        for (const auto &r : piece.runs) {
            for (int y = r.y0; y <= r.y1;) {
                const auto lump = lump_of(r.x, y, r.z);
                int end = y;
                while (end < r.y1 && lump_of(r.x, end + 1, r.z) == lump) end++;
                Built &c = clumps[lump];
                c.runs.push_back({ r.x, r.z, y, end });
                c.samples += end - y + 1;
                y = end + 1;
            }
        }
        for (auto &c : clumps) parts.push_back(std::move(c.second));
    }

    // Everything found leaves the terrain; only the largest ones get a body.
    std::sort(parts.begin(), parts.end(), [](const Built &a, const Built &b) { return a.samples > b.samples; });
    int bodies = 0;
    while (bodies < std::min((int)parts.size(), MAX_NEW_PIECES) && parts[(size_t)bodies].samples >= CRUMB_SAMPLES) bodies++;
    const uint64_t t1 = vivid_prof::now_usec();
    in_parallel(bodies, [&](int i) { if (!mgr->shutting_down.load()) _build_piece(*t, parts[(size_t)i]); });
    if (vivid_prof::now_usec() - t1 > 100000)
        vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[DEBRIS] found in %.0f ms, %d bodies built in %.0f ms", (double)(t1 - t0) / 1000.0, bodies, (double)(vivid_prof::now_usec() - t1) / 1000.0);
    for (Built &part : parts) // whose blow it was
        for (const Region &r : t->regions) {
            const Vector3 away = (r.blow.at - part.centre).abs();
            if (part.vertices.size() == 0 || (r.blow.burst <= 0.0f && r.blow.momentum == Vector3())) continue;
            const float half = 0.5f * (float)std::max(part.solid->sx, part.solid->sy);
            if (r.blow.burst > 0.0f ? away.length() < half + r.blow.reach
                                    : (part.centre.x > (float)r.lo.x && part.centre.x < (float)r.hi.x && part.centre.z > (float)r.lo.y && part.centre.z < (float)r.hi.y))
                part.blows.push_back(r.blow);
        }
    // The rest is rubble: it drops onto the ground below and slumps, or a pillar would stand again.
    struct Pile { int x, z; float ground, amount; };
    std::unordered_map<int64_t, Pile> piles;
    const auto pile_at = [&](int x, int z, float below) -> Pile & {
        const auto at = piles.try_emplace(key_of(x, z), Pile{ x, z, 0.0f, 0.0f });
        if (at.second) {
            const Column &c = column(x, z);
            int top = c.runs[0].second;
            // The highest run it could lie on or lean against: under a slit there is no room for it.
            for (const auto &run : c.runs) if ((float)run.first < below) top = std::max(top, run.second);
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
    // SLUMP: once nothing falls any more, soil dug too steep runs down.
    std::vector<std::vector<VividVoxelEdits::Layer>> steps;
    if (parts.empty()) {
        const auto soil_at = [&](int x, int z) {
            vivid_statics::Soil s;
            s.natural = t->height(x, z);
            s.top = s.hard = t->ground(x, z);
            const VividGroundSpec &spec = spec_at(x, z, s.natural - 0.1f);
            if (spec.repose >= 90.0f) return s;
            const auto *edited = t->chunk_at(x, z);
            s.slope = std::tan(Math::deg_to_rad(spec.repose));
            const int first = column(x, z).runs.back().first;
            const bool dust = spec.loose() && t->biome->ground_kind_at((float)x, (float)z, 0.1f) == VividGroundMaterial::DUST;
            const bool all = spec_at(x, z, s.natural - 30.0f).repose < 90.0f; // no rock under it
            s.hard = std::min(s.top, std::max(s.natural - (all ? 60.0f : dust ? 8.0f : t->biome->soil_depth_at((float)x, (float)z)), first == INT_MIN ? -1e6f : (float)first));
            s.grip = 4.0f * spec.strength * 1e6f / (spec.density * 9.8f);
            s.whole = edited ? edited->edits.heap_base(x, z, s.top) : s.top; // what was heaped here is loose all through
            s.hard = std::min(s.hard, s.whole);
            return s;
        };
        vivid_statics::SoilMap soil;
        std::vector<int64_t> open;
        for (const Region &region : t->regions)
            for (int z = region.lo.y; z <= region.hi.y; z++)
                for (int x = region.lo.x; x <= region.hi.x; x++)
                    if (column(x, z).runs.back().second < (int)std::floor(t->height(x, z)))
                        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) open.push_back(key_of(x + step.x, z + step.y));
        std::sort(open.begin(), open.end());
        open.erase(std::unique(open.begin(), open.end()), open.end());
        for (const int passes : { 2, 3, 4, 6, 8, 12, 20, 40 }) {
            if (open.empty() || mgr->shutting_down.load()) break;
            std::unordered_map<int64_t, float> before;
            for (const auto &s : soil) before[s.first] = s.second.top;
            vivid_statics::slump(soil, open, passes, soil_at);
            std::vector<VividVoxelEdits::Layer> step;
            for (const auto &s : soil) {
                const auto at = before.find(s.first);
                const float from = at == before.end() ? s.second.was : at->second, to = s.second.top;
                if (std::abs(to - from) < 0.04f) continue;
                const int x = (int)(s.first >> 32), z = (int)(int32_t)(uint32_t)s.first;
                if (to < from) step.push_back({ x, z, to, from + 2.0f, false });
                else step.push_back({ x, z, from - 1.0f, to, true });
            }
            if (!step.empty()) steps.push_back(std::move(step));
        }
    }
    if (!steps.empty())
        vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[DEBRIS] soil runs down: %d column(s) in %d step(s), %.1f ms on a worker",
                             (int)steps.back().size(), (int)steps.size(), (double)(vivid_prof::now_usec() - t0) / 1000.0);
    // CAUSE: of several blows the newest, it is the one that made the last side come free.
    const auto cause_at = [&](const Vector2i &p_lo, const Vector2i &p_hi) {
        uint32_t cause = 0, any = 0;
        for (const Region &r : t->regions) {
            any = std::max(any, r.blow.cause);
            if (p_lo.x <= r.hi.x && p_hi.x >= r.lo.x && p_lo.y <= r.hi.y && p_hi.y >= r.lo.y) cause = std::max(cause, r.blow.cause);
        }
        return cause ? cause : any;
    };
    uint32_t newest = 0;
    for (Built &part : parts) {
        Vector2i lo(INT_MAX, INT_MAX), hi(INT_MIN, INT_MIN);
        for (const VividVoxelEdits::Run &r : part.runs) { lo = lo.min(Vector2i(r.x, r.z)); hi = hi.max(Vector2i(r.x, r.z)); }
        newest = std::max(newest, part.cause = cause_at(lo, hi));
        for (VividVoxelEdits::Run &r : part.runs) r.cause = part.cause;
    }
    if (rubble) for (VividVoxelEdits::Layer &l : rubble->rubble) l.cause = newest;
    for (auto &step : steps) for (VividVoxelEdits::Layer &l : step) l.cause = cause_at(Vector2i(l.x, l.z), Vector2i(l.x, l.z));
    // What each chunk loses, sorted here: the main thread only hands it over.
    std::map<std::pair<int, int>, std::vector<VividVoxelEdits::Run>> gone_from;
    {
        const int cs = t->chunk_size, halo = (int)std::ceil(VividSparseVoxelChunk::max_grid_halo_world(cs));
        for (const Built &part : parts)
            for (const VividVoxelEdits::Run &r : part.runs)
                for (int cz = floor_div(r.z - halo, cs); cz <= floor_div(r.z + halo, cs); cz++)
                    for (int cx = floor_div(r.x - halo, cs); cx <= floor_div(r.x + halo, cs); cx++) gone_from[{ cx, cz }].push_back(r);
    }
    if (!parts.empty()) {
        vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[DEBRIS] %d piece(s), largest %d m3, %d column(s) broke off by weight, %d columns read, %.1f ms on a worker",
                             (int)parts.size(), parts[0].samples, broke, columns_read, (double)(vivid_prof::now_usec() - t0) / 1000.0);
    }

    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.result = std::move(parts);
        mgr->debris.result_slides = std::move(steps);
        mgr->debris.result_gone.assign(gone_from.begin(), gone_from.end());
        mgr->debris.result_ready = true;
    }
    t.reset(); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

// ===== MAIN THREAD =====

bool VividDebris::_thrown(const std::vector<VividBlow> &p_blows, const Vector3 &p_at, float p_mass, float p_radius, float p_softness, Vector3 &r_velocity, Vector3 &r_spin) {
    Vector3 v, spin;
    for (const VividBlow &b : p_blows) {
        const Vector3 arm = p_at - b.at;
        Vector3 give = b.momentum;
        if (b.burst > 0.0f) give += (arm.length() > 0.01f ? arm.normalized() : Vector3(0, 1, 0)) * b.burst * CLAMP(1.5f - MAX(0.0f, arm.length() - p_radius) / b.reach, 0.0f, 1.0f);
        v += give / p_mass;
        // Where it lands on the body: as far out as the body reaches, never past it.
        const Vector3 lever = (b.at - p_at).limit_length(0.6f * p_radius);
        spin += lever.cross(b.momentum) / (0.4f * p_mass * p_radius * p_radius);
    }
    // Soft ground crumbles under the blow instead of flying off like a stone.
    const float firm = 1.0f - p_softness;
    v *= firm;
    spin *= firm;
    r_velocity = v.limit_length(MAX_THROW * firm);
    r_spin = spin.limit_length(MAX_SPIN);
    return r_velocity.length() > 0.4f;
}

void VividDebris::_push(Piece &p_piece, RigidBody3D *p_body, const Vector3 &p_velocity, const Vector3 &p_spin) {
    _set_motion(p_piece, p_body, _velocity(p_piece, p_body) + p_velocity, _turning(p_piece, p_body) + p_spin);
    p_piece.speed = _velocity(p_piece, p_body).length(); // given, not got from a collision: SQUEEZED
}

void VividDebris::_let_go(Piece &p_piece, RigidBody3D *p_body) {
    p_piece.released = true;
    if (p_piece.shape) p_body->set_freeze_mode(RigidBody3D::FREEZE_MODE_KINEMATIC);
    else p_body->set_freeze_enabled(false);
    p_body->set_sleeping(false); // one that REWIND stopped in the air is asleep for the engine
    Vector3 v, spin;
    _thrown(p_piece.blows, p_body->get_global_position(), p_body->get_mass(), p_piece.radius, p_piece.spec.softness, v, spin);
    p_piece.blows.clear();
    v += p_piece.drive;
    p_piece.drive = Vector3();
    _set_motion(p_piece, p_body, v, p_piece.spin + spin);
    p_piece.speed = v.length();
    if (const auto life = lives.find(p_piece.life); life != lives.end()) life->second.let_go = manager->world_time;
    _stands(p_piece, p_body);
    p_piece.slick_from = p_body->get_global_position();
    p_piece.stir = MIN(p_piece.stir, 0.3f); // the ground it stands on is as it will be
    p_piece.before = p_piece.now = p_body->get_global_transform();
    p_piece.slack = Vector3();
}

void VividDebris::request_check(const Vector2i &p_min, const Vector2i &p_max, const VividBlow &p_blow) {
    if (manager->is_editor_mode || manager->shutting_down.load()) return;
    pending.push_back({ p_min, p_max, p_blow });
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
        if (!p.released) { p.stir = STIR_SECONDS; continue; }
        if (p.buried && _in_ground(body)) continue;
        const Vector2i lo((int)std::floor(at.x - p.radius), (int)std::floor(at.z - p.radius)), hi((int)std::ceil(at.x + p.radius), (int)std::ceil(at.z + p.radius));
        std::vector<Vector2i> under;
        const int cs = manager->chunk_size;
        for (int z = floor_div(lo.y, cs); z <= floor_div(hi.y, cs); z++)
            for (int x = floor_div(lo.x, cs); x <= floor_div(hi.x, cs); x++) under.push_back(Vector2i(x * cs, z * cs));
        _wait_for_chunks(p, under);
        p.no_merge = false;
        // It may well lie as firmly as before. One still awake may come to rest all the same and is asked
        // then: held awake by every edit around, a heap that melts into the land never slept.
        p.unsure = p.dug = true;
        if (p.settled) p.grounded = false;
        else body->set_sleeping(false);
    }
}

// Copies one edited chunk for a worker; the untouched land needs no copy, the generator knows it.
void VividDebris::_snapshot(Task &r_task, const Vector2i &p_chunk) const {
    const int full = (manager->chunk_size + 1) * (manager->chunk_size + 1);
    const std::shared_ptr<VividVoxelEdits> edits = manager->edits_of(p_chunk);
    if (!edits || edits->is_empty()) return;
    auto copy = std::make_unique<Task::Chunk>();
    const VividTerrainChunk *chunk = manager->active_chunks.has(p_chunk) ? manager->active_chunks[p_chunk] : nullptr;
    if (chunk && chunk->get_cached_heightmap().size() == full) copy->heights = chunk->get_cached_heightmap();
    copy->edits.copy_from(*edits);
    copy->blades = copy->edits.blades();
    r_task.chunks[{ p_chunk.x, p_chunk.y }] = std::move(copy);
}

void VividDebris::strike(int p_shape, const Vector3 &p_centre, const Vector3 &p_extents, const Basis &p_basis, double p_time, const VividBlow &p_blow) {
    const VividEditBounds b = p_shape == VividTerrainManager::BRUSH_BLADE ? VividVoxelEdits::blade_bounds(p_centre, Vector2(p_extents.x, p_extents.z), p_basis) :
                              p_shape == VividTerrainManager::BRUSH_BOX ? VividVoxelEdits::box_bounds(p_centre, p_extents, p_basis)
                                                                        : VividVoxelEdits::sphere_bounds(p_centre, p_extents.x);
    for (Piece &p : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || p.merging) continue;
        const Transform3D xf = body->get_global_transform();
        const Vector3 near = xf.origin.clamp(Vector3(b.min_voxel), Vector3(b.max_voxel));
        if (near.distance_to(xf.origin) > p.radius) { // out of the brush, not out of the blast
            Vector3 v, spin;
            if (!p.released || p.gravity_scale <= 0.0f || p_blow.burst <= 0.0f || near.distance_to(xf.origin) > p.radius + p_blow.reach ||
                !_thrown({ p_blow }, xf.origin, body->get_mass(), p.radius, p.spec.softness, v, spin)) continue;
            if (p.settled) _settle(p, body, false);
            p.still = 0.0f;
            body->set_sleeping(false);
            _push(p, body, v, Vector3());
            continue;
        }
        Hit h;
        h.shape = p_shape;
        h.centre = p.centre + xf.affine_inverse().xform(p_centre);
        h.extents = p_extents;
        h.basis = xf.basis.inverse() * p_basis;
        h.time = p_time;
        h.blow = p_blow;
        p.hits.push_back(h);
    }
}

void VividDebris::_dispatch_strike(Piece &p_piece) {
    if (held) return; // REWIND: the hits wait
    StrikeTask *t = memnew(StrikeTask);
    t->manager_id = manager->get_instance_id();
    t->body_id = p_piece.body_id;
    t->biome = manager->biome_data;
    t->sharpness = manager->surface_nets_sharpness;
    t->unit_mass = p_piece.unit_mass;
    t->samples = p_piece.samples;
    t->centre = p_piece.centre;
    t->spec = p_piece.spec;
    t->solid = p_piece.solid;
    t->marks = p_piece.marks;
    t->hits.swap(p_piece.hits);
    p_piece.striking = true;
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_strike, t);
}

void VividDebris::_dispatch_stamp(Piece &p_piece, const Transform3D &p_at, bool p_merge, float p_depth, bool p_crush) {
    if (held) return; // REWIND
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
    t->crush = p_crush;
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
    p_piece.shell = false;
    for (const auto &c : seen) {
        const Vector2i coords(c.first.first, c.first.second);
        if (!manager->active_chunks.has(coords)) {
            p_piece.shell = true;
            p_piece.shell_stamp = manager->far_terrain.edit_stamp();
            manager->far_terrain.hurry();
            continue;
        }
        const VividTerrainChunk *chunk = manager->active_chunks[coords];
        if (chunk && chunk->sparse_voxel_chunk) p_piece.waiting.emplace_back(coords, chunk->sparse_voxel_chunk->asked_edit_revision);
    }
}

void VividDebris::_apply_struck() {
    const uint64_t t0 = vivid_prof::now_usec();
    for (bool first = true;; first = false) { // the rest waits for the next frame
        if (first ? !manager->take_turn(struck_waited) : vivid_prof::now_usec() - t0 >= SPAWN_BUDGET_USEC / 2 || !manager->share_left()) break;
        if (breaking.body_id == 0) {
            std::lock_guard<std::mutex> lock(result_mutex);
            if (struck.empty()) break;
            breaking = std::move(struck.front());
            struck.erase(struck.begin());
        }
        // The shards are made a few per frame while the piece still flies whole, then all take its place at once.
        if (breaking.changed && shards.size() < breaking.parts.size()) {
            if (!ObjectDB::get_instance(breaking.body_id)) { _drop_shards(); continue; }
            shards.push_back(_make(breaking.parts[shards.size()]));
            continue;
        }
        const uint64_t swap0 = vivid_prof::now_usec();
        const Struck r = std::move(breaking);
        breaking = Struck();
        std::vector<Piece> made;
        made.swap(shards);
        const auto old = std::find_if(pieces.begin(), pieces.end(), [&](const Piece &p) { return p.body_id == r.body_id; });
        RigidBody3D *body = old == pieces.end() ? nullptr : Object::cast_to<RigidBody3D>(ObjectDB::get_instance(r.body_id));
        if (!body) {
            shards.swap(made);
            _drop_shards();
            continue;
        }
        old->striking = false;
        old->marks = r.marks;
        if (const auto life = lives.find(old->life); life != lives.end()) life->second.marks = r.marks;
        std::vector<VividBlow> blows;
        uint32_t cause = old->cause; // of the shards: whoever struck last; one that broke by itself keeps its own
        for (const Hit &h : r.hits) {
            blows.push_back(h.blow);
            if (h.blow.cause) manager->blows.link(h.blow.cause, old->cause);
            cause = MAX(cause, h.blow.cause);
        }
        if (!r.changed) {
            Vector3 v, spin;
            if (!old->released) old->blows.insert(old->blows.end(), blows.begin(), blows.end());
            else if (_thrown(blows, body->get_global_position(), body->get_mass(), old->radius, old->spec.softness, v, spin)) {
                if (old->settled) _settle(*old, body, false);
                old->still = 0.0f;
                body->set_sleeping(false);
                _push(*old, body, v, spin);
            }
            continue;
        }
        const Piece was = *old;
        const Transform3D xf = was.shape ? was.block.at : body->get_global_transform();
        const Vector3 v = _velocity(was, body), spin = _turning(was, body);
        _over(was, body);
        pieces.erase(old);
        body->queue_free();
        body->set_collision_layer(vivid_layers::NONE); // gone for physics at once
        body->set_collision_mask(vivid_layers::NONE);
        body->hide();
        for (Piece &shard : made) {
            const Vector3 arm = xf.basis.xform(shard.centre - was.centre);
            shard.cause = cause;
            Piece *p = _place(std::move(shard), Transform3D(xf.basis, xf.origin + arm));
            lives[p->life].parent = was.life;
            p->cut = was.cut;
            p->grounded = was.grounded;
            p->waiting = was.waiting;
            p->wait = was.wait;
            p->hits = was.hits;
            p->released = was.released;
            p->blows = was.blows;
            p->blows.insert(p->blows.end(), blows.begin(), blows.end());
            if (!was.released) continue;
            RigidBody3D *b = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p->body_id));
            _let_go(*p, b);
            _push(*p, b, v + spin.cross(arm), spin);
        }
        const float reach = was.radius;
        _stir(Vector2i((int)(xf.origin.x - reach), (int)(xf.origin.z - reach)), Vector2i((int)(xf.origin.x + reach), (int)(xf.origin.z + reach)), xf.origin.y);
        VIVID_LOG("[DEBRIS] a piece of ", was.samples, " m3 struck: ", (int)r.parts.size(), " left, swapped in ", (double)(vivid_prof::now_usec() - swap0) / 1000.0, " ms");
    }
}

void VividDebris::_drop_shards() {
    for (const Piece &p : shards)
        if (Node *n = Object::cast_to<Node>(ObjectDB::get_instance(p.body_id))) n->queue_free();
    shards.clear();
    breaking = Struck();
}

void VividDebris::_apply_stamped() {
    std::vector<Stamped> done;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        if (stamped.empty() || !manager->take_turn(stamped_waited)) return;
        done.push_back(std::move(stamped.front())); // one a frame: each cuts into every chunk around it
        stamped.erase(stamped.begin());
    }
    for (Stamped &r : done) {
        for (Piece &p : pieces) {
            if (p.body_id != r.body_id) continue;
            p.stamping = false;
            if (r.merge && !p.settled) break; // something moved it meanwhile
            if (r.layers.empty()) { // it lies on another piece: once more when that one is gone
                p.no_merge = p.no_merge || r.merge;
                p.merge_wait = 0.5f;
                break;
            }
            for (VividVoxelEdits::Layer &l : r.layers) l.cause = p.cause;
            manager->add_terrain_layers(r.layers);
            if (r.merge) {
                std::vector<Vector2i> columns;
                Vector2i lo(INT_MAX, INT_MAX), hi(INT_MIN, INT_MIN);
                for (const auto &l : r.layers) {
                    columns.push_back(Vector2i(l.x, l.z));
                    lo = lo.min(columns.back());
                    hi = hi.max(columns.back());
                }
                _wait_for_chunks(p, columns);
                // HEAP-CHECK: the ground may have gone from under the heap while it was worked out.
                pending.push_back({ lo, hi, VividBlow::of(p.cause) });
                p.merging = true;
                if (const RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id))) _over(p, body);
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

// BURIED: a heavier piece has pressed this one through the surface. A triangle mesh has no inside:
// from there it would fall for ever. It stays where it is, driven into the ground.
bool VividDebris::_in_ground(const RigidBody3D *p_body) const {
    const Vector3 at = p_body->get_global_position();
    return manager->solid_at(at) && manager->solid_at(at + Vector3(0, 1, 0));
}

VividDebris::Piece *VividDebris::_piece_of(uint64_t p_body_id) {
    for (Piece &p : pieces) if (p.body_id == p_body_id) return &p;
    return nullptr;
}

// PROPS: engines let a whole group of touching bodies sleep and wake it through its contacts. Here a
// piece at rest is static, so what counts is what it lies on. It used to be asked again whenever
// anything stirred beside it, by a trial move of all its hulls (up to 17 ms), and the answer was as
// often as not "falls": a heap kept itself awake for good.
void VividDebris::_note_props(Piece &p_piece, RigidBody3D *p_body) {
    if (p_piece.shape) { // its own solver knows; the lists are with the worker while it steps, so call it right after an answer
        const Vector3 up = -p_piece.block.pull.normalized();
        std::vector<Prop> all;
        for (const auto *touches : { &p_piece.block.land, &p_piece.block.other })
            for (const vivid_blocks::Touch &t : *touches) {
                if (!t.on || t.push <= 0.0f) continue;
                Prop prop;
                if (t.with == vivid_blocks::LAND) {
                    if (t.n.dot(up) < 0.3f) continue;
                    prop.at = t.spot;
                    prop.into = -t.n;
                } else {
                    const Piece *on = _piece_of(t.with);
                    if (!on || on->block.at.basis.xform(t.n).dot(up) < 0.3f) continue;
                    prop.with = t.with;
                    prop.local = t.spot;
                    prop.at = on->block.at.xform(t.spot);
                }
                all.push_back(prop);
            }
        p_piece.props.clear();
        const size_t step = all.size() / (size_t)MOST_PROPS + 1;
        for (size_t i = 0; i < all.size(); i += step) p_piece.props.push_back(all[i]);
        return;
    }
    PhysicsDirectBodyState3D *state = PhysicsServer3D::get_singleton()->body_get_direct_state(p_body->get_rid());
    if (!state) return;
    const Vector3 up = -state->get_total_gravity().normalized();
    std::vector<Prop> props;
    float steep = -0.2f; // wedged between walls: they are what holds it
    for (int i = 0; i < state->get_contact_count(); i++) if (state->get_contact_local_normal(i).dot(up) >= 0.3f) steep = 0.3f;
    for (int i = 0; i < state->get_contact_count(); i++) {
        if (state->get_contact_local_normal(i).dot(up) < steep) continue;
        Prop prop;
        prop.at = state->get_contact_local_position(i);
        prop.into = -state->get_contact_local_normal(i);
        if (const Piece *on = _piece_of(state->get_contact_collider_id(i))) {
            prop.with = on->body_id;
            const RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(on->body_id));
            prop.local = (on->shape ? on->block.at : body->get_global_transform()).xform_inv(prop.at);
        }
        props.push_back(prop);
    }
    if (!props.empty()) p_piece.props = std::move(props); // a body the engine put to sleep reports none
}

// Does it still lie on what it came to rest on, or on enough of it, all round its middle?
bool VividDebris::_props_hold(Piece &p_piece, RigidBody3D *p_body) {
    if (p_piece.buried) return _in_ground(p_body);
    const Vector3 pull = p_body->get_gravity();
    if (pull.length_squared() < 1e-4f || p_piece.gravity_scale <= 0.0f) return true;
    const Vector3 down = pull.normalized();
    const bool dug = p_piece.dug;
    p_piece.dug = false;
    std::vector<Prop> left;
    PhysicsDirectSpaceState3D *space = p_body->get_world_3d()->get_direct_space_state();
    for (const Prop &prop : p_piece.props) {
        if (prop.with == 0) {
            if (!dug) { left.push_back(prop); continue; }
            // Into the face it leans on: straight down from a steep one there may be nothing but air.
            bool there = manager->solid_at(prop.at + prop.into * 0.7f) || manager->solid_at(prop.at + down * 0.7f);
            if (!there && !p_piece.shape) there = !space->intersect_ray(PhysicsRayQueryParameters3D::create(prop.at - prop.into * 0.5f, prop.at + prop.into * 0.35f, vivid_layers::TERRAIN | vivid_layers::FAR_GROUND)).is_empty();
            if (there) left.push_back(prop);
            continue;
        }
        const Piece *on = _piece_of(prop.with);
        const RigidBody3D *body = on && !on->merging ? Object::cast_to<RigidBody3D>(ObjectDB::get_instance(prop.with)) : nullptr;
        if (body && (on->shape ? on->block.at : body->get_global_transform()).xform(prop.local).distance_to(prop.at) < PROP_SLIP + 0.01f * p_piece.radius) left.push_back(prop);
    }
    if (left.size() == p_piece.props.size() && !left.empty()) return true;
    const Vector3 side = (std::abs(down.x) < 0.9f ? Vector3(1, 0, 0) : Vector3(0, 0, 1)).cross(down).normalized(), front = down.cross(side);
    const Vector3 middle = p_body->get_global_position();
    std::vector<float> round;
    p_piece.props = std::move(left);
    for (const Prop &prop : p_piece.props) {
        const Vector3 to = prop.at - middle;
        const float x = to.dot(side), y = to.dot(front);
        if (x * x + y * y < 0.01f * p_piece.radius * p_piece.radius) return true; // right under the middle
        round.push_back(std::atan2(y, x));
    }
    if (round.size() < 2) return false;
    std::sort(round.begin(), round.end());
    float gap = round.front() + (float)Math_TAU - round.back();
    for (size_t i = 1; i < round.size(); i++) gap = MAX(gap, round[i] - round[i - 1]);
    return gap < (float)Math_PI + 0.15f;
}

// PULL: a piece at rest is static, and to a static body no area applies.
void VividDebris::pull_changed(const Vector3 &p_centre, float p_radius) {
    for (Piece &p : pieces) {
        RigidBody3D *body = p.settled && !p.merging ? Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id)) : nullptr;
        if (!body || p.now.origin.distance_to(p_centre) > p_radius + p.radius || (p.buried && _in_ground(body))) continue;
        _settle(p, body, false);
        p.still = p.restless = p.anchored = 0.0f;
        p.stir = 0.3f; // the engine tells the body of the area a step later
        p.before = p.now = p.shape ? p.block.at : body->get_global_transform();
        body->set_sleeping(false);
    }
}

int VividDebris::_expected() const {
    int n = (int)pieces.size();
    for (const Piece &p : pieces) if (p.striking || !p.hits.empty()) n += SNAP_SHARDS;
    return n;
}

void VividDebris::_make_room() {
    if ((int)pieces.size() <= CROWD) return;
    int busy = 0;
    Piece *least = nullptr;
    for (Piece &p : pieces) {
        busy += p.merging || (p.settled && p.stamping);
        if (!p.settled || p.shape || p.merging || p.stamping || p.striking || p.no_merge || p.unsure || p.samples > CROWD_SAMPLES || !p.hits.empty()) continue;
        if (!least || p.samples < least->samples) least = &p;
    }
    if (busy >= AT_ONCE || !least) return;
    if (const RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(least->body_id))) _dispatch_stamp(*least, body->get_global_transform(), true, 0.0f);
}

// At rest a piece is static ground.
void VividDebris::_settle(Piece &p_piece, RigidBody3D *p_body, bool p_on) {
    const uint64_t t0 = vivid_prof::now_usec();
    p_piece.settled = p_on;
    p_piece.buried = p_piece.buried && p_on;
    _stands(p_piece, p_body);
    if (p_piece.shape) {
        p_piece.handled = true;
        p_piece.block.v = p_piece.block.w = Vector3();
        p_body->set_freeze_mode(p_on ? RigidBody3D::FREEZE_MODE_STATIC : RigidBody3D::FREEZE_MODE_KINEMATIC);
    } else {
        p_body->set_freeze_enabled(p_on);
    }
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
    std::vector<VividBlow> struck_by;
    std::vector<Vector2i> open;
    std::vector<Region> later;
    for (const Region &r : pending) {
        if (t->regions.size() >= 32) { later.push_back(r); continue; }
        t->regions.push_back(r);
        if (r.blow.half.x > 0.0f) struck_by.push_back(r.blow);
        for (int z = floor_div(r.lo.y, cs); z <= floor_div(r.hi.y, cs); z++)
            for (int x = floor_div(r.lo.x, cs); x <= floor_div(r.hi.x, cs); x++) open.push_back(Vector2i(x, z));
    }
    pending.swap(later);
    while (!open.empty() && (int)t->chunks.size() < MAX_SNAPSHOT_CHUNKS) {
        const Vector2i c = open.back();
        open.pop_back();
        if (t->chunks.count({ c.x, c.y })) continue;
        _snapshot(*t, c);
        if (!t->chunks.count({ c.x, c.y })) continue;
        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) open.push_back(c + step);
    }
    if (t->chunks.empty()) return;
    if (!open.empty() && (int)t->chunks.size() >= MAX_SNAPSHOT_CHUNKS) VIVID_ERR("[DEBRIS] a cut spans more than ", MAX_SNAPSHOT_CHUNKS, " edited chunks: what hangs past them is not seen");

    in_flight = true;
    blades.swap(struck_by);
    task_seed = manager->seed;
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_search, t.release());
}

// BREAK-UP: a level blow that ends inside a mountain. Where the blade stops the rock tears upwards,
// so what is above the cut comes off as a block instead of sitting on an invisible slit.
void VividDebris::_break_up(const VividBlow &p_blow) {
    const Vector3 up(0, 1, 0); // the lattice of the ground stands along Y
    bool torn = false;
    for (int k = 0; k < 4; k++) {
        const Vector3 e = p_blow.basis.get_column(k < 2 ? 2 : 0), out = p_blow.basis.get_column(k < 2 ? 0 : 2) * (k % 2 ? -1.0f : 1.0f);
        const float len = k < 2 ? p_blow.half.y : p_blow.half.x, off = k < 2 ? p_blow.half.x : p_blow.half.y;
        const Vector3 middle = p_blow.at + out * off;
        float tall = 0.0f;
        for (int i = -16; i <= 16; i++) {
            const Vector3 p = middle + e * (len * (float)i / 16.0f);
            tall = MAX(tall, manager->ground_height(p.x, p.z) - p.y);
        }
        if (tall < 2.0f) continue; // this side came out into the open
        const Vector3 rise = (up - e * e.y).normalized();
        const float high = 1.1f * tall / MAX(0.3f, rise.y) + 4.0f;
        manager->part_ground(middle + rise * (0.5f * high - 2.0f), Vector2(len + high * std::abs(e.y) + 1.0f, 0.5f * high), Basis(e, rise.cross(e), rise), p_blow.cause);
        torn = true;
    }
    if (!torn) return;
    VIVID_LOG("[DEBRIS] the cut ends inside the land: a block breaks up along its edges");
    const VividEditBounds all = VividVoxelEdits::blade_bounds(p_blow.at, p_blow.half + Vector2(2, 2), p_blow.basis);
    VividBlow push = p_blow;
    push.half = Vector2(); // not a blade any more: this must not come back here
    request_check(Vector2i(all.min_voxel.x, all.min_voxel.z), Vector2i(all.max_voxel.x, all.max_voxel.z), push);
}

void VividDebris::_apply() {
    std::vector<Built> parts;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        if (!result_ready) return;
        parts.swap(result);
        gone.swap(result_gone);
        result_gone.clear();
        gone_next = 0;
        result_ready = false;
        if (task_seed == manager->seed) for (auto &step : result_slides) slides.push_back(std::move(step));
        result_slides.clear();
    }
    if (task_seed == manager->seed && !blades.empty()) {
        int64_t freed = 0, block = 0; // crumbs shaken off do not make a cut that went through
        for (const Built &p : parts) { freed += p.samples; block = MAX(block, (int64_t)p.samples); }
        for (const VividBlow &b : blades) {
            const float sheet = 0.2f * b.half.x * b.half.y;
            if (std::abs(b.basis.get_column(1).y) >= 0.7f) { if ((float)block < sheet) _break_up(b); }
            else if ((float)freed < sheet) manager->fissures.open(b);
        }
    }
    blades.clear();
    if (task_seed != manager->seed || parts.empty()) { in_flight = false; return; }
    spawning = std::move(parts);
    spawn_next = 0;
    fresh.clear();
}

// Every body exists (a few per frame): now the ground may lose them.
void VividDebris::_finish_apply() {
    const uint64_t t0 = vivid_prof::now_usec();
    if (gone_next == 0) {
        gone_floor = 1e9f;
        for (const Built &p : spawning) for (const auto &r : p.runs) gone_floor = MIN(gone_floor, (float)(r.y0 - 1));
    }
    while (gone_next < gone.size()) { // a hillside is dozens of chunks: a few per frame
        const auto &g = gone[gone_next++];
        manager->remove_runs_from(Vector2i(g.first.first, g.first.second), g.second, gone_floor);
        if ((vivid_prof::now_usec() - t0 > SPAWN_BUDGET_USEC || !manager->share_left()) && gone_next < gone.size()) return;
    }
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
        if (const auto life = lives.find(piece->life); life != lives.end()) { // from here on the land is without it
            life->second.born = life->second.let_go = manager->world_time;
            life->second.track = vivid_history::Track();
            life->second.track.stop(manager->world_time, piece->now);
        }
        ground_timer = 0.0f;
    }
    // What is left may be too steep, or have lost what held it: looked at once more, piece by piece.
    for (const Built &p : spawning) {
        Region r{ Vector2i(INT_MAX, INT_MAX), Vector2i(INT_MIN, INT_MIN), VividBlow::of(p.cause) };
        for (const VividVoxelEdits::Run &c : p.runs) { r.lo = r.lo.min(Vector2i(c.x - 1, c.z - 1)); r.hi = r.hi.max(Vector2i(c.x + 1, c.z + 1)); }
        if (p.runs.empty()) continue;
        bool within = false;
        for (Region &q : pending) { // neighbours are looked at together
            if (q.blow.half.x > 0.0f || r.lo.x > q.hi.x || r.hi.x < q.lo.x || r.lo.y > q.hi.y || r.hi.y < q.lo.y) continue;
            q.lo = q.lo.min(r.lo); q.hi = q.hi.max(r.hi);
            q.blow.cause = MAX(q.blow.cause, r.blow.cause);
            within = true;
            break;
        }
        if (!within) pending.push_back(r);
    }
    gone.clear();
    spawning.clear();
    fresh.clear();
    in_flight = false;
}

// The costly half: the body with its mesh and hulls, in the world but unseen and touching nothing
// (the physics engine builds the hulls when a body enters the world).
VividDebris::Piece VividDebris::_make(Built &p_piece) {
    const uint64_t t0 = vivid_prof::now_usec();
    if (material.is_null()) {
        const Ref<ShaderMaterial> source = manager->terrain_material;
        if (source.is_valid()) {
            material = source->duplicate();
            material->set_shader_parameter("detached", true);
        }
    }
    MeshInstance3D *look = memnew(MeshInstance3D);
    look->set_mesh(p_piece.look);
    if (material.is_valid()) look->set_material_override(material);

    RigidBody3D *body = memnew(RigidBody3D);
    body->set_name("Debris");
    body->set_collision_layer(vivid_layers::DEBRIS);
    float radius = 0.0f;
    for (const PackedVector3Array &points : p_piece.hulls)
        for (int i = 0; i < points.size(); i++) radius = MAX(radius, points[i].length());
    body->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::FAR_GROUND |
                             vivid_layers::DEBRIS | vivid_layers::BARRIER | vivid_layers::PLAYER | vivid_layers::ENEMY);
    body->set_mass(MAX(1.0f, p_piece.mass));
    body->set_center_of_mass_mode(RigidBody3D::CENTER_OF_MASS_MODE_CUSTOM);
    body->set_center_of_mass(Vector3());
    body->set_gravity_scale(p_piece.spec.gravity_scale);
    body->set_linear_damp_mode(RigidBody3D::DAMP_MODE_REPLACE); // rock does not notice the air
    body->set_linear_damp(0.0f);
    if (std::abs(p_piece.spec.gravity_scale) < 0.01f) { // floats: drifts to a stop instead of forever
        body->set_linear_damp(0.6f);
        body->set_angular_damp(0.6f);
    }
    Ref<PhysicsMaterial> surface;
    surface.instantiate();
    surface->set_friction(p_piece.spec.friction * (p_piece.clean ? SLICK_FRICTION : 1.0f));
    surface->set_bounce(p_piece.spec.bounce);
    body->set_physics_material_override(surface);
    body->set_freeze_mode(RigidBody3D::FREEZE_MODE_STATIC);
    body->set_freeze_enabled(true);
    body->add_child(look);
    // Straight to the physics server: of shapes the body knows about, the engine makes a mesh each while
    // collision shapes are shown, 35 ms on the main thread for a slab.
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    Array hulls; // alive as long as the body
    for (const PackedVector3Array &points : p_piece.hulls) {
        Ref<ConvexPolygonShape3D> hull;
        hull.instantiate();
        hull->set_points(points);
        ps->body_add_shape(body->get_rid(), hull->get_rid());
        hulls.push_back(hull);
    }
    body->set_meta("hulls", hulls);
    if (p_piece.lines.is_valid()) {
        if (line_material.is_null()) {
            line_material.instantiate();
            line_material->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
            line_material->set_albedo(Color(0.0f, 0.6f, 0.7f));
        }
        MeshInstance3D *lines = memnew(MeshInstance3D);
        lines->set_mesh(p_piece.lines);
        lines->set_material_override(line_material);
        lines->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
        body->add_child(lines);
    }
    body->set_max_contacts_reported(p_piece.block ? 0 : 16); // PROPS
    const uint64_t t1 = vivid_prof::now_usec();
    Piece piece;
    piece.body_id = body->get_instance_id();
    piece.cause = p_piece.cause;
    piece.samples = p_piece.samples;
    piece.radius = radius;
    piece.gravity_scale = p_piece.spec.gravity_scale;
    piece.look_id = look->get_instance_id();
    piece.centre = p_piece.centre;
    piece.spec = p_piece.spec;
    piece.unit_mass = p_piece.unit_mass;
    piece.solid = p_piece.solid;
    piece.marks = p_piece.marks;
    piece.spin = p_piece.spin;
    piece.blows = p_piece.blows;
    piece.surface = surface;
    if (p_piece.block) {
        piece.shape = p_piece.block;
        vivid_blocks::Block &b = piece.block;
        b.id = (uint64_t)piece.body_id;
        b.shape = piece.shape.get();
        b.mass = MAX(1.0f, p_piece.mass);
        b.ground = { surface->get_friction(), p_piece.spec.strength > 0.0f ? p_piece.spec.strength * CRUSH_STRENGTH : 1e12f };
        b.strength = p_piece.spec.strength * 1e6f * SNAP_STRENGTH;
        b.damp = std::abs(p_piece.spec.gravity_scale) < 0.01f ? 0.6f : 0.0f;
        b.radius = radius;
        b.inside = [solid = p_piece.solid, centre = p_piece.centre](const Vector3 &p_at) {
            const Solid &g = *solid;
            const Vector3 p = p_at + centre - Vector3((float)g.ox, (float)g.oy, (float)g.oz);
            const int x = (int)std::floor(p.x), y = (int)std::floor(p.y), z = (int)std::floor(p.z);
            if (x < 0 || y < 0 || z < 0 || x >= g.sx - 1 || y >= g.sy - 1 || z >= g.sx - 1) return -3.0f;
            const float u = p.x - (float)x, v = p.y - (float)y, w = p.z - (float)z;
            float sum = 0.0f;
            for (int k = 0; k < 8; k++)
                sum += CLAMP(g.d[g.at(x + (k & 1), y + ((k >> 1) & 1), z + (k >> 2))], -3.0f, 3.0f) *
                       (k & 1 ? u : 1.0f - u) * (k & 2 ? v : 1.0f - v) * (k & 4 ? w : 1.0f - w);
            return sum;
        };
    }
    piece.slick = p_piece.clean;
    piece.mask = body->get_collision_mask();
    body->set_collision_layer(vivid_layers::NONE);
    body->set_collision_mask(vivid_layers::NONE);
    body->hide();
    body->set_transform(Transform3D(Basis(), p_piece.centre));
    const uint64_t t2 = vivid_prof::now_usec();
    manager->add_child(body);
    const uint64_t t3 = vivid_prof::now_usec();
    if (t3 - t0 > 1500) VIVID_LOG("[SLOW-DEBRIS] make ", (double)(t3 - t0) / 1000.0, " ms: ", p_piece.samples, " m3, ", (int)p_piece.hulls.size(), " hulls, node ", (double)(t1 - t0) / 1000.0, " rest ", (double)(t2 - t1) / 1000.0, " enter ", (double)(t3 - t2) / 1000.0);
    return piece;
}

VividDebris::Piece *VividDebris::_place(Piece &&p_piece, const Transform3D &p_at, uint32_t p_life) {
    // Over the limit: the smallest piece at rest makes room, one nobody looks at if there is any.
    while (!held && (int)pieces.size() >= MAX_PIECES) { // there were no more of them then either
        size_t victim = 0;
        const auto worth = [&](const Piece &p) { return std::make_tuple(p.samples > 400, !p.settled, _seen(p), p.samples); };
        for (size_t i = 1; i < pieces.size(); i++) if (worth(pieces[i]) < worth(pieces[victim])) victim = i;
        VIVID_LOG("[DEBRIS] more than ", MAX_PIECES, " pieces: one of ", pieces[victim].samples, " m3 makes room, seen: ", _seen(pieces[victim]));
        if (RigidBody3D *n = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(pieces[victim].body_id))) {
            if (!pieces[victim].merging) _over(pieces[victim], n);
            n->queue_free();
        }
        pieces.erase(pieces.begin() + (ptrdiff_t)victim);
    }
    p_piece.before = p_piece.now = p_at;
    p_piece.slick_from = p_at.origin;
    RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p_piece.body_id));
    body->set_global_transform(p_at);
    body->force_update_transform(); // the engine hears of it at the end of the frame, by then as a throw across the land
    p_piece.block.at = p_at;
    body->set_collision_layer(vivid_layers::DEBRIS);
    body->set_collision_mask(p_piece.mask);
    body->show();
    p_piece.life = p_life;
    if (p_life == 0) _born(p_piece, p_at);
    pieces.push_back(std::move(p_piece));
    return &pieces.back();
}

bool VividDebris::_ready_to_fall(Piece &p_piece) {
    if (!p_piece.cut && !p_piece.merging) return false;
    if (p_piece.wait > RELEASE_TIMEOUT) {
        int behind = 0;
        for (const auto &w : p_piece.waiting) {
            const VividTerrainChunk *c = manager->active_chunks.has(w.first) ? manager->active_chunks[w.first] : nullptr;
            behind += c && c->sparse_voxel_chunk && (int32_t)(c->sparse_voxel_chunk->shown_edit_revision() - w.second) < 0;
        }
        VIVID_WARN("[DEBRIS] ", p_piece.samples, " m3 waited too long: coarse ground ", p_piece.grounded, ", far shell ", !p_piece.shell || manager->far_terrain.shows(p_piece.shell_stamp), ", chunks behind ", behind, " of ", (int)p_piece.waiting.size());
        return true;
    }
    if (!p_piece.grounded) return false;
    if (p_piece.shell && !manager->far_terrain.shows(p_piece.shell_stamp)) return false;
    for (const auto &w : p_piece.waiting) {
        if (!manager->active_chunks.has(w.first)) continue;
        const VividTerrainChunk *chunk = manager->active_chunks[w.first];
        if (!chunk || !chunk->sparse_voxel_chunk) continue;
        // A big piece moves on the coarse ground: for it the land only has to look right.
        const uint32_t done = p_piece.shape ? chunk->sparse_voxel_chunk->shown_edit_revision() : chunk->sparse_voxel_chunk->applied_edit_revision();
        if ((int32_t)(done - w.second) < 0) return false;
    }
    return true;
}

void VividDebris::_free_ground(Ground &p_ground) {
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    if (ps && p_ground.body.is_valid()) ps->free_rid(p_ground.body);
    if (ps && p_ground.shape.is_valid()) ps->free_rid(p_ground.shape);
    p_ground.body = p_ground.shape = RID();
}

// Cells of COARSE metres, and of FINE ones where edits left it uneven. With wide cells only, the foot
// of a cliff was a ramp metres inside the block that had just been cut out there: it was shot upwards.
// A wall stands back from its foot for the same reason.
static void coarse_ground(int p_size, bool p_edited, const std::function<float(int, int)> &p_height, std::vector<Vector3> &r_tris) {
    constexpr int COARSE = 8, FINE = 2, STEP = COARSE / FINE;
    constexpr float WALL = 3.0f; // metres between neighbours
    const auto quad = [&](const Vector3 &a, const Vector3 &b, const Vector3 &c, const Vector3 &d) { for (const Vector3 &p : { a, b, c, b, d, c }) r_tris.push_back(p); };
    if (!p_edited) {
        const int n = p_size / COARSE;
        std::vector<Vector3> p;
        for (int j = 0; j <= n; j++) for (int i = 0; i <= n; i++) p.push_back(Vector3((float)(i * COARSE), p_height(i * COARSE, j * COARSE), (float)(j * COARSE)));
        for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) quad(p[(size_t)(j * (n + 1) + i)], p[(size_t)(j * (n + 1) + i + 1)], p[(size_t)((j + 1) * (n + 1) + i)], p[(size_t)((j + 1) * (n + 1) + i + 1)]);
        return;
    }
    const int n = p_size / FINE, wide = n + 3; // a cell more on every side
    std::vector<float> raw((size_t)(wide * wide)), h((size_t)((n + 1) * (n + 1)));
    for (int j = 0; j < wide; j++) for (int i = 0; i < wide; i++) raw[(size_t)(j * wide + i)] = p_height((i - 1) * FINE, (j - 1) * FINE);
    for (int j = 0; j <= n; j++)
        for (int i = 0; i <= n; i++) {
            const float own = raw[(size_t)((j + 1) * wide + i + 1)];
            float least = own;
            for (int k = 0; k < 9; k++) least = std::min(least, raw[(size_t)((j + k / 3) * wide + i + k % 3)]);
            h[(size_t)(j * (n + 1) + i)] = own - least > WALL ? least : own;
        }
    const auto at = [&](int i, int j) { return Vector3((float)(i * FINE), h[(size_t)(j * (n + 1) + i)], (float)(j * FINE)); };
    for (int j = 0; j < n; j += STEP)
        for (int i = 0; i < n; i += STEP) {
            const Vector3 a = at(i, j), b = at(i + STEP, j), c = at(i, j + STEP), d = at(i + STEP, j + STEP);
            bool even = true;
            for (int v = 0; v <= STEP && even; v++)
                for (int u = 0; u <= STEP && even; u++) {
                    const float s = (float)u / STEP, t = (float)v / STEP;
                    const float flat = s + t <= 1.0f ? a.y + (b.y - a.y) * s + (c.y - a.y) * t : d.y + (c.y - d.y) * (1.0f - s) + (b.y - d.y) * (1.0f - t);
                    even = std::abs(at(i + u, j + v).y - flat) < 0.4f;
                }
            if (even) { quad(a, b, c, d); continue; }
            for (int v = 0; v < STEP; v++) for (int u = 0; u < STEP; u++) quad(at(i + u, j + v), at(i + u + 1, j + v), at(i + u, j + v + 1), at(i + u + 1, j + v + 1));
        }
}

// GROUND-WORKER: the heights of an edited chunk cost milliseconds, so a worker reads them; the main
// thread only hands the faces to the physics engine, and only if they are not the ones it has.
void VividDebris::_read_ground(void *p_userdata) {
    std::unique_ptr<GroundTask, void (*)(GroundTask *)> t(static_cast<GroundTask *>(p_userdata), [](GroundTask *p) { memdelete(p); });
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->land.manager_id));
    if (!mgr) return;
    const int cs = t->land.chunk_size, full = cs + 1, ox = t->coords.x * cs, oz = t->coords.y * cs;
    const Task::Chunk *edited = t->land.chunk_at(ox, oz);
    const float *heights = t->heights.size() == full * full ? t->heights.ptr() : nullptr;
    std::vector<Vector3> tris;
    coarse_ground(cs, edited != nullptr, [&](int lx, int lz) {
        const float wx = (float)(ox + lx), wz = (float)(oz + lz);
        const bool inside = lx >= 0 && lz >= 0 && lx <= cs && lz <= cs;
        const float y = heights && inside ? heights[lz * full + lx] : t->land.biome->calculate_height(wx, wz);
        return edited ? edited->edits.carve_height(wx, wz, y) : y;
    }, tris);
    GroundMade out;
    out.ticket = t->ticket;
    out.revision = t->revision;
    out.hash = 1469598103934665603ull; // FNV-1a over the bits of the heights
    for (const Vector3 &p : tris)
        for (const float v : { p.x, p.y, p.z }) {
            uint32_t bits;
            std::memcpy(&bits, &v, sizeof(bits));
            out.hash = (out.hash ^ bits) * 1099511628211ull;
        }
    out.faces = pack<PackedVector3Array>(tris);
    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.result_ground.push_back(std::move(out));
    }
    t.reset();
    mgr->jobs.background_in_flight.fetch_sub(1);
}

void VividDebris::_lay_ground(Ground &r_ground, const PackedVector3Array &p_faces) {
    _free_ground(r_ground);
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    Dictionary data;
    data["faces"] = p_faces;
    data["backface_collision"] = true;
    r_ground.shape = ps->concave_polygon_shape_create();
    ps->shape_set_data(r_ground.shape, data);
    r_ground.body = ps->body_create();
    ps->body_set_mode(r_ground.body, PhysicsServer3D::BODY_MODE_STATIC);
    ps->body_set_collision_layer(r_ground.body, vivid_layers::FAR_GROUND);
    ps->body_set_collision_mask(r_ground.body, vivid_layers::NONE);
    ps->body_add_shape(r_ground.body, r_ground.shape);
    ps->body_set_state(r_ground.body, PhysicsServer3D::BODY_STATE_TRANSFORM,
                       Transform3D(Basis(), Vector3((float)(r_ground.coords.x * manager->chunk_size), 0.0f, (float)(r_ground.coords.y * manager->chunk_size))));
    ps->body_set_space(r_ground.body, manager->get_world_3d()->get_space());
}

uint32_t VividDebris::_revision_of(const Vector2i &p_chunk, std::unordered_map<int64_t, uint32_t> &r_known) const {
    const auto at = r_known.find(key_of(p_chunk.x, p_chunk.y));
    if (at != r_known.end()) return at->second;
    const std::shared_ptr<VividVoxelEdits> edits = manager->edits_of(p_chunk);
    return r_known[key_of(p_chunk.x, p_chunk.y)] = edits ? edits->revision() : 0;
}

// Only what falls fast is asked for the height of the ground: that costs a read of all edits there.
bool VividDebris::_fell_out(const Piece &p_piece, const Vector3 &p_at, float p_far) const {
    return p_piece.released && p_piece.speed > 20.0f && p_at.y < manager->ground_height(p_at.x, p_at.z) - p_far;
}

void VividDebris::_update_ground() {
    const int cs = manager->chunk_size;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        ground_tasks -= (int)result_ground.size();
        for (GroundMade &m : result_ground) laid.push_back(std::move(m));
        result_ground.clear();
    }
    const uint64_t t0 = vivid_prof::now_usec();
    size_t done = 0;
    const bool my_turn = !laid.empty() && manager->take_turn(ground_waited);
    for (; done < laid.size() && (done == 0 ? my_turn : vivid_prof::now_usec() - t0 < GROUND_BUDGET_USEC && manager->share_left()); done++) {
        const GroundMade &m = laid[done];
        const auto g = std::find_if(grounds.begin(), grounds.end(), [&](const Ground &p_g) { return p_g.ticket == m.ticket; });
        if (g == grounds.end()) continue; // dropped meanwhile, or of another world
        if (!g->ready || g->faces != m.hash) _lay_ground(*g, m.faces);
        g->faces = m.hash;
        g->revision = m.revision;
        g->ready = true;
        g->ticket = 0;
    }
    laid.erase(laid.begin(), laid.begin() + (ptrdiff_t)done);
    if (!laid.empty()) ground_timer = 0.0f;

    for (Ground &g : grounds) g.used = false;
    std::unordered_map<int64_t, uint32_t> known;
    for (Piece &piece : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(piece.body_id));
        if (!body || piece.shape || !piece.cut || piece.returning || (piece.settled && !piece.unsure)) continue;
        bool complete = true;
        const Vector3 at = body->get_global_position();
        // Wide enough to have the ground ready before the piece gets there; only what is right under it is waited for.
        const float touch = piece.radius + 2.0f, reach = touch + 2.0f + 0.7f * body->get_linear_velocity().length();
        for (int z = (int)std::floor((at.z - reach) / cs); z <= (int)std::floor((at.z + reach) / cs); z++) {
            for (int x = (int)std::floor((at.x - reach) / cs); x <= (int)std::floor((at.x + reach) / cs); x++) {
                const Vector2i coords(x, z);
                const VividTerrainChunk *chunk = manager->active_chunks.has(coords) ? manager->active_chunks[coords] : nullptr;
                if (chunk && chunk->has_voxel_collision()) continue; // the land itself is there
                const uint32_t revision = _revision_of(coords, known);
                auto have = std::find_if(grounds.begin(), grounds.end(), [&](const Ground &g) { return g.coords == coords; });
                if (have == grounds.end()) {
                    grounds.push_back(Ground());
                    have = grounds.end() - 1;
                    have->coords = coords;
                }
                have->used = true;
                if (have->ready && have->revision == revision) continue;
                if (at.x + touch > (float)(x * cs) && at.x - touch < (float)((x + 1) * cs) &&
                    at.z + touch > (float)(z * cs) && at.z - touch < (float)((z + 1) * cs)) complete = false;
                ground_timer = MIN(ground_timer, 0.03f);
                if (have->ticket != 0 || ground_tasks >= 12) continue;
                GroundTask *t = memnew(GroundTask);
                t->land.manager_id = manager->get_instance_id();
                t->land.biome = manager->biome_data;
                t->land.chunk_size = cs;
                t->coords = coords;
                t->revision = revision;
                t->ticket = have->ticket = next_ticket++;
                if (chunk) t->heights = chunk->get_cached_heightmap();
                _snapshot(t->land, coords);
                ground_tasks++;
                manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
                WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_read_ground, t);
            }
        }
        if (complete) piece.grounded = true;
        if (_fell_out(piece, at, 40.0f)) piece.lost = true; // into a slit out of collider range
    }
    for (size_t i = 0; i < grounds.size();) {
        // Kept for a while: a mountain at rest is asked about its support again and again.
        grounds[i].idle = grounds[i].used ? 0.0f : grounds[i].idle + GROUND_EVERY;
        if (grounds[i].idle < GROUND_KEEP) { i++; continue; }
        _free_ground(grounds[i]);
        grounds.erase(grounds.begin() + (ptrdiff_t)i);
    }
}

// ===== BLOCKS =====

void VividDebris::_set_motion(Piece &p_piece, RigidBody3D *p_body, const Vector3 &p_velocity, const Vector3 &p_spin) {
    if (p_piece.shape) {
        p_piece.handled = true;
        p_piece.block.v = p_velocity;
        p_piece.block.w = p_spin;
        return;
    }
    p_body->set_linear_velocity(p_velocity);
    p_body->set_angular_velocity(p_spin);
}

bool VividDebris::_lies_still(const RigidBody3D *p_body) const {
    for (const Piece &p : pieces) if (p.body_id == p_body->get_instance_id() && p.shape) return p.settled || p.speed < 0.3f;
    return p_body->is_freeze_enabled() || p_body->get_linear_velocity().length() < 0.3f;
}

bool VividDebris::_in_block(const Vector3 &p_at) const {
    for (const Piece &p : pieces)
        if (p.shape && p.released && !p.settled && p.block.at.origin.distance_to(p_at) < p.radius && p.block.inside(p.block.at.basis.xform_inv(p_at - p.block.at.origin)) > 0.5f) return true;
    return false;
}

void VividDebris::_read_land(void *p_userdata) {
    std::unique_ptr<LandTask, void (*)(LandTask *)> t(static_cast<LandTask *>(p_userdata), [](LandTask *p) { memdelete(p); });
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->land.manager_id));
    if (!mgr) return;
    const int cs = t->land.chunk_size;
    LandForm out;
    out.top.resize((size_t)(cs * cs));
    std::vector<std::pair<int, int>> runs;
    for (int lz = 0; lz < cs; lz++)
        for (int lx = 0; lx < cs; lx++) {
            const int x = t->coords.x * cs + lx, z = t->coords.y * cs + lz, i = lz * cs + lx;
            const float top = out.top[(size_t)i] = t->land.ground(x, z);
            t->land.solids(x, z, runs);
            std::vector<std::pair<float, float>> spans;
            for (const auto &r : runs) {
                if ((float)r.first > top) break;
                const float lo = r.first == INT_MIN ? -1e6f : (float)r.first - 0.5f, hi = (float)r.second + 0.5f;
                if (!spans.empty() && spans.back().second >= lo) spans.back().second = hi; // a slit is no gap
                else spans.push_back({ lo, hi });
            }
            if (spans.size() < 2) continue;
            spans.back().second = top;
            out.spans[i] = std::move(spans);
        }
    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        LandTile tile;
        tile.revision = t->revision;
        tile.ready = true;
        tile.form = std::make_shared<const LandForm>(std::move(out));
        mgr->debris.result_land.emplace_back(t->coords, std::move(tile));
    }
    t.reset();
    mgr->jobs.background_in_flight.fetch_sub(1);
}

// The land around every block that moves or is about to, read ahead on workers.
void VividDebris::_update_land() {
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        for (auto &r : result_land) {
            land_tasks--;
            const auto it = land.find(key_of(r.first.x, r.first.y));
            if (it == land.end()) continue; // the world it is from is gone
            const float idle = it->second.idle;
            it->second = std::move(r.second);
            it->second.idle = idle;
            land_view.reset();
        }
        result_land.clear();
    }
    const int cs = manager->chunk_size;
    for (auto &t : land) t.second.idle += GROUND_EVERY;
    std::unordered_map<int64_t, uint32_t> known;
    for (Piece &piece : pieces) {
        if (!piece.shape || !piece.cut || piece.returning || (piece.settled && !piece.unsure)) continue;
        const Node3D *body = Object::cast_to<Node3D>(ObjectDB::get_instance(piece.body_id));
        if (!body) continue;
        const Vector3 at = body->get_global_position();
        const float touch = piece.radius + 2.0f, reach = touch + 6.0f + piece.block.v.length();
        bool complete = true;
        for (int z = (int)std::floor((at.z - reach) / cs); z <= (int)std::floor((at.z + reach) / cs); z++)
            for (int x = (int)std::floor((at.x - reach) / cs); x <= (int)std::floor((at.x + reach) / cs); x++) {
                const bool under = at.x + touch > (float)(x * cs) && at.x - touch < (float)((x + 1) * cs) && at.z + touch > (float)(z * cs) && at.z - touch < (float)((z + 1) * cs);
                const Vector2i coords(x, z);
                const uint32_t revision = _revision_of(coords, known);
                LandTile &tile = land[key_of(x, z)];
                tile.idle = 0.0f;
                if (tile.ready && tile.revision == revision) continue;
                complete = complete && !under;
                if (tile.asked || land_tasks >= 12) { ground_timer = MIN(ground_timer, 0.03f); continue; }
                tile.asked = true;
                land_tasks++;
                LandTask *t = memnew(LandTask);
                t->land.manager_id = manager->get_instance_id();
                t->land.biome = manager->biome_data;
                t->land.chunk_size = cs;
                t->coords = coords;
                t->revision = revision;
                _snapshot(t->land, coords);
                manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
                WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_read_land, t);
                ground_timer = MIN(ground_timer, 0.03f);
            }
        if (complete) piece.grounded = true;
        if (_fell_out(piece, at, piece.radius + 40.0f)) piece.lost = true;
    }
    for (auto it = land.begin(); it != land.end();) {
        if (it->second.idle > GROUND_KEEP && !it->second.asked) { it = land.erase(it); land_view.reset(); }
        else ++it;
    }
}

// Metres of ground above or below, whichever ends first; between the columns, halfway.
float VividDebris::LandView::at(const Vector3 &p_at) const {
    const int cs = chunk_size;
    const int x = (int)std::floor(p_at.x), z = (int)std::floor(p_at.z);
    const float u = p_at.x - (float)x, v = p_at.z - (float)z;
    int64_t last = INT64_MIN;
    const LandForm *form = nullptr;
    float sum = 0.0f;
    for (int k = 0; k < 4; k++) {
        const int cx = x + (k & 1), cz = z + (k >> 1), tx = floor_div(cx, cs), tz = floor_div(cz, cs);
        const int64_t key = key_of(tx, tz);
        if (key != last) {
            const auto it = forms.find(key);
            form = it == forms.end() ? nullptr : it->second.get();
            last = key;
        }
        float f;
        if (!form) { // not read yet: _update_land is ahead of whatever moves
            f = biome->calculate_height((float)cx, (float)cz) - p_at.y;
        } else {
            const int i = (cz - tz * cs) * cs + cx - tx * cs;
            f = form->top[(size_t)i] - p_at.y;
            const auto spans = f > 0.0f ? form->spans.find(i) : form->spans.end();
            if (spans != form->spans.end()) {
                f = -1e9f;
                for (const auto &s : spans->second) f = MAX(f, MIN(s.second - p_at.y, p_at.y - s.first));
            }
        }
        sum += CLAMP(f, -3.0f, 3.0f) * (k & 1 ? u : 1.0f - u) * (k >> 1 ? v : 1.0f - v);
    }
    return sum;
}

// BLOCKS-WORKER: the blocks are stepped by a worker, never by the frame: a heap of a hundred of them
// costs tens of milliseconds a step. The job owns all it reads. The main thread keeps the pieces and
// may do anything to them meanwhile: one it has moved or stopped (`handled`) keeps what it was given.
// A heap too big for real time falls slower.
struct VividDebris::BlocksJob {
    uint64_t manager_id = 0;
    std::vector<vivid_blocks::Block> blocks;
    std::vector<std::shared_ptr<const vivid_blocks::Shape>> shapes; // keeps them alive
    std::vector<float> crushed;                                     // before
    std::shared_ptr<const LandView> land;
    VividGroundSpec specs[VividGroundMaterial::KIND_COUNT];
    int steps = 1, stepped = 0;
    float dt = 1.0f / 60.0f;
    int64_t task = 0;
    std::atomic<bool> done{ false };
};

// Shares the work with a few more threads and waits for them. High priority: meshing never takes
// all the threads from it.
static void spread_out(int p_count, const std::function<void(int)> &p_do) {
    struct Work { std::atomic<int> next{ 0 }; int count = 0; const std::function<void(int)> *what = nullptr; };
    Work work;
    work.count = p_count;
    work.what = &p_do;
    const auto run = [](void *p_work, uint32_t) {
        Work &w = *static_cast<Work *>(p_work);
        for (int i = w.next.fetch_add(1); i < w.count; i = w.next.fetch_add(1)) (*w.what)(i);
    };
    const int helpers = MIN(p_count - 1, 4);
    WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
    const int64_t group = pool->add_native_group_task(run, &work, helpers, helpers, true);
    run(&work, 0);
    pool->wait_for_group_task_completion(group);
}

void VividDebris::_run_blocks(void *p_userdata) {
    std::unique_ptr<std::shared_ptr<BlocksJob>> held(static_cast<std::shared_ptr<BlocksJob> *>(p_userdata));
    BlocksJob &job = **held;
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(job.manager_id));
    if (!mgr) return; // only after the barrier drained; see _voxelize_chunk_task
    const uint64_t t0 = vivid_prof::now_usec();
    std::vector<vivid_blocks::Block *> all;
    int awake = 0;
    for (vivid_blocks::Block &b : job.blocks) { all.push_back(&b); awake += !b.fixed; }
    const LandView &land = *job.land;
    const vivid_blocks::Field ground = [&land](const Vector3 &p) { return land.at(p); };
    const auto kind = [&land, &job](const Vector3 &p) {
        const float natural = land.biome->calculate_height(p.x, p.z);
        const VividGroundSpec &spec = job.specs[land.biome->ground_kind_at(p.x, p.z, natural - p.y)];
        return vivid_blocks::Ground{ spec.friction, spec.strength > 0.0f ? spec.strength * CRUSH_STRENGTH : 1e12f };
    };
    const vivid_blocks::Spread spread = awake > 1 ? vivid_blocks::Spread(spread_out) : nullptr;
    while (job.stepped < job.steps && (job.stepped == 0 || vivid_prof::now_usec() - t0 < BLOCKS_BUDGET_USEC) && !mgr->shutting_down.load()) {
        vivid_blocks::step(all, ground, kind, job.dt, spread);
        job.stepped++;
    }
    job.done.store(true, std::memory_order_release);
    held.reset(); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

bool VividDebris::_take_blocks() {
    if (!blocks_job || !blocks_job->done.load(std::memory_order_acquire)) return false;
    const std::shared_ptr<BlocksJob> job = std::move(blocks_job);
    blocks_job.reset();
    WorkerThreadPool::get_singleton()->wait_for_task_completion(job->task); // it is over: gives the slot back
    std::unordered_map<uint64_t, Piece *> by_id;
    for (Piece &p : pieces) if (p.shape) by_id[p.body_id] = &p;
    for (size_t i = 0; i < job->blocks.size(); i++) {
        vivid_blocks::Block &b = job->blocks[i];
        const auto it = by_id.find(b.id);
        if (it == by_id.end()) continue; // cut up or gone meanwhile
        Piece &p = *it->second;
        p.block.land.swap(b.land);
        p.block.other.swap(b.other);
        p.block.beside = b.beside;
        p.block.bend = std::move(b.bend);
        p.block.steps = b.steps;
        if (b.snapped >= 0) p.block.snapped = b.snapped;
        p.block.crushed += b.crushed - job->crushed[i];
        if (!b.fixed && !p.handled) {
            p.block.at = b.at;
            p.block.v = b.v;
            p.block.w = b.w;
            if (RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id))) body->set_global_transform(b.at);
        }
        // A hard knock: let it find out whether it still lies well. The first step only tells what
        // lies on it: a big block at rest on a small one is no knock.
        if (!b.fixed || !p.settled) { p.load = 0.0f; continue; }
        const float shoved = b.shoved / (float)MAX(1, job->stepped);
        if (p.load > 0.0f && shoved > 0.5f * b.mass && shoved > 2.0f * p.load) { p.unsure = true; p.props.clear(); }
        p.load = MAX(MAX(shoved, 0.01f * b.mass), 0.95f * p.load);
    }
    // How long to take from the last place to this one: as long as the answer took to come.
    blocks_since = CLAMP(blocks_since - blocks_every, 0.0f, 0.5f * blocks_every);
    return true;
}

// PULL: the engine gives a body the gravity of any area it touches, all of it. True for a stone, but a
// bubble at the foot of a mountain must not lift the mountain: weight is a sum over the mass, so a
// block feels a zone by the share of it that is inside.
Vector3 VividDebris::_pull_on(const Piece &p_piece, const RigidBody3D *p_body) const {
    const Vector3 told = p_body->get_gravity();
    const Array zones = manager->get_tree()->get_nodes_in_group("gravity_zone");
    if (zones.is_empty() || p_piece.shape->lumps.empty()) return told;
    float inside = 0.0f;
    bool near = false;
    for (const vivid_blocks::Lump &l : p_piece.shape->lumps) {
        const Vector3 at = p_piece.block.at.xform(l.at);
        for (int i = 0; i < zones.size(); i++) {
            const VividGravityZone *zone = Object::cast_to<VividGravityZone>((Object *)zones[i]);
            if (!zone || zone->is_queued_for_deletion()) continue;
            near = near || zone->get_global_position().distance_to(p_piece.block.at.origin) < zone->get_radius() + p_piece.radius;
            if (zone->get_global_position().distance_to(at) < zone->get_radius()) { inside += l.share; break; }
        }
    }
    if (!near) return told; // some other area
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    const RID space = p_body->get_world_3d()->get_space();
    const Vector3 usual = Vector3(ps->area_get_param(space, PhysicsServer3D::AREA_PARAM_GRAVITY_VECTOR)) * (float)ps->area_get_param(space, PhysicsServer3D::AREA_PARAM_GRAVITY);
    return usual.lerp(told, MIN(1.0f, inside));
}

// WATER: what water adds to the acceleration of a piece, taken for a ball of the same volume; r_damp
// is the linear damping its drag amounts to at this speed. Ice floats, rock sinks.
Vector3 VividDebris::_in_water(Piece &p_piece, const Vector3 &p_at, const Vector3 &p_pull, const Vector3 &p_velocity, float &r_damp) {
    r_damp = 0.0f;
    const bool was = p_piece.wet;
    p_piece.wet = p_piece.afloat = false;
    if (!manager->water) return Vector3();
    const VividWater::State water = manager->water->at(p_at);
    if (!water.near) return Vector3();
    const float radius = 0.62f * std::cbrt((float)p_piece.samples), density = p_piece.unit_mass / 1000.0f;
    const float sunk = vivid_fluid::sunk(water.level, p_at.y - radius, 2.0f * radius);
    if (sunk <= 0.0f) return Vector3();
    p_piece.wet = true;
    p_piece.afloat = density < 1.0f;
    const float speed = p_velocity.length();
    if (!was && speed > 2.0f) manager->water->splash(Vector3(p_at.x, water.level, p_at.z), CLAMP(radius * speed / 6.0f, 0.3f, 5.0f));
    r_damp = vivid_fluid::ball_drag(radius, density) * sunk * (p_velocity - water.flow).length() + (p_piece.afloat ? 0.8f * sunk : 0.0f); // waves carry its bobbing away
    return -p_pull * (sunk / density) + water.flow * r_damp;
}

void VividDebris::_step_blocks(int p_ticks) {
    blocks_due = MIN(blocks_due + p_ticks, BLOCKS_CATCH_UP);
    if (blocks_job || blocks_due <= 0) return;
    std::vector<Piece *> awake, all;
    for (Piece &p : pieces) {
        if (!p.shape || p.merging) continue;
        const RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || body->is_queued_for_deletion()) continue;
        p.block.fixed = !p.released || p.settled;
        if (p.block.fixed) continue; // `at` is never read back from the engine: it answers with the step before
        p.block.pull = _pull_on(p, body) * p.gravity_scale;
        float damp;
        const Vector3 lift = _in_water(p, p.block.at.origin, p.block.pull, p.block.v, damp);
        p.block.pull += lift - p.block.v * MIN(damp, 8.0f);
        awake.push_back(&p);
    }
    if (awake.empty()) { blocks_due = 0; return; }
    all = awake;
    for (Piece &p : pieces)
        if (p.shape && !p.merging && p.block.fixed &&
            std::any_of(awake.begin(), awake.end(), [&](const Piece *q) { return q->block.at.origin.distance_to(p.block.at.origin) < q->radius + p.radius + 2.0f; })) all.push_back(&p);
    if (!land_view) {
        auto view = std::make_shared<LandView>();
        view->chunk_size = manager->chunk_size;
        view->biome = manager->biome_data;
        for (const auto &l : land) if (l.second.form) view->forms[l.first] = l.second.form;
        land_view = view;
    }
    auto job = std::make_shared<BlocksJob>();
    job->manager_id = manager->get_instance_id();
    job->land = land_view;
    for (int k = 0; k < VividGroundMaterial::KIND_COUNT; k++) job->specs[k] = manager->ground_spec(k);
    job->steps = blocks_due;
    job->dt = 1.0f / (float)Engine::get_singleton()->get_physics_ticks_per_second();
    blocks_due = 0;
    for (Piece *p : all) {
        p->handled = false;
        p->block.shoved = 0.0f;
        p->block.snapped = -1;
        std::vector<vivid_blocks::Touch> on_land, on_other; // moved, not copied: they are most of a block
        on_land.swap(p->block.land);
        on_other.swap(p->block.other);
        job->blocks.push_back(p->block);
        job->blocks.back().land.swap(on_land);
        job->blocks.back().other.swap(on_other);
        job->shapes.push_back(p->shape);
        job->crushed.push_back(p->block.crushed);
    }
    blocks_job = job;
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    job->task = WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_run_blocks, new std::shared_ptr<BlocksJob>(job), true);
}

bool VividDebris::_seen(const Piece &p_piece) const {
    const Camera3D *eye = manager->get_viewport() ? manager->get_viewport()->get_camera_3d() : nullptr;
    const Node3D *body = Object::cast_to<Node3D>(ObjectDB::get_instance(p_piece.body_id));
    if (!eye || !body) return false;
    const Vector3 to = body->get_global_position() - eye->get_global_position();
    return to.length() < MAX(120.0f, 200.0f * p_piece.radius) && to.dot(-eye->get_global_transform().basis.get_column(2)) > -p_piece.radius;
}

// The body moves 60 times a second, the screen refreshes more often: draw it in between.
// EASE-OUT: the solver undoes an overlap at once, however deep: a mountain let go on a heap of rubble
// stood two metres higher in the next frame. The body may; what is drawn follows by and by.
void VividDebris::_smooth(Piece &p_piece, RigidBody3D *p_body, bool p_new_tick, float p_fraction, float p_passed) {
    const Transform3D xf = p_piece.shape ? p_piece.block.at : p_body->get_global_transform();
    if (p_new_tick) {
        p_piece.before = p_piece.now;
        p_piece.now = xf;
        const Vector3 step = xf.origin - p_piece.before.origin;
        const float far = step.length(), own = 1.2f * MAX(p_body->get_linear_velocity().length(), p_piece.speed) * p_passed + 0.05f;
        if (far > own && far < 6.0f) {
            const Vector3 leap = step * (1.0f - own / far);
            p_piece.slack += leap;
            p_piece.before.origin += leap;
        }
    }
    if (MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(p_piece.look_id))) {
        Transform3D shown = p_piece.before.interpolate_with(p_piece.now, p_fraction);
        shown.origin -= p_piece.slack;
        look->set_global_transform(shown);
    }
}

float VividDebris::_crack_speed(const Piece &p_piece) {
    if (p_piece.samples < CRACK_SAMPLES || p_piece.spec.merges || p_piece.spec.shard_size <= 0.0f || p_piece.spec.strength <= 0.0f) return 1e9f;
    // A sheet breaks from a blow a boulder does not notice.
    const float thick = (float)p_piece.samples / ((float)Math_PI * p_piece.radius * p_piece.radius), stout = CLAMP(2.0f * thick / p_piece.radius, 0.2f, 1.0f);
    return 5.0f * stout * std::sqrt(p_piece.spec.strength) * std::pow(10.0f / MAX(3.0f, p_piece.radius), 0.3f);
}

// BEND: the solver found a section bent past its strength. Rock goes to shards as wide as it can reach over
// a hollow without breaking again; soil has no shape to keep, it lies down as a heap.
void VividDebris::_snap(Piece &p_piece, RigidBody3D *p_body, int p_section) {
    const vivid_blocks::Section &s = p_piece.shape->sections[(size_t)p_section];
    const float thick = s.thick, g = p_piece.block.pull.length();
    p_piece.crack_pause = SNAP_PAUSE;
    if (p_piece.spec.merges || p_piece.spec.shard_size <= 0.0f) {
        p_piece.fell = true;
        _settle(p_piece, p_body, true); // see "merge" in process()
        VIVID_LOG("[DEBRIS] ", p_piece.samples, " m3, ", thick, " m thick, falls apart");
        return;
    }
    const float reach = std::sqrt(p_piece.block.strength * thick / (3.0f * p_piece.spec.density * MAX(1.0f, g)));
    Hit h;
    h.shape = BRUSH_CRACK;
    h.centre = p_piece.centre + s.middle;
    h.extents.x = (float)SNAP_SHARDS;
    h.extents.y = MAX(1.6f * reach, std::sqrt((float)p_piece.samples / MAX(1.0f, thick) / (float)SNAP_SHARDS));
    h.time = manager->world_time;
    p_piece.hits.push_back(h);
    VIVID_LOG("[DEBRIS] ", p_piece.samples, " m3, ", thick, " m thick, reaches ", reach, " m: snaps into shards of ", h.extents.y, " m");
}

void VividDebris::process(double delta) {
    if (manager->shutting_down.load() || manager->biome_data.is_null()) return;
    VIVID_PROF_SCOPE(DEBRIS);
    const uint64_t t0 = vivid_prof::now_usec();
    hulls_shown.store(manager->get_tree()->is_debugging_collisions_hint());
    if (in_flight && spawning.empty()) _apply();
    if (!spawning.empty() && manager->take_turn(spawn_waited)) {
        if (task_seed != manager->seed) { spawning.clear(); fresh.clear(); in_flight = false; }
        const uint64_t s0 = vivid_prof::now_usec();
        while (spawn_next < spawning.size() && spawn_next < (size_t)MAX_NEW_PIECES && spawning[spawn_next].vertices.size() > 0) {
            Built &next = spawning[spawn_next++];
            fresh.push_back(_place(_make(next), Transform3D(Basis(), next.centre))->body_id);
            if (vivid_prof::now_usec() - s0 > SPAWN_BUDGET_USEC || !manager->share_left()) break;
        }
        if (!spawning.empty() && (spawn_next >= spawning.size() || spawn_next >= (size_t)MAX_NEW_PIECES || spawning[spawn_next].vertices.size() == 0)) _finish_apply();
    }
    const uint64_t ts = vivid_prof::now_usec();
    _apply_struck();
    _apply_stamped();
    if (vivid_prof::now_usec() - ts > 3000) VIVID_LOG("[SLOW-DEBRIS] struck/stamped ", (double)(vivid_prof::now_usec() - ts) / 1000.0, " ms");
    const uint64_t t1 = vivid_prof::now_usec();
    slide_wait -= (float)delta;
    if (!held && !slides.empty() && slide_wait <= 0.0f) {
        slide_wait = SLIDE_STEP;
        Vector2i lo(INT_MAX, INT_MAX), hi(INT_MIN, INT_MIN);
        for (const VividVoxelEdits::Layer &l : slides.front()) { lo = lo.min(Vector2i(l.x, l.z)); hi = hi.max(Vector2i(l.x, l.z)); }
        manager->add_terrain_layers(slides.front());
        slides.erase(slides.begin());
        _stir(lo, hi);
    }
    // A search sees the ground come to rest. Its first one, over a world just opened, needs hundreds of files:
    // it begins when the workers have read them (EDITS-AHEAD) instead of holding up the frame.
    if (!held && !in_flight && slides.empty() && !pending.empty() && !manager->persistence.is_reading()) _dispatch();
    const uint64_t t2 = vivid_prof::now_usec();
    if (t2 - t0 > 4000) VIVID_LOG("[SLOW-DEBRIS] apply ", (double)(t1 - t0) / 1000.0, " (terrain ", remove_ms, ") dispatch ", (double)(t2 - t1) / 1000.0, " ms");
    if ((forget_timer -= (float)delta) <= 0.0f) { forget_timer = 2.0f; _forget_oldest(); }
    if (pieces.empty() && grounds.empty() && land.empty()) return;

    const uint64_t tick = Engine::get_singleton()->get_physics_frames();
    const bool new_tick = tick != last_tick;
    const float passed = (float)MIN(tick - last_tick, (uint64_t)8) / (float)Engine::get_singleton()->get_physics_ticks_per_second();
    const int ticks = (int)MIN(tick - last_tick, (uint64_t)3);
    last_tick = tick;
    const float fraction = (float)Engine::get_singleton()->get_physics_interpolation_fraction();
    bool let_go = false;
    float blocks_passed = 0.0f; // seconds the blocks were stepped, if they were
    bool blocks_new = false;
    {
        VIVID_PROF_SCOPE(BLOCKS);
        blocks_since += (float)delta;
        blocks_wait += (float)delta;
        const std::shared_ptr<BlocksJob> job = blocks_job;
        if ((blocks_new = _take_blocks())) {
            blocks_passed = (float)job->stepped * job->dt;
            blocks_every = MAX(blocks_passed, blocks_every + 0.2f * (CLAMP(blocks_wait, 0.0f, 0.25f) - blocks_every));
            blocks_wait = 0.0f;
        }
    }
    const float blocks_fraction = MIN(1.0f, blocks_since / blocks_every);
    const char *slow_what = "-"; // the dearest single call, for the log
    uint64_t slow_usec = 0;
    const auto timed = [&](const char *p_what, auto &&p_do) {
        const uint64_t a = vivid_prof::now_usec();
        p_do();
        const uint64_t b = vivid_prof::now_usec() - a;
        if (b > slow_usec) { slow_usec = b; slow_what = p_what; }
    };
    for (size_t i = 0; i < pieces.size();) {
        Piece &p = pieces[i];
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || body->is_queued_for_deletion()) { pieces.erase(pieces.begin() + (ptrdiff_t)i); continue; }
        if (p.returning) { i++; continue; } // REWIND
        if (!p.released && !p.merging) {
            p.wait += delta;
            if (_ready_to_fall(p)) {
                let_go = true;
                timed("let go", [&] { _let_go(p, body); });
                if (p.lay) _settle(p, body, true);
                p.lay = false;
                VIVID_LOG("[DEBRIS] let go of ", p.samples, " m3 after ", p.wait * 1000.0, " ms");
            }
        }
        p.age += (float)delta;
        if (p.settled) p.restless = MAX(0.0f, p.restless - (float)delta);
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
        if (!p.hits.empty() && p.cut && !p.striking && !p.stamping) timed("strike", [&] { _dispatch_strike(p); });
        if (p.released && p.slick && ((p.slick_time += (float)delta) > SLICK_SECONDS || p.settled ||
                                      body->get_global_position().distance_to(p.slick_from) > 0.7f * p.radius + 2.0f)) {
            p.slick = false;
            p.surface->set_friction(p.spec.friction);
            p.block.ground.friction = p.spec.friction;
        }
        if (p.stir > 0.0f) { // until the ground under it is as it was left, and a moment to notice
            p.wait += delta;
            if (p.stir > STIR_NOTICE && p.released && _ready_to_fall(p)) p.stir = STIR_NOTICE;
            if ((p.stir -= (float)delta) <= 0.0f) body->set_can_sleep(true);
        }
        if (p.settled && p.unsure && !p.stamping) {
            p.wait += delta;
            if (_ready_to_fall(p)) {
                p.unsure = false;
                bool firm = true;
                timed("support", [&] { firm = _props_hold(p, body); });
                if (!firm) {
                    _settle(p, body, false);
                    p.still = 0.0f;
                    p.before = p.now = body->get_global_transform();
                    body->set_sleeping(false);
                }
            }
        }
        if (p.released && !p.settled) {
            const float lag = p.slack.length();
            if (lag > 0.0f) p.slack *= MAX(0.0f, lag - (EASE_OUT + 3.0f * lag) * (float)delta) / lag;
            const bool stepped = p.shape ? blocks_new : new_tick;
            if (stepped)
                if (const auto life = lives.find(p.life); life != lives.end()) life->second.track.add(manager->world_time, _place_of(p, body), _velocity(p, body), p.radius);
            if (p.shape) _smooth(p, body, stepped, blocks_fraction, blocks_passed);
            else _smooth(p, body, stepped, fraction, passed);
            p.dent_pause -= (float)delta;
            if (new_tick && !p.shape && ((tick + i) % 4 == 0 || p.wet)) {
                const bool was = p.wet;
                float damp;
                const Vector3 lift = _in_water(p, body->get_global_position(), body->get_gravity() * p.gravity_scale, body->get_linear_velocity(), damp);
                if (p.wet || was) {
                    body->set_constant_force(lift * body->get_mass());
                    body->set_linear_damp(p.wet ? damp : (std::abs(p.gravity_scale) < 0.01f ? 0.6f : 0.0f));
                    body->set_angular_damp(p.wet ? 1.0f : (std::abs(p.gravity_scale) < 0.01f ? 0.6f : 0.0f));
                    body->set_can_sleep(!p.afloat); // the current moves it on
                }
            }
            if (new_tick && !p.shape && (tick + i) % 6 == 0 && _in_block(body->get_global_position())) p.lost = true; // ground to dust
            const bool driven = new_tick && !p.shape && (tick + i) % 6 == 0 && _in_ground(body);
            if (stepped) {
                float speed = _velocity(p, body).length();
                p.peak = MAX(speed, p.peak - 42.0f * (p.shape ? blocks_passed : passed)); // nor does a stone on a heap: it is the same blow over a few steps
                // SQUEEZED: a collision cannot make a body faster than it or what hit it was. The solver can:
                // a stone caught between a mountain and the ground left at 400 m/s, one beside a boulder hopped.
                // Whoever throws a piece on purpose does it through _push.
                if (!p.shape && speed > p.speed + 1.0f) {
                    float most = p.speed;
                    for (const Piece &q : pieces)
                        if (&q != &p && !q.settled && q.released && q.speed > most && q.now.origin.distance_to(p.now.origin) < q.radius + p.radius + 3.0f) most = q.speed;
                    const float limit = most + 1.0f;
                    if (speed > limit) {
                        body->set_linear_velocity(body->get_linear_velocity() * (limit / speed));
                        speed = limit;
                    }
                }
                const float depth = MIN(2.5f, 0.02f * p.speed * std::cbrt((float)p.samples));
                if (!p.shape && p.speed - speed > DENT_SPEED && depth > 0.3f && p.dent_pause <= 0.0f && !p.stamping && !p.striking && p.spec.softness <= 0.0f) {
                    p.dent_pause = 0.5f;
                    timed("dent", [&] { _dispatch_stamp(p, body->get_global_transform(), false, depth); });
                }
                if (p.shape && p.block.crushed > (p.block.v.length() + p.block.w.length() * p.radius < CRUSH_SLOW ? CRUSH_TOLD : CRUSH_DEEP) && p.dent_pause <= 0.0f && !p.stamping && !p.striking) {
                    p.dent_pause = 0.4f;
                    p.block.crushed = 0.0f;
                    timed("crush", [&] { _dispatch_stamp(p, p.block.at, false, 6.0f, true); });
                }
                if (p.spec.merges && p.peak - speed > 1.5f) p.fell = true;
                p.crack_pause -= 1.0f / 60.0f;
                if (p.shape && p.block.snapped >= 0 && p.crack_pause <= 0.0f && !p.striking && !p.stamping && p.hits.empty() && _expected() < CROWD)
                    timed("snap", [&] { _snap(p, body, p.block.snapped); });
                p.block.snapped = -1;
                if (p.settled) { i++; continue; }
                const float crack = _crack_speed(p);
                if (p.peak - speed > crack && p.crack_pause <= 0.0f && !p.striking && p.hits.empty() && _expected() < MAX_PIECES - SNAP_SHARDS) {
                    p.crack_pause = 0.8f;
                    const Transform3D xf = body->get_global_transform();
                    Hit h;
                    h.shape = BRUSH_CRACK;
                    h.centre = p.centre + xf.basis.xform_inv(p.heading * 0.6f * p.radius); // where it hit
                    h.extents.x = CLAMP(2.0f + 4.0f * ((p.peak - speed) / crack - 1.0f), 2.0f, 9.0f);
                    h.time = manager->world_time;
                    p.hits.push_back(h);
                    VIVID_LOG("[DEBRIS] ", p.samples, " m3 lands at ", p.peak, " m/s and cracks");
                    p.peak = speed;
                }
                p.heading = _velocity(p, body).normalized();
                p.speed = speed;
                if (!p.shape && speed > 3.0f) p.restless = 0.0f; // it falls anew
                p.wake_pause -= 1.0f / 60.0f;
                if (speed > (p.shape ? 0.15f : 0.6f) && p.wake_pause <= 0.0f) {
                    p.wake_pause = 1.0f;
                    const auto box = [](const Piece &of) {
                        const MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(of.look_id));
                        return look ? look->get_global_transform().xform(look->get_aabb()) : AABB();
                    };
                    const AABB mine = box(p).grow(0.5f);
                    for (Piece &q : pieces) { // what may lie on it loses its support; a block does not lie on a stone
                        RigidBody3D *other = &q == &p || !q.settled || q.merging || (q.shape && !p.shape) ? nullptr : Object::cast_to<RigidBody3D>(ObjectDB::get_instance(q.body_id));
                        if (!other) continue;
                        if (other->get_global_position().y < body->get_global_position().y || !mine.intersects(box(q))) continue;
                        q.unsure = true;
                    }
                }
            }
            // A heap that has been creeping for long is called at rest sooner: nobody watches it
            // any more, and every body awake in it costs a share of each physics step.
            p.restless += (float)delta;
            const float ease = p.spec.merges ? (p.fell ? 10.0f : 4.0f) : CLAMP(p.restless / (p.samples < 200 ? 1.5f : 4.0f), 1.0f, 3.0f); // soil does not balance on an edge, and once it has hit the ground it is a heap
            {
                const Transform3D now = p.shape ? p.block.at : body->get_global_transform();
                float off = 0.0f;
                for (int k = 0; k < 3; k++) off = MAX(off, now.basis.get_column(k).distance_to(p.anchor.basis.get_column(k)));
                off = off * p.radius + now.origin.distance_to(p.anchor.origin);
                p.anchored += (float)delta;
                if (off > DRIFT * CLAMP(p.restless / BLOCK_PATIENCE, 1.0f, 3.0f)) { p.anchor = now; p.anchored = 0.0f; }
            }
            const bool stays = p.anchored > DRIFT_SECONDS && (!p.shape || p.block.crushed <= CRUSH_TOLD) && p.slack.length() < 0.1f;
            const bool slow = stays || (p.shape ? p.block.v.length() + p.block.w.length() * p.radius < MAX(p.spec.merges ? 4.0f : 1.0f, CLAMP(p.restless / BLOCK_PATIENCE, 1.0f, 3.0f)) * BLOCK_STILL && p.block.crushed <= CRUSH_TOLD
                                      : body->get_linear_velocity().length() < SETTLE_SPEED * ease && body->get_angular_velocity().length() < SETTLE_SPIN * ease);
            // A piece that floats is free to be pushed; one that only just began to fall is slow too.
            p.still = slow && (stays || p.slack == Vector3()) && p.stir <= 0.0f && p.gravity_scale > 0.0f && !p.afloat ? p.still + (float)delta : 0.0f;
            if (p.still == 0.0f) p.props.clear();
            else if (stepped && p.props.empty() && p.still > SETTLE_SECONDS / 4.0f) _note_props(p, body);
            if ((!p.shape && body->is_sleeping()) || (p.still > SETTLE_SECONDS / (p.spec.merges ? 3.0f : 1.0f) && !p.props.empty()) || driven) {
                p.buried = driven;
                if (driven) VIVID_LOG("[DEBRIS] ", p.samples, " m3 driven into the ground");
                if (p.gravity_scale > 0.0f) {
                    timed("settle", [&] { _settle(p, body, true); });
                    _smooth(p, body, true, 1.0f, passed);
                    if (MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(p.look_id))) look->set_transform(Transform3D());
                }
            }
        }
        if (p.no_merge && p.merge_wait > 0.0f && (p.merge_wait -= (float)delta) <= 0.0f && ++p.merge_tries < 8) p.no_merge = false;
        if (p.settled && p.spec.merges && !p.no_merge && !p.stamping && !p.striking && p.hits.empty())
            timed("merge", [&] { _dispatch_stamp(p, body->get_global_transform(), true, 0.0f); });
        const bool lost = p.lost;
        if (lost || (p.samples < SMALL_SAMPLES && !p.stamping && p.age > SMALL_LIFETIME && p.settled && !_seen(p))) {
            _over(p, body);
            body->queue_free();
            pieces.erase(pieces.begin() + (ptrdiff_t)i);
            continue;
        }
        i++;
    }
    if (new_tick) _make_room();
    { VIVID_PROF_SCOPE(BLOCKS); _step_blocks(ticks); } // after all that was done to them in this frame
    const uint64_t t5 = vivid_prof::now_usec();
    if (t5 - t2 > 3000) VIVID_LOG("[SLOW-DEBRIS] pieces ", (double)(t5 - t2) / 1000.0, " ms: worst ", slow_what, " ", (double)slow_usec / 1000.0, " ms");
    ground_timer -= (float)delta;
    if (let_go || ground_timer <= 0.0f) { // the ground is there before the piece moves
        ground_timer = GROUND_EVERY;
        const uint64_t t3 = vivid_prof::now_usec();
        _update_ground();
        _update_land();
        const uint64_t t4 = vivid_prof::now_usec();
        if (t4 - t3 > 4000) VIVID_LOG("[SLOW-DEBRIS] far ground ", (double)(t4 - t3) / 1000.0, " ms");
    }
}

void VividDebris::clear() {
    for (const Piece &p : pieces)
        if (Node *n = Object::cast_to<Node>(ObjectDB::get_instance(p.body_id))) n->queue_free();
    pieces.clear();
    _drop_shards();
    if (!spawning.empty()) { spawning.clear(); fresh.clear(); in_flight = false; }
    for (Ground &g : grounds) _free_ground(g);
    grounds.clear();
    laid.clear();
    land.clear();
    land_view.reset();
    pending.clear();
    slides.clear();
    lives.clear();
    rebuilt.clear();
    held = false;
}
