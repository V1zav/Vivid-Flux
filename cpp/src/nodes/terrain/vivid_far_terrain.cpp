#include "vivid_far_terrain.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>

#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

using namespace godot;

struct VividFarTerrain::Task {
    uint64_t manager_id = 0;
    Ref<VividBiomeData> biome;
    Vector2i center;
    int chunk_size = 32;
    std::map<std::pair<int, int>, std::shared_ptr<const VividVoxelEdits>> edits;

    float height(float p_x, float p_z, float p_step) const {
        const float h = biome->calculate_height_coarse(p_x, p_z, p_step); // a river must not fall between the samples
        if (edits.empty()) return h;
        const auto it = edits.find({ (int)std::floor(p_x / (float)chunk_size), (int)std::floor(p_z / (float)chunk_size) });
        return it == edits.end() ? h : it->second->carve_height(p_x, p_z, h);
    }
};

namespace {

struct Shell {
    std::vector<Vector3> v, n;
    std::vector<Vector2> uv; // the chunk that owns the vertex, for the mask lookup
    std::vector<int32_t> idx;
};

// One square tile: SEG x SEG quads plus a skirt that hides the step to any neighbour.
template <typename Heights>
void add_tile(Shell &r, const Heights &p_land, float p_x, float p_z, float p_size, int p_seg,
              const Vector2 &p_owner, std::vector<float> &p_h) {
    const float step = p_size / (float)p_seg;
    const int m = p_seg + 3; // one extra sample on each side for the normals
    p_h.resize((size_t)m * m);
    for (int j = 0; j < m; j++)
        for (int i = 0; i < m; i++)
            p_h[(size_t)j * m + i] = p_land.height(p_x + (float)(i - 1) * step, p_z + (float)(j - 1) * step, step);

    const int base = (int)r.v.size(), w = p_seg + 1;
    for (int j = 0; j < w; j++) {
        for (int i = 0; i < w; i++) {
            const float *c = &p_h[(size_t)(j + 1) * m + i + 1];
            r.v.push_back(Vector3(p_x + (float)i * step, c[0], p_z + (float)j * step));
            r.n.push_back(Vector3(c[-1] - c[1], 2.0f * step, c[-m] - c[m]).normalized());
            r.uv.push_back(p_owner);
        }
    }
    for (int j = 0; j < p_seg; j++) {
        for (int i = 0; i < p_seg; i++) {
            const int a = base + j * w + i;
            for (int k : { a, a + 1, a + w + 1, a, a + w + 1, a + w }) r.idx.push_back(k);
        }
    }
    // Border walked in the surface's own winding; the skirt face runs the other way.
    std::vector<int> rim;
    for (int i = 0; i < p_seg; i++) rim.push_back(base + i);
    for (int j = 0; j < p_seg; j++) rim.push_back(base + j * w + p_seg);
    for (int i = p_seg; i > 0; i--) rim.push_back(base + p_seg * w + i);
    for (int j = p_seg; j > 0; j--) rim.push_back(base + j * w);
    const int low = (int)r.v.size(), count = (int)rim.size();
    for (int k : rim) {
        const Vector3 p = r.v[(size_t)k], q = r.n[(size_t)k];
        r.v.push_back(p - Vector3(0.0f, step, 0.0f));
        r.n.push_back(q);
        r.uv.push_back(p_owner);
    }
    for (int k = 0; k < count; k++) {
        const int next = (k + 1) % count;
        for (int t : { rim[(size_t)next], rim[(size_t)k], low + k, rim[(size_t)next], low + k, low + next })
            r.idx.push_back(t);
    }
}

template <typename Packed, typename T>
Packed pack(const std::vector<T> &p_from) {
    Packed out;
    out.resize((int64_t)p_from.size());
    std::memcpy(out.ptrw(), p_from.data(), sizeof(T) * p_from.size());
    return out;
}

} // namespace

void VividFarTerrain::_build(void *p_userdata) {
    Task *t = static_cast<Task *>(p_userdata);
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (!mgr) { memdelete(t); return; } // only after the barrier drained; see _voxelize_chunk_task

    const uint64_t t0 = vivid_prof::now_usec();
    Shell s;
    std::vector<float> heights;
    const float cs = (float)t->chunk_size;
    for (int bz = -FAR_BLOCKS; bz < FAR_BLOCKS; bz++) {
        if (mgr->shutting_down.load()) break;
        for (int bx = -FAR_BLOCKS; bx < FAR_BLOCKS; bx++) {
            const int cx = t->center.x + bx * BLOCK, cz = t->center.y + bz * BLOCK;
            const bool close = bx >= -NEAR_BLOCKS && bx < NEAR_BLOCKS && bz >= -NEAR_BLOCKS && bz < NEAR_BLOCKS;
            if (!close) {
                add_tile(s, *t, (float)cx * cs, (float)cz * cs, cs * BLOCK, 8,
                         Vector2((float)cx, (float)cz), heights);
                continue;
            }
            for (int j = cz; j < cz + BLOCK; j++)
                for (int i = cx; i < cx + BLOCK; i++)
                    add_tile(s, *t, (float)i * cs, (float)j * cs, cs, 4, Vector2((float)i, (float)j), heights);
        }
    }

    if (!mgr->shutting_down.load()) {
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        const PackedVector3Array vertices = pack<PackedVector3Array>(s.v);
        arrays[Mesh::ARRAY_VERTEX] = vertices;
        arrays[Mesh::ARRAY_NORMAL] = pack<PackedVector3Array>(s.n);
        arrays[Mesh::ARRAY_TEX_UV] = pack<PackedVector2Array>(s.uv);
        arrays[Mesh::ARRAY_COLOR] = t->biome->cover_colors(vertices, 0.0f, 0.0f);
        arrays[Mesh::ARRAY_INDEX] = pack<PackedInt32Array>(s.idx);
        Ref<ArrayMesh> mesh; // packed here: 5-7 ms the main thread does not pay
        mesh.instantiate();
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
        std::lock_guard<std::mutex> lock(mgr->far_terrain.result_mutex);
        mgr->far_terrain.result = mesh;
        mgr->far_terrain.result_ready = true;
    }
    vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[FAR] shell of %d vertices, %d edited chunk(s), %.1f ms on a worker",
                         (int)s.v.size(), (int)t->edits.size(), (double)(vivid_prof::now_usec() - t0) / 1000.0);
    memdelete(t); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

void VividFarTerrain::_request(const Vector2i &p_center) {
    center = p_center;
    built_seed = manager->seed;
    requested = true;
    in_flight = true;
    Task *t = memnew(Task);
    t->manager_id = manager->get_instance_id();
    t->biome = manager->biome_data;
    t->center = p_center;
    t->chunk_size = manager->chunk_size;
    for (const Vector2i &c : manager->persistence.edited_chunks_of(manager->seed)) {
        if (!_in_reach(c)) continue;
        const std::shared_ptr<VividVoxelEdits> e = manager->persistence.loaded_edits_of(manager->seed, c);
        if (!e) { to_load.push_back(c); continue; } // drawn untouched until it is read
        if (e->is_empty()) continue;
        auto copy = std::make_shared<VividVoxelEdits>();
        copy->copy_from(*e);
        t->edits[{ c.x, c.y }] = copy;
    }
    building_stamp = stamp;
    stale = stale_in_sight = in_a_hurry = false;
    asked_usec = vivid_prof::now_usec();
    manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividFarTerrain::_build, t);
}

void VividFarTerrain::_apply() {
    Ref<ArrayMesh> mesh;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        if (!result_ready) return;
        mesh = result;
        result.unref();
        result_ready = false;
    }
    in_flight = false;
    if (built_seed != manager->seed) return; // the world changed meanwhile; process() asks again

    if (!instance) {
        const Ref<ShaderMaterial> source = manager->terrain_material;
        if (source.is_null()) return; // the shell needs the mask branch of terrain.gdshader
        material = source->duplicate();
        mask.resize(MASK_SIZE * MASK_SIZE);
        mask.fill(0);
        mask_image = Image::create_from_data(MASK_SIZE, MASK_SIZE, false, Image::FORMAT_R8, mask);
        mask_texture = ImageTexture::create_from_image(mask_image);
        material->set_shader_parameter("far_shell", true);
        material->set_shader_parameter("chunk_mask", mask_texture);
        instance = memnew(MeshInstance3D);
        instance->set_name("FarTerrain");
        instance->set_material_override(material);
        // Casts shadows: the sunlit back of a mountain is often shell only, and without it the
        // light would come through the hollow side.
        manager->add_child(instance);
    }
    instance->set_mesh(mesh);
    shown_stamp = building_stamp;
}

int VividFarTerrain::radius_m() const { return FAR_BLOCKS * BLOCK * manager->chunk_size; }

bool VividFarTerrain::_in_reach(const Vector2i &p_coords) const {
    return std::abs(p_coords.x - center.x) <= FAR_BLOCKS * BLOCK + 1 && std::abs(p_coords.y - center.y) <= FAR_BLOCKS * BLOCK + 1;
}

void VividFarTerrain::edited(const Vector2i &p_coords) {
    if (!requested || !_in_reach(p_coords)) return;
    stamp++;
    stale = true;
    stale_in_sight = stale_in_sight || !manager->active_chunks.has(p_coords);
    edited_usec = vivid_prof::now_usec();
}

void VividFarTerrain::_update_mask() {
    uint8_t now[MASK_SIZE * MASK_SIZE] = {};
    for (const KeyValue<Vector2i, VividTerrainChunk *> &pair : manager->active_chunks) {
        const VividTerrainChunk *chunk = pair.value;
        if (!chunk || chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;
        now[(pair.key.y & (MASK_SIZE - 1)) * MASK_SIZE + (pair.key.x & (MASK_SIZE - 1))] = 255;
    }
    if (std::memcmp(now, mask.ptr(), sizeof(now)) == 0) return;
    std::memcpy(mask.ptrw(), now, sizeof(now));
    mask_image->set_data(MASK_SIZE, MASK_SIZE, false, Image::FORMAT_R8, mask);
    mask_texture->update(mask_image);
}

void VividFarTerrain::process(const Vector3 &p_player_pos) {
    if (manager->shutting_down.load() || manager->biome_data.is_null() || p_player_pos == Vector3()) return;
    VIVID_PROF_SCOPE(FAR_SHELL);
    if (in_flight && manager->take_turn(waited)) _apply();
    if (instance) _update_mask();
    if (!to_load.empty()) { // a file or two a frame; when all are read the shell is built again
        const uint64_t t0 = vivid_prof::now_usec();
        while (!to_load.empty() && vivid_prof::now_usec() - t0 < 1000) {
            if (manager->persistence.is_reading(to_load.back())) return; // EDITS-AHEAD
            manager->edits_of(to_load.back());
            if (manager->water) manager->water->edited(to_load.back());
            to_load.pop_back();
        }
        if (to_load.empty()) stale = stale_in_sight = true;
        return;
    }
    if (in_flight) return;

    const Vector2i chunk = manager->world_to_chunk_coords(p_player_pos.x, p_player_pos.z);
    const bool far_off = std::abs(chunk.x - center.x) > BLOCK || std::abs(chunk.y - center.y) > BLOCK;
    const uint64_t now = vivid_prof::now_usec();
    const bool edits_wait = stale && (in_a_hurry || (stale_in_sight && now - asked_usec > SIGHT_PAUSE_USEC) || now - edited_usec > EDIT_PAUSE_USEC);
    if (requested && !far_off && built_seed == manager->seed && !edits_wait) return;
    auto snap = [](int v) { return (int)std::lround((float)v / (float)BLOCK) * BLOCK; };
    _request(Vector2i(snap(chunk.x), snap(chunk.y)));
}
