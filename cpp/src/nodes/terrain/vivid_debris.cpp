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
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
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
#include <unordered_map>

using namespace godot;

namespace {

constexpr int64_t MAX_GRID = 24000000;  // samples of one piece's mesh grid (~100 MB)
constexpr size_t MAX_COLUMNS = 40000;   // a "piece" wider than this is the world itself
constexpr int MAX_SNAPSHOT_CHUNKS = 128;

int64_t key_of(int x, int z) { return ((int64_t)x << 32) | (uint32_t)z; }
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
};

// ===== WORKER =====

void VividDebris::_build_piece(const Task &p_task, Built &r_piece) {
    int lo[3] = { INT_MAX, INT_MAX, INT_MAX }, hi[3] = { INT_MIN, INT_MIN, INT_MIN };
    Vector3 sum;
    double mass = 0.0;
    int64_t samples = 0;
    int64_t of_kind[VividGroundMaterial::KIND_COUNT] = {};
    for (const VividVoxelEdits::Run &r : r_piece.runs) {
        lo[0] = std::min(lo[0], r.x); hi[0] = std::max(hi[0], r.x);
        lo[1] = std::min(lo[1], r.y0); hi[1] = std::max(hi[1], r.y1);
        lo[2] = std::min(lo[2], r.z); hi[2] = std::max(hi[2], r.z);
    }
    const Vector3 corner((float)lo[0], (float)lo[1], (float)lo[2]);
    for (const VividVoxelEdits::Run &r : r_piece.runs) {
        const int n = r.y1 - r.y0 + 1;
        const float mid = 0.5f * (float)(r.y0 + r.y1);
        const int kind = p_task.biome->ground_kind_at((float)r.x, (float)r.z, p_task.height(r.x, r.z) - mid);
        of_kind[kind] += n;
        mass += (double)n * p_task.specs[kind].density;
        sum += (Vector3((float)r.x, mid, (float)r.z) - corner) * (float)n;
        samples += n;
    }
    r_piece.samples = (int)samples;
    r_piece.mass = (float)mass;
    r_piece.centre = corner + sum / (float)samples;
    r_piece.spec = p_task.specs[std::max_element(of_kind, of_kind + VividGroundMaterial::KIND_COUNT) - of_kind];

    // The real density around the piece, with everything that is not the piece turned to air.
    const int PAD = 2;
    const int sx = std::max(hi[0] - lo[0], hi[2] - lo[2]) + 1 + 2 * PAD, sy = hi[1] - lo[1] + 1 + 2 * PAD;
    if ((int64_t)sx * sx * sy > MAX_GRID) { r_piece.runs.clear(); return; }
    const Vector3 origin = corner - Vector3(PAD, PAD, PAD);
    const int ox = lo[0] - PAD, oy = lo[1] - PAD, oz = lo[2] - PAD;
    std::vector<float> d((size_t)sx * sx * sy);
    for (int z = 0; z < sx; z++)
        for (int x = 0; x < sx; x++)
            p_task.biome->fill_density_column(p_task.height(ox + x, oz + z), (float)(ox + x), (float)(oz + z),
                                              (float)oy, 1.0f, sy, sx, &d[(size_t)z * sy * sx + x]);
    for (const auto &c : p_task.chunks) c.second->edits.apply_to_grid(d.data(), sx, sy, origin, 1.0f);
    std::vector<uint8_t> mine(d.size(), 0);
    for (const VividVoxelEdits::Run &r : r_piece.runs)
        for (int y = r.y0; y <= r.y1; y++) mine[((size_t)(r.z - oz) * sy + (y - oy)) * sx + (r.x - ox)] = 1;
    for (size_t i = 0; i < d.size(); i++) {
        if (mine[i]) d[i] = std::max(d[i], 0.02f);
        else if (d[i] >= 0.0f) d[i] = -0.5f;
    }

    VividSurfaceNetsMesher::MeshData mesh = VividSurfaceNetsMesher::generate_mesh(
        d.data(), sx, sx - 1, 1, origin.y, sy, p_task.sharpness, 0, 0);
    const int count = mesh.vertices.size();
    if (count == 0) return;
    r_piece.colors = p_task.biome->cover_colors(mesh.vertices, origin.x, origin.z);
    r_piece.normals = mesh.normals;
    r_piece.indices = mesh.indices;
    std::vector<Vector3> verts((size_t)count);
    std::vector<Vector2> cut((size_t)count);
    std::vector<float> rest((size_t)count * 3);
    const Vector3 *v = mesh.vertices.ptr();
    for (int i = 0; i < count; i++) {
        const Vector3 w(v[i].x + origin.x, v[i].y, v[i].z + origin.z);
        const Task::Chunk *c = p_task.chunk_at((int)std::floor(w.x), (int)std::floor(w.z));
        const float t = c ? c->edits.cut_time_at(w) : -1.0f;
        cut[(size_t)i] = t < 0.0f ? Vector2() : Vector2(1.0f, t);
        verts[(size_t)i] = w - r_piece.centre;
        rest[(size_t)i * 3] = w.x; rest[(size_t)i * 3 + 1] = w.y; rest[(size_t)i * 3 + 2] = w.z;
    }

    // One hull per vertical block of the piece (at most 5 x 5): a felled hill keeps its outline.
    const float cell = std::max(4.0f, (float)(sx - 2 * PAD) / 5.0f);
    std::map<std::pair<int, int>, std::vector<Vector3>> blocks;
    const int32_t *idx = mesh.indices.ptr();
    for (int t = 0; t + 2 < (int)mesh.indices.size(); t += 3) {
        const Vector3 &a = verts[(size_t)idx[t]], &b = verts[(size_t)idx[t + 1]], &c = verts[(size_t)idx[t + 2]];
        const Vector3 m = (a + b + c) / 3.0f + r_piece.centre - origin;
        std::vector<Vector3> &block = blocks[{ (int)std::floor((m.x - PAD) / cell), (int)std::floor((m.z - PAD) / cell) }];
        block.push_back(a); block.push_back(b); block.push_back(c);
    }
    for (const auto &b : blocks) r_piece.hulls.push_back(hull_points(b.second));
    r_piece.vertices = pack<PackedVector3Array>(verts);
    r_piece.cut = pack<PackedVector2Array>(cut);
    r_piece.rest = pack<PackedFloat32Array>(rest);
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
    for (size_t i = 0; i < parts.size() && i < (size_t)MAX_NEW_PIECES && !mgr->shutting_down.load(); i++) _build_piece(*t, parts[i]);
    if (!parts.empty()) {
        vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[DEBRIS] %d piece(s), largest %d m3, %d columns read, %.1f ms on a worker",
                             (int)parts.size(), parts[0].samples, (int)columns.size(), (double)(vivid_prof::now_usec() - t0) / 1000.0);
    }

    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.result = std::move(parts);
        mgr->debris.result_ready = true;
    }
    t.reset(); // drops the biome reference before the barrier opens
    mgr->jobs.workers_in_flight.fetch_sub(1);
}

// ===== MAIN THREAD =====

void VividDebris::request_check(const Vector2i &p_min, const Vector2i &p_max) {
    if (manager->is_editor_mode || manager->shutting_down.load()) return;
    pending.push_back({ p_min, p_max });
    // The physics engine does not wake a body whose support was carved away: it would hang there.
    for (Piece &p : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body) continue;
        const Vector3 at = body->get_global_position();
        if (at.x + p.radius < (float)p_min.x || at.x - p.radius > (float)p_max.x ||
            at.z + p.radius < (float)p_min.y || at.z - p.radius > (float)p_max.y) continue;
        p.stir = STIR_SECONDS;
        body->set_can_sleep(false);
        body->set_sleeping(false);
    }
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
        auto copy = std::make_unique<Task::Chunk>();
        copy->heights = chunk->get_cached_heightmap();
        copy->edits.copy_from(chunk->sparse_voxel_chunk->get_edits());
        t->chunks[{ c.x, c.y }] = std::move(copy);
        for (const Vector2i &step : { Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1) }) open.push_back(c + step);
    }
    if (t->chunks.empty()) return;

    in_flight = true;
    task_seed = manager->seed;
    manager->jobs.workers_in_flight.fetch_add(1); // released by the worker on every exit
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
    in_flight = false;
    if (task_seed != manager->seed) return;
    std::vector<VividVoxelEdits::Run> all;
    for (const Built &p : parts) all.insert(all.end(), p.runs.begin(), p.runs.end());
    if (all.empty()) return;
    manager->remove_terrain_runs(all);
    int made = 0;
    for (Built &p : parts) {
        if (made >= MAX_NEW_PIECES || p.vertices.size() == 0) break; // sorted: the rest has no mesh
        _spawn(p);
        made++;
    }
}

void VividDebris::_spawn(Built &p_piece) {
    if (material.is_null()) {
        const Ref<ShaderMaterial> source = manager->terrain_material;
        if (source.is_valid()) {
            material = source->duplicate();
            material->set_shader_parameter("detached", true);
        }
    }
    // Over the limit: the smallest old piece makes room.
    while ((int)pieces.size() >= MAX_PIECES) {
        size_t victim = 0;
        for (size_t i = 1; i < pieces.size(); i++) if (pieces[i].samples < pieces[victim].samples) victim = i;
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
    body->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::FAR_GROUND | vivid_layers::DEBRIS |
                             vivid_layers::BARRIER | vivid_layers::PLAYER | vivid_layers::ENEMY);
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
    float radius = 0.0f;
    for (const PackedVector3Array &points : p_piece.hulls) {
        Ref<ConvexPolygonShape3D> hull;
        hull.instantiate();
        hull->set_points(points);
        CollisionShape3D *shape = memnew(CollisionShape3D);
        shape->set_shape(hull);
        body->add_child(shape);
        for (int i = 0; i < points.size(); i++) radius = MAX(radius, points[i].length());
    }
    body->set_position(p_piece.centre); // before entering the tree: never a step at the origin
    manager->add_child(body);

    Piece piece;
    piece.body_id = body->get_instance_id();
    piece.samples = p_piece.samples;
    piece.radius = radius;
    // Let go once every chunk that lost a part of it shows and collides without it.
    const int cs = manager->chunk_size;
    std::map<std::pair<int, int>, bool> seen;
    for (const auto &r : p_piece.runs) seen[{ floor_div(r.x, cs), floor_div(r.z, cs) }] = true;
    for (const auto &c : seen) {
        const Vector2i coords(c.first.first, c.first.second);
        if (!manager->active_chunks.has(coords)) continue;
        const VividTerrainChunk *chunk = manager->active_chunks[coords];
        if (chunk && chunk->sparse_voxel_chunk) piece.waiting.emplace_back(coords, chunk->sparse_voxel_chunk->get_edit_revision());
    }
    pieces.push_back(std::move(piece));
}

bool VividDebris::_ready_to_fall(Piece &p_piece) {
    if (p_piece.wait > RELEASE_TIMEOUT) return true;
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
    for (Piece &piece : pieces) {
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(piece.body_id));
        if (!body || !piece.released) continue;
        const Vector3 at = body->get_global_position();
        const float reach = piece.radius + 4.0f;
        bool on_loaded_land = true;
        for (int z = (int)std::floor((at.z - reach) / cs); z <= (int)std::floor((at.z + reach) / cs); z++) {
            for (int x = (int)std::floor((at.x - reach) / cs); x <= (int)std::floor((at.x + reach) / cs); x++) {
                const Vector2i coords(x, z);
                const VividTerrainChunk *chunk = manager->active_chunks.has(coords) ? manager->active_chunks[coords] : nullptr;
                const int full = cs + 1;
                if (!chunk || chunk->get_cached_heightmap().size() != full * full) { on_loaded_land = false; continue; }
                if (chunk->has_voxel_collision()) continue;
                const uint32_t revision = chunk->sparse_voxel_chunk ? chunk->sparse_voxel_chunk->get_edit_revision() : 0;
                Ground *have = nullptr;
                for (Ground &g : grounds) if (g.coords == coords) have = &g;
                if (have) {
                    have->used = true;
                    if (have->revision == revision) continue;
                    _free_ground(*have);
                } else {
                    grounds.push_back(Ground());
                    have = &grounds.back();
                    have->coords = coords;
                    have->used = true;
                }
                have->revision = revision;
                PackedFloat32Array heights = chunk->get_cached_heightmap();
                float low = 1e9f, high = -1e9f;
                float *h = heights.ptrw();
                for (int k = 0; k < full * full; k++) {
                    if (chunk->sparse_voxel_chunk && !chunk->sparse_voxel_chunk->get_edits().is_empty())
                        h[k] = chunk->sparse_voxel_chunk->get_edits().carve_height((float)(x * cs + k % full), (float)(z * cs + k / full), h[k]);
                    low = MIN(low, h[k]);
                    high = MAX(high, h[k]);
                }
                PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
                Dictionary data;
                data["width"] = full;
                data["depth"] = full;
                data["heights"] = heights;
                data["min_height"] = low;
                data["max_height"] = high;
                have->shape = ps->heightmap_shape_create();
                ps->shape_set_data(have->shape, data);
                have->body = ps->body_create();
                ps->body_set_mode(have->body, PhysicsServer3D::BODY_MODE_STATIC);
                ps->body_set_collision_layer(have->body, vivid_layers::FAR_GROUND);
                ps->body_set_collision_mask(have->body, vivid_layers::NONE);
                ps->body_add_shape(have->body, have->shape);
                ps->body_set_state(have->body, PhysicsServer3D::BODY_STATE_TRANSFORM,
                                   Transform3D(Basis(), Vector3(((float)x + 0.5f) * cs, 0.0f, ((float)z + 0.5f) * cs)));
                ps->body_set_space(have->body, manager->get_world_3d()->get_space());
            }
        }
        // Over land that is not loaded there is nothing to fall on: hold it until it is.
        if (body->is_freeze_enabled() == on_loaded_land) body->set_freeze_enabled(!on_loaded_land);
    }
    for (size_t i = 0; i < grounds.size();) {
        if (grounds[i].used) { i++; continue; }
        _free_ground(grounds[i]);
        grounds.erase(grounds.begin() + (ptrdiff_t)i);
    }
}

void VividDebris::process(double delta) {
    if (manager->shutting_down.load() || manager->biome_data.is_null()) return;
    VIVID_PROF_SCOPE(DEBRIS);
    if (in_flight) _apply();
    if (!in_flight && !pending.empty()) _dispatch();
    if (pieces.empty() && grounds.empty()) return;

    bool let_go = false;
    for (size_t i = 0; i < pieces.size();) {
        Piece &p = pieces[i];
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body || body->is_queued_for_deletion()) { pieces.erase(pieces.begin() + (ptrdiff_t)i); continue; }
        if (!p.released) {
            p.wait += delta;
            if (_ready_to_fall(p)) p.released = let_go = true;
        }
        p.age += (float)delta;
        if (p.stir > 0.0f && (p.stir -= (float)delta) <= 0.0f) body->set_can_sleep(true);
        const bool lost = body->get_global_position().y < -400.0f;
        if (lost || (p.samples < SMALL_SAMPLES && p.age > SMALL_LIFETIME && body->is_sleeping())) {
            body->queue_free();
            pieces.erase(pieces.begin() + (ptrdiff_t)i);
            continue;
        }
        i++;
    }
    ground_timer -= (float)delta;
    if (let_go || ground_timer <= 0.0f) { // the ground is there before the piece moves
        ground_timer = 0.2f;
        _update_ground();
    }
}

void VividDebris::clear() {
    for (const Piece &p : pieces)
        if (Node *n = Object::cast_to<Node>(ObjectDB::get_instance(p.body_id))) n->queue_free();
    pieces.clear();
    for (Ground &g : grounds) _free_ground(g);
    grounds.clear();
    pending.clear();
}
