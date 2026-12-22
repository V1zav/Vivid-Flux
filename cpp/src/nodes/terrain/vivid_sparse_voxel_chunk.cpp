#include "vivid_sparse_voxel_chunk.h"
#include "vivid_terrain_manager.h"
#include "vivid_marching_cubes_mesher.h"
#include "vivid_surface_nets_mesher.h"
#include "vivid_voxel_sampler.h"
#include "vivid_voxel_edits.h"
#include "../../core/vivid_physics_layers.h"
#include "vivid_brick_grid.h"
#include "vivid_voxel_modification.h"
#include "../../data/resources/vivid_biome_data.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/surface_tool.hpp>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/physics_server3d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace godot;

// ===== CONSTRUCTOR / DESTRUCTOR =====

// PROFESSIONAL NOTE (pre-alpha-0.15 FIX):
//   MeshInstance3D creation moved from constructor to NOTIFICATION_ENTER_TREE
//   to comply with Godot best practices. Constructor does minimal work only.
VividSparseVoxelChunk::VividSparseVoxelChunk() {
    // Minimal constructor — no SceneTree operations here
}

// DTOR-UAF (2026-12-20): the destructor touches NO node. Godot frees a node's children on
// NOTIFICATION_PREDELETE, before this destructor body runs, so mesh_instance / collision_body
// already point at freed memory here. It used to call cleanup_voxel_data(), whose
// mesh_instance->is_inside_tree() read that memory — an intermittent signal 11 at quit and on
// chunk frees (logs/fault.txt: ~VividSparseVoxelChunk -> cleanup_voxel_data -> is_inside_tree).
// Cleanup happens on EXIT_TREE; plain data members free themselves.
VividSparseVoxelChunk::~VividSparseVoxelChunk() {}

// ========================================================================
// PROFESSIONAL NOTE: _notification — lifecycle management
// ========================================================================

void VividSparseVoxelChunk::_notification(int p_what) {
    // PROFESSIONAL NOTE: Create MeshInstance3D when entering the scene tree
    // This is the Godot-recommended place for node creation
    if (p_what == NOTIFICATION_ENTER_TREE) {
        if (!mesh_instance) {
            mesh_instance = memnew(MeshInstance3D);
            add_child(mesh_instance);
        }
        // MATERIAL FIX (2026-08-12): apply the material cached before we had a mesh_instance.
        if (material_override_cache.is_valid()) {
            mesh_instance->set_material_override(material_override_cache);
        }
    }
    
    // PROFESSIONAL NOTE: Full cleanup on exit tree
    if (p_what == NOTIFICATION_EXIT_TREE) {
        // TEARDOWN RACE: cleanup_voxel_data() frees height_data_cache — the exact buffer a
        // meshing worker holds a raw pointer into. The sparse layer is a CHILD of the terrain
        // chunk, so this notification fires before the chunk's and long before the manager's:
        // it is the FIRST place the race can happen, and therefore where the guard belongs.
        //
        // Gated on the owner's claim, so this costs nothing on the common path. A chunk being
        // streamed out normally holds no claim (claims go to chunks near the player), so
        // eviction never blocks; only a chunk torn down mid-mesh waits, and only for that mesh.
        if (VividTerrainChunk *owner = Object::cast_to<VividTerrainChunk>(get_parent())) {
            if (owner->worker_task_count.load() > 0 && terrain_manager) {
                abort_generation.store(true);
                terrain_manager->jobs.wait_for_workers();
            }
        }
        // EDIT-PERSIST: before cleanup_voxel_data() clears the store. This node exits the tree
        // BEFORE its parent chunk (Godot notifies children first), so the owner cannot do it.
        persist_edits();
        cleanup_voxel_data();
    }
}

// ========================================================================
// PROFESSIONAL NOTE: cleanup_voxel_data — очистка ресурсов вокселей
// Protected by mutex with correct ordering.
// ========================================================================

void VividSparseVoxelChunk::cleanup_voxel_data() {
    abort_generation = true;
    is_generating.store(false);

    edits.clear();
    base_cache = BaseDensityCache(); // releases the memory (pooled nodes are reused)
    // A cleared store is not "unsaved": it must never be persisted over the chunk's real file.
    // (Persisting is the owner's job and happens BEFORE this, in VividTerrainChunk.)
    persisted_edit_revision = edits.revision();

    // Chunks come from a pool, so a recycled node must not carry the previous life's collider
    // handles. The nodes themselves are owned by the scene tree; only the cached pointers are
    // dropped here.
    _free_collision();
    dirty_bricks.clear();

    height_data_cache.clear();
    
    // PROFESSIONAL NOTE: set_mesh on main thread only
    if (mesh_instance && mesh_instance->is_inside_tree()) {
        mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
    }
}

// ===== SETUP =====

void VividSparseVoxelChunk::set_chunk_coords(const Vector2i &p_coords) {
    chunk_coords = p_coords;
    // P0-round3: world_offset.y is set later from height_data_cache min height
    // in generate_voxel_mesh_at_lod / generate_voxel_mesh_data.
    // Initial value of 0.0 is safe — it gets overridden before density evaluation.
    world_offset = Vector3(
        (float)chunk_coords.x * chunk_size,
        0.0f,
        (float)chunk_coords.y * chunk_size
    );
}

void VividSparseVoxelChunk::set_chunk_size(int p_size) {
    chunk_size = p_size;
    full_res = chunk_size + 1;
}

void VividSparseVoxelChunk::set_biome_data(const Ref<VividBiomeData> &p_data) {
    biome_data = p_data;
}

void VividSparseVoxelChunk::set_lod_level(int p_level) {
    lod_level = p_level;
}

// ===== HEIGHTMAP COMPATIBILITY =====

void VividSparseVoxelChunk::set_heightmap_data(const PackedFloat32Array &p_data) {
    height_data_cache = p_data;
}

// ===== VOXEL DATA ACCESS =====








// ===== MODIFICATION SYSTEM =====



// ===== DEFORMATION =====
// Both brushes are hard CSG subtracts (see vivid_voxel_edits.h). They only write the sparse
// override; turning the dirtied AABB into a remesh is the manager's job, because only it owns
// the claim-gate that decides when a chunk may be handed to a worker.

float VividSparseVoxelChunk::_brick_world_size() const {
    const float scale_xz = (float)chunk_size / (float)(full_res - 1);
    return (float)VIVID_BRICK_CELLS * scale_xz;
}

float VividSparseVoxelChunk::max_grid_halo_world(int p_chunk_size) {
    if (p_chunk_size < 1) return 0.0f;
    // Same relationship configure_chunk() uses, written out rather than assumed so this still
    // holds if the sample resolution ever stops tracking the chunk size.
    const int full_res = p_chunk_size + 1;
    const float scale_xz = (float)p_chunk_size / (float)(full_res - 1);
    // halo == 2 * step on each side; step == 1 << lod; the coarsest lod is INITIAL_VOXEL_LOD.
    return 2.0f * (float)(1 << INITIAL_VOXEL_LOD) * scale_xz;
}

// A brush writes a world-voxel AABB; collision is bucketed in (chunk-local X/Z, world Y).
// Convert once, here, so the two never drift apart.
void VividSparseVoxelChunk::_mark_dirty_bricks(const VividEditBounds &p_bounds) {
    if (!p_bounds.valid) return;
    const float bw = _brick_world_size();
    if (bw <= 0.0f) return;
    // Called right after the carve, on the main thread (the only writer), so this is the
    // revision that carve produced.
    const uint32_t revision = edits.revision();

    const int64_t lo_x = (int64_t)std::floor((p_bounds.min_voxel.x - world_offset.x) / bw);
    const int64_t hi_x = (int64_t)std::floor((p_bounds.max_voxel.x - world_offset.x) / bw);
    const int64_t lo_y = (int64_t)std::floor((float)p_bounds.min_voxel.y / bw);
    const int64_t hi_y = (int64_t)std::floor((float)p_bounds.max_voxel.y / bw);
    const int64_t lo_z = (int64_t)std::floor((p_bounds.min_voxel.z - world_offset.z) / bw);
    const int64_t hi_z = (int64_t)std::floor((p_bounds.max_voxel.z - world_offset.z) / bw);

    // One brick of margin on every side. A triangle is owned by the brick containing its
    // CENTROID, so a vertex moved by the brush can shift a triangle across a brick border and
    // change a neighbour's bucket without the brush ever writing a sample there.
    for (int64_t bz = lo_z - 1; bz <= hi_z + 1; bz++) {
        for (int64_t by = lo_y - 1; by <= hi_y + 1; by++) {
            for (int64_t bx = lo_x - 1; bx <= hi_x + 1; bx++) {
                dirty_bricks[brick_key(bx, by, bz)] = revision;
            }
        }
    }
}

void VividSparseVoxelChunk::_retire_dirty_bricks(uint32_t p_revision) {
    for (auto it = dirty_bricks.begin(); it != dirty_bricks.end();) {
        // Wrap-safe "entry <= mesh": the counter is uint32 and only ever moves forward.
        if ((int32_t)(it->second - p_revision) <= 0) {
            it = dirty_bricks.erase(it);
        } else {
            ++it;
        }
    }
}

void VividSparseVoxelChunk::persist_edits() {
    if (!terrain_manager || !has_unsaved_edits()) return;
    const uint32_t revision = edits.revision();
    if (terrain_manager->persistence.save_voxel_edits(terrain_manager->seed, chunk_coords,
                                                      edits.serialize())) {
        persisted_edit_revision = revision;
    }
}

void VividSparseVoxelChunk::restore_edits() {
    if (!terrain_manager) return;
    std::vector<uint8_t> raw;
    if (!terrain_manager->persistence.load_voxel_edits(terrain_manager->seed, chunk_coords, raw)) return;
    if (edits.deserialize(raw.data(), raw.size())) {
        persisted_edit_revision = edits.revision();
        terrain_manager->observe_edit_time(edits.latest_time()); // EDIT-TIME monotonic guard
        VIVID_LOG("[EDIT-PERSIST] restored chunk ", chunk_coords, " edits=", edits.edit_count());
        // Crumbs left hanging by an older session come down too.
        const Vector2i corner = chunk_coords * chunk_size;
        terrain_manager->debris.request_check(corner, corner + Vector2i(chunk_size - 1, chunk_size - 1));
    } else {
        VIVID_ERR("[EDIT-PERSIST] chunk ", chunk_coords, ": saved edit file is not a valid edit store; ignored");
    }
}

uint32_t VividSparseVoxelChunk::applied_edit_revision() const {
    return voxel_render_mode == (int)FULL_VOXEL ? collider_edit_revision : mesh_edit_revision;
}

void VividSparseVoxelChunk::reload_edits() {
    edits.clear();
    persisted_edit_revision = edits.revision();
    restore_edits();
}

VividEditBounds VividSparseVoxelChunk::_sampled_region() const {
    VividEditBounds r;
    const int h = (int)std::ceil(max_grid_halo_world(chunk_size));
    r.min_voxel.x = (int)std::floor(world_offset.x) - h;
    r.max_voxel.x = (int)std::ceil(world_offset.x + (float)chunk_size) + h;
    r.min_voxel.z = (int)std::floor(world_offset.z) - h;
    r.max_voxel.z = (int)std::ceil(world_offset.z + (float)chunk_size) + h;
    // Y is deliberately unbounded, to the limit of the key packing. The slab's vertical extent
    // is recomputed from the floor on EVERY remesh, so clipping Y to the current grid would
    // throw away exactly the deep edits the chunk needs the moment the shaft goes lower.
    r.min_voxel.y = -((1 << 20) - 1);
    r.max_voxel.y = (1 << 20) - 1;
    r.valid = true;
    return r;
}

VividEditBounds VividSparseVoxelChunk::carve_sphere(const Vector3 &p_center, float p_radius, double p_time) {
    const VividEditBounds b = edits.carve_sphere(p_center, p_radius, _sampled_region(), p_time);
    _mark_dirty_bricks(b);
    return b;
}

VividEditBounds VividSparseVoxelChunk::carve_box(const Vector3 &p_center, const Vector3 &p_half_extents,
                                                const Basis &p_basis, double p_time) {
    const VividEditBounds b = edits.carve_box(p_center, p_half_extents, p_basis, _sampled_region(), p_time);
    _mark_dirty_bricks(b);
    return b;
}

VividEditBounds VividSparseVoxelChunk::carve_cone(const Vector3 &p_apex, float p_slope, float p_height, double p_time) {
    const VividEditBounds b = edits.carve_cone(p_apex, p_slope, p_height, _sampled_region(), p_time);
    _mark_dirty_bricks(b);
    return b;
}

void VividSparseVoxelChunk::add_layers(const std::vector<VividVoxelEdits::Layer> &p_layers, double p_time) {
    _mark_dirty_bricks(edits.add_layers(p_layers, p_time, _sampled_region()));
}

void VividSparseVoxelChunk::remove_runs(const std::vector<VividVoxelEdits::Run> &p_runs) {
    _mark_dirty_bricks(edits.remove_runs(p_runs, _sampled_region()));
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15 FINAL FIX): Vertex welding
// Merges duplicate vertices (position tolerance 0.001) and averages normals.
// This eliminates visible seams/gaps between voxel chunks and reduces vertex count.
// ========================================================================

// BULK REWRITE (2026-09-08): operates on raw pointers and std::vector. The previous version
// read and wrote Packed*Array element by element (append / set / operator[]), and every one of
// those is a GDExtension boundary ptrcall into the engine — not a memory access. Welding a
// 60k-vertex chunk cost ~300k boundary calls before the caller had even copied the result out.
// The algorithm is unchanged: quantize position to 1e-3, share the vertex, sum the normals.
static void weld_vertices(
    const Vector3 *in_verts,
    const Vector3 *in_norms,
    const Vector2 *in_uvs,
    int in_count,
    const int32_t *in_indices,
    int in_index_count,
    std::vector<Vector3> &out_verts,
    std::vector<Vector3> &out_norms,
    std::vector<Vector2> &out_uvs,
    std::vector<int32_t> &out_indices
) {
    // Key: quantized position (3 ints packed). Value: index in out_verts.
    std::unordered_map<uint64_t, int32_t> vertex_map;
    vertex_map.reserve((size_t)in_count);
    out_verts.clear();
    out_norms.clear();
    out_uvs.clear();
    out_indices.clear();
    out_verts.reserve((size_t)in_count);
    out_norms.reserve((size_t)in_count);
    out_uvs.reserve((size_t)in_count);
    out_indices.reserve((size_t)in_index_count);

    std::vector<int32_t> remap((size_t)in_count, -1);

    for (int i = 0; i < in_count; i++) {
        const Vector3 &v = in_verts[i];
        // Quantize to ~0.001 precision for welding
        int ix = (int)std::lround(v.x * 1000.0f);
        int iy = (int)std::lround(v.y * 1000.0f);
        int iz = (int)std::lround(v.z * 1000.0f);

        // Pack into 64-bit key
        uint64_t key = ((uint64_t)(ix + 500000) << 40) |
                       ((uint64_t)(iy + 500000) << 20) |
                       (uint64_t)(iz + 500000);

        auto it = vertex_map.find(key);
        if (it != vertex_map.end()) {
            // Duplicate vertex — accumulate normal, keep existing position
            out_norms[it->second] += in_norms[i];
            remap[i] = it->second;
        } else {
            // New unique vertex
            int32_t new_idx = (int32_t)out_verts.size();
            vertex_map.emplace(key, new_idx);
            out_verts.push_back(v);
            out_norms.push_back(in_norms[i]);
            out_uvs.push_back(in_uvs[i]);
            remap[i] = new_idx;
        }
    }

    // Normalize accumulated normals
    for (Vector3 &n : out_norms) {
        n = n.normalized();
    }

    // Remap indices
    for (int i = 0; i < in_index_count; i++) {
        int32_t old_idx = in_indices[i];
        if (old_idx >= 0 && old_idx < (int32_t)remap.size()) {
            out_indices.push_back(remap[old_idx]);
        }
    }
}

// Copies POD mesh buffers into the Packed arrays the node layer expects, crossing the
// extension boundary once per array instead of once per element.
static void publish_mesh(
    const std::vector<Vector3> &verts,
    const std::vector<Vector3> &norms,
    const std::vector<Vector2> &uvs,
    const std::vector<int32_t> &indices,
    PackedVector3Array &out_vertices,
    PackedVector3Array &out_normals,
    PackedVector2Array &out_uvs,
    PackedInt32Array &out_indices
) {
    const int vcount = (int)verts.size();
    const int icount = (int)indices.size();
    out_vertices.resize(vcount);
    std::memcpy(out_vertices.ptrw(), verts.data(), sizeof(Vector3) * vcount);
    out_normals.resize(vcount);
    std::memcpy(out_normals.ptrw(), norms.data(), sizeof(Vector3) * vcount);
    out_uvs.resize(vcount);
    std::memcpy(out_uvs.ptrw(), uvs.data(), sizeof(Vector2) * vcount);
    out_indices.resize(icount);
    std::memcpy(out_indices.ptrw(), indices.data(), sizeof(int32_t) * icount);
}

// ========================================================================
// PROFESSIONAL NOTE (P1.3): generate_voxel_mesh_data — CPU-ONLY MESH GENERATION
// Called from WORKER THREAD (VividTerrainManager::_voxelize_chunk_task).
// STRICTLY NO Godot API calls here:
//   - NO UtilityFunctions::print
//   - NO Time::get_singleton
//   - NO mesh_instance / call_deferred / SurfaceTool / RenderingServer
// Only math + POD data. Produces raw mesh arrays; main thread finalizes
// via VividSparseVoxelChunk::finalize_voxel_mesh().
// ========================================================================

void VividSparseVoxelChunk::generate_voxel_mesh_data(
    int target_lod,
    int render_mode,
    int mesh_algorithm,
    float sharpness,
    PackedVector3Array &out_vertices,
    PackedVector3Array &out_normals,
    PackedColorArray &out_colors,
    PackedVector2Array &out_cut,
    PackedInt32Array &out_indices,
    bool &out_has_mesh,
    uint32_t &out_edit_revision
) {
    out_has_mesh = false;
    // EDIT-REV: read before anything below samples the edit store (floor or overrides). A brush
    // landing mid-mesh then makes this stamp older than the store, never newer.
    out_edit_revision = edits.revision();
    out_vertices.clear();
    out_normals.clear();
    out_colors.clear();
    out_cut.clear();
    out_indices.clear();

    if (!biome_data.is_valid() || height_data_cache.size() != full_res * full_res) {
        return;
    }
    if (abort_generation.load()) return;

    // HEIGHTMAP_ONLY cannot be built here — it uses SurfaceTool (Godot API).
    // Main thread keeps the heightmap mesh for this render mode.
    if (render_mode == (int)HEIGHTMAP_ONLY) {
        return;
    }

    // Clamp LOD
    if (target_lod < MAX_VOXEL_LOD) target_lod = MAX_VOXEL_LOD;
    if (target_lod > INITIAL_VOXEL_LOD) target_lod = INITIAL_VOXEL_LOD;

    current_voxel_lod = target_lod;
    is_low_lod_mesh = (target_lod > MAX_VOXEL_LOD);

    int step = 1 << target_lod;

    // FULL_VOXEL mode forces step=1 for maximum quality
    if (render_mode == (int)FULL_VOXEL) {
        step = 1;
        current_voxel_lod = MAX_VOXEL_LOD;
        is_low_lod_mesh = false;
    }

    // Grid geometry now belongs to VividVoxelSampler: origin floored to an integer world-Y
    // plane, height sized to this chunk's relief. It used to be three separate scans over the
    // heightmap inline here (average, then min, then max) plus the Y-placement maths, wedged
    // between LOD flags and mesh assembly.
    const int surface_depth = 8;
    float origin_y = 0.0f;
    int grid_h = 0;
    // The deepest carve is what keeps the underground unbounded: without it the grid stops a
    // fixed 8 planes under the terrain and a mined shaft eventually exits the bottom of the
    // sampled world, taking the mesh and the collider with it.
    VividVoxelSampler::compute_grid_bounds(height_data_cache, surface_depth,
                                           edits.required_floor_y(), edits.required_ceiling_y(), origin_y, grid_h);
    world_offset.y = origin_y;
    if (grid_h < full_res) grid_h = full_res;

    // surface_y selects the depth-aware split inside the sampler; the field's own average is a
    // good enough proxy and costs one pass we already have to make.
    float avg_surface_y = 0.0f;
    {
        const float *h = height_data_cache.ptr();
        const int n = height_data_cache.size();
        double sum = 0.0;
        for (int i = 0; i < n; i++) sum += h[i];
        avg_surface_y = n > 0 ? (float)(sum / n) : 0.0f;
    }

    // ===== SURFACE NETS (feature flag) =====
    // Output is already indexed with one vertex per crossed cell and gradient normals, so it
    // needs neither the smooth-normal accumulation nor the weld pass below — those exist only
    // to repair Marching Cubes' unindexed triangle soup.
    //
    // Surface Nets needs its own density grid: `step` extra samples on the minimum X and Z
    // sides. A dual mesh only spans [first cell centre, last cell centre], so without that
    // halo every chunk loses a `step`-wide strip on two of its borders and neighbours do not
    // meet (see the CHUNK SEAMS note in vivid_surface_nets_mesher.h). The halo heights come
    // straight from calculate_height() — the same analytic function that produced the
    // neighbour's cached heightmap at those world positions, so the two sides agree exactly.
    if (mesh_algorithm == (int)MESH_ALGO_SURFACE_NETS) {
        // Halo is TWO cells per side, not one.
        //
        // MICRO-GAP FIX (2026-09-08): one cell is enough to make the border QUAD exist, but not
        // enough to make its VERTICES agree. The quad at the first owned cell references cell
        // cx-1, and with halo == step that is the outermost halo cell — whose density gradient
        // grid_gradient() clamps to a one-sided difference because it sits on the grid edge.
        // The neighbour owns that same world cell in its interior and differences it centrally.
        // Identical density, different Hermite data, therefore a different QEF solution: the two
        // chunks placed the shared border vertex up to ~0.01 world units apart (0.022 at step 2)
        // and the surface tore open. Measured over a chunk pair: 39 of 43 shared border vertices
        // diverged at halo == step; at halo == 2 * step, zero, bit-exact.
        //
        // The second cell layer is never meshed — the ownership bound excludes it. It exists so
        // that the first REFERENCED cell has a full centred gradient window on both sides.
        // Scales with step, so it holds at any chunk_size and any LOD.
        const int halo = 2 * step;
        // BASE-CACHE: same placement + same heights + same biome → copy, don't re-sample.
        uint64_t height_hash = 1469598103934665603ull; // FNV-1a over the height bytes
        {
            const uint8_t *b = (const uint8_t *)height_data_cache.ptr();
            const size_t nb = (size_t)height_data_cache.size() * sizeof(float);
            for (size_t i = 0; i < nb; i++) height_hash = (height_hash ^ b[i]) * 1099511628211ull;
        }
        BaseDensityCache &bc = base_cache;
        const bool cache_hit = !bc.density.empty() && bc.step == step && bc.halo == halo &&
                               bc.size_y == grid_h && bc.height_hash == height_hash &&
                               bc.biome == (const void *)biome_data.ptr() &&
                               bc.world_origin.y == world_offset.y;
        VividVoxelGrid grid;
        if (cache_hit) {
            grid.size_xz = bc.size_xz;
            grid.size_y = bc.size_y;
            grid.halo = bc.halo;
            grid.world_origin = bc.world_origin;
            grid.scale_xz = bc.scale_xz;
            grid.density.resize((int64_t)bc.density.size());
            std::memcpy(grid.density.ptrw(), bc.density.data(), bc.density.size() * sizeof(float));
        } else {
            grid = VividVoxelSampler::sample_chunk(
                biome_data.ptr(), height_data_cache, full_res, chunk_size,
                world_offset, step, avg_surface_y, surface_depth, grid_h, halo);
            if (!grid.is_valid()) return;
            bc.density.resize((size_t)grid.density.size());
            std::memcpy(bc.density.data(), grid.density.ptr(), bc.density.size() * sizeof(float));
            bc.size_xz = grid.size_xz;
            bc.size_y = grid.size_y;
            bc.halo = halo;
            bc.step = step;
            bc.world_origin = grid.world_origin;
            bc.scale_xz = grid.scale_xz;
            bc.height_hash = height_hash;
            bc.biome = (const void *)biome_data.ptr();
        }

        // Player deformations, applied as a hard CSG subtract over the analytic field.
        //
        // This replaces a loop that walked voxel_data and slammed matching samples to a flat
        // -1.0. Two problems with that: the value was binary, so a crater could only ever be
        // stair-stepped and QEF had no gradient to snap a crease to; and it wrote through
        // PackedFloat32Array::set(), a GDExtension boundary ptrcall per sample.
        // VividVoxelEdits stores the brush's own signed distance and writes through ptrw().
        edits.apply_to_grid(grid.density.ptrw(), grid.size_xz, grid.size_y,
                            grid.world_origin, grid.scale_xz);

        const int ext_chunk_size = (int)std::lround(grid.scale_xz * (double)(grid.size_xz - 1));
        VividSurfaceNetsMesher::MeshData sn = VividSurfaceNetsMesher::generate_mesh(
            grid.density.ptr(), grid.size_xz, ext_chunk_size, step,
            world_offset.y, grid.size_y, sharpness, halo, halo);
        if (sn.vertices.size() == 0) return;
        // LOD-SKIRT: crack cover toward neighbours of a different step. FULL_VOXEL chunks
        // (step 1, collider, next to the player) never border a coarser chunk — the LOD band
        // starts outside them — so they stay skirt-free.
        if (render_mode != (int)FULL_VOXEL) {
            VividSurfaceNetsMesher::add_border_skirts(sn, chunk_size, step, 2.0f * (float)step + 1.0f);
        }

        out_vertices = sn.vertices;
        out_normals = sn.normals;
        out_colors = biome_data->cover_colors(out_vertices, world_offset.x, world_offset.z);
        out_cut = edits.cut_marks(out_vertices, world_offset.x, world_offset.z);
        out_indices = sn.indices;
        out_has_mesh = true;
        return;
    }

    // Seam Fix: Use edge-synced height_data_cache for density generation.
    // This is CPU-only (no Godot API) — safe for worker thread.
    PackedFloat32Array density_grid = VividVoxelSampler::build_density_grid(
        biome_data.ptr(), height_data_cache, full_res, chunk_size,
        world_offset, step, avg_surface_y, surface_depth, grid_h);

    if (density_grid.size() == 0) return;

    // Player deformations (Marching-Cubes path). Same hard CSG subtract as the Surface Nets
    // branch above; the MC grid simply has no halo, so its origin is the chunk origin.
    edits.apply_to_grid(density_grid.ptrw(), full_res, grid_h,
                        world_offset, (float)chunk_size / (float)(full_res - 1));

    // Seam Fix: FULL_VOXEL uses same MC path as DEPTH_AWARE for surface continuity.
    // ===== STANDARD MARCHING CUBES (all voxel modes) =====
    VividMarchingCubesMesher::MeshData mesh_data = VividMarchingCubesMesher::generate_mesh(
        density_grid.ptr(),
        full_res,
        chunk_size,
        step,
        world_offset,
        1,
        grid_h
    );

    const int mc_vcount = mesh_data.vertices.size();
    if (mc_vcount == 0) return;

    // NORMAL FIX (2026-08-12): always compute real per-vertex smooth normals (for every LOD),
    // never the flat (0,1,0) placeholder — that left DEPTH_AWARE walls/slopes mis-lit.
    // The Marching-Cubes winding here (density: solid > 0, air < 0) makes the raw cross-product
    // point INTO the solid (downward on a top surface), which is why FULL_VOXEL rendered dark.
    // We NEGATE it to get the outward surface normal. Only the expensive vertex WELDING stays
    // gated on LOD 0.
    //
    // BULK PASS (2026-09-08): raw pointers + std::vector. Reading and writing the Packed
    // arrays per element here was ~15 GDExtension boundary ptrcalls per triangle.
    const Vector3 *mc_verts = mesh_data.vertices.ptr();
    const Vector2 *mc_uvs = mesh_data.uvs.ptr();
    const int32_t *mc_indices = mesh_data.indices.ptr();
    const int mc_icount = mesh_data.indices.size();

    std::vector<Vector3> smooth_normals((size_t)mc_vcount, Vector3(0, 0, 0));
    for (int i = 0; i + 2 < mc_icount; i += 3) {
        const int32_t i0 = mc_indices[i], i1 = mc_indices[i + 1], i2 = mc_indices[i + 2];
        const Vector3 face_normal = (mc_verts[i1] - mc_verts[i0]).cross(mc_verts[i2] - mc_verts[i0]);
        smooth_normals[i0] += face_normal;
        smooth_normals[i1] += face_normal;
        smooth_normals[i2] += face_normal;
    }
    for (Vector3 &n : smooth_normals) {
        n = (-n).normalized(); // negate → outward (up)
    }

    if (target_lod > MAX_VOXEL_LOD) {
        // ===== FAST PATH: Low LOD — correct normals, skip welding for speed =====
        out_vertices = mesh_data.vertices;
        out_indices = mesh_data.indices;
        out_normals.resize(mc_vcount);
        std::memcpy(out_normals.ptrw(), smooth_normals.data(), sizeof(Vector3) * mc_vcount);
        out_has_mesh = true;
    } else {
        // ===== FULL PATH: LOD 0 — smooth normals + welding =====
        std::vector<Vector3> w_verts, w_norms;
        std::vector<Vector2> w_uvs;
        PackedVector2Array welded_uvs; // weld key only, never rendered
        std::vector<int32_t> w_indices;
        weld_vertices(
            mc_verts, smooth_normals.data(), mc_uvs, mc_vcount,
            mc_indices, mc_icount,
            w_verts, w_norms, w_uvs, w_indices
        );
        publish_mesh(w_verts, w_norms, w_uvs, w_indices,
                     out_vertices, out_normals, welded_uvs, out_indices);
        out_has_mesh = true;
    }
    out_colors = biome_data->cover_colors(out_vertices, world_offset.x, world_offset.z);
    out_cut = edits.cut_marks(out_vertices, world_offset.x, world_offset.z);
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15 FIX): finalize_voxel_mesh
// Creates ArrayMesh, applies material. NO SceneTree queries here — this
// may be called from a background thread via _voxelize_chunk_task.
// Collision is queued in VividCollisionManager (COL-QUEUE), see queue_voxel_collider.
// ========================================================================

void VividSparseVoxelChunk::finalize_voxel_mesh(const PackedVector3Array &vertices,
                                                 const PackedVector3Array &normals,
                                                 const PackedColorArray &colors,
                                                 const PackedVector2Array &cut,
                                                 const PackedInt32Array &indices,
                                                 uint32_t p_edit_revision) {
    mesh_edit_revision = p_edit_revision;
    if (vertices.size() == 0 || !mesh_instance) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        // No voxel surface → the parent heightmap mesh is the visible surface. (It is re-carved
        // with the edits by the result handler, EDIT-HM — not here: this layer is added to the
        // tree deferred and a fast worker can land before it has a parent.)
        if (VividTerrainChunk *pc = Object::cast_to<VividTerrainChunk>(get_parent())) {
            pc->call_deferred("set_hide_heightmap_mesh", false);
        }
        return;
    }

    // Build ArrayMesh
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = vertices;
    arrays[Mesh::ARRAY_NORMAL] = normals;
    arrays[Mesh::ARRAY_COLOR] = colors;
    if (cut.size() == vertices.size()) arrays[Mesh::ARRAY_TEX_UV] = cut;
    arrays[Mesh::ARRAY_INDEX] = indices;
    
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
    
    // PROFESSIONAL NOTE: set_mesh on main thread only via call_deferred
    if (mesh_instance->is_inside_tree()) {
        mesh_instance->call_deferred("set_mesh", mesh);
    }

    // SURFACE AUTHORITY (z-fighting fix, 2026-08-11): when this sparse layer renders its own
    // surface (FULL_VOXEL or DEPTH_AWARE), hide the parent heightmap mesh so the two surfaces
    // don't overlap and z-fight. HEIGHTMAP_ONLY keeps the parent heightmap mesh visible.
    // Deferred so it lands in the same idle frame AFTER set_mesh (no 1-frame gap where the
    // heightmap is hidden but the voxel mesh isn't applied yet).
    if (VividTerrainChunk *pc = Object::cast_to<VividTerrainChunk>(get_parent())) {
        bool voxel_has_surface = (voxel_render_mode != (int)HEIGHTMAP_ONLY);
        pc->call_deferred("set_hide_heightmap_mesh", voxel_has_surface);
    }

    // COL-QUEUE: FULL_VOXEL meshes queue their collider in the collision manager, which builds
    // it within the frame budget (latest mesh per chunk wins). Other modes carry no voxel
    // collider: cancel anything pending and drop the current one.
    if (voxel_render_mode == (int)FULL_VOXEL && terrain_manager) {
        terrain_manager->collision_mgr.queue_voxel_collider(this, vertices, indices, p_edit_revision);
    } else {
        if (terrain_manager) terrain_manager->collision_mgr.cancel_voxel_collider(this);
        call_deferred("_cleanup_voxel_collision");
    }
}

// ========================================================================
// FULL_VOXEL COLLIDER — plan / commit (COL-QUEUE + COL-SERVER, 2026-12-20)
//
// VividCollisionManager drives this in three steps so the expensive part can be spread over
// frames:
//   1. plan_collider    — bucket the mesh triangles into bricks and decide which bricks to
//                         (re)build and which to drop. Microseconds.
//   2. (manager)        — build one shape per planned brick and let Jolt build its mesh tree
//                         on a throwaway body, a few per frame within the budget. This is
//                         ~1.2 us/triangle — the whole cost of a collider (measured 2026-12-20:
//                         shape_set_data 0.2 ms, the tree build at space insertion 3-9 ms).
//   3. commit_collider  — swap the prebuilt shapes into this chunk's body. Jolt only rebuilds
//                         the compound (~0.05 ms). Until then the old collider stays live.
//
// FULL plan: no body yet, or a streaming remesh (LOD / render mode) where nothing is known to
// be unchanged — every brick rebuilt, bricks no longer present dropped.
// INCREMENTAL plan: a deformation — only dirty bricks; a dirty brick the brush emptied is
// dropped (the hole is real). Dirty bricks dirtied AFTER this mesh was snapshotted are rebuilt
// too (harmless: their geometry here is merely unchanged) and survive _retire_dirty_bricks for
// the mesh that does contain the cut.
// Takes CPU arrays, never ArrayMesh::get_faces() (RenderingServer read-back, ~4x slower).
// ========================================================================

bool VividSparseVoxelChunk::plan_collider(const PackedVector3Array &p_vertices,
                                          const PackedInt32Array &p_indices,
                                          uint32_t p_edit_revision, ColliderPlan &r_plan) {
    r_plan = ColliderPlan();
    r_plan.revision = p_edit_revision;
    if (p_indices.size() < 3 || !is_inside_tree() || voxel_render_mode != (int)FULL_VOXEL) return false;

    // Nothing changed since the collider was built: same revision, no dirty bricks. Results
    // are applied in dispatch order (one claim per chunk), so the revision never goes backwards.
    if (collision_body.is_valid() && dirty_bricks.empty() && p_edit_revision == collider_edit_revision) {
        VIVID_LOG_HOT("[BRICK-COL] chunk ", chunk_coords, " SKIP (unchanged, rev ", (int64_t)p_edit_revision, ")");
        return false;
    }

    const float brick_world = _brick_world_size();
    if (brick_world <= 0.0f) return false;

    const Vector3 *verts = p_vertices.ptr();
    const int32_t *idx = p_indices.ptr();
    const int vert_count = p_vertices.size();
    const int face_count = p_indices.size() / 3;
    r_plan.face_count = face_count;

    // Centroid decides the owner: every triangle lands in exactly one brick, so the union of
    // the buckets is the original soup. Mesh X/Z are chunk-local, Y is world — the same frame
    // _mark_dirty_bricks converts into.
    std::unordered_map<int64_t, std::vector<Vector3>> buckets;
    for (int t = 0; t < face_count; t++) {
        const int32_t i0 = idx[t * 3 + 0], i1 = idx[t * 3 + 1], i2 = idx[t * 3 + 2];
        if ((uint32_t)i0 >= (uint32_t)vert_count || (uint32_t)i1 >= (uint32_t)vert_count ||
            (uint32_t)i2 >= (uint32_t)vert_count) {
            continue; // malformed index; never expected from our meshers
        }
        const Vector3 &a = verts[i0], &b = verts[i1], &c = verts[i2];
        const Vector3 mid = (a + b + c) / 3.0f;
        std::vector<Vector3> &dst = buckets[brick_key((int64_t)std::floor(mid.x / brick_world),
                                                      (int64_t)std::floor(mid.y / brick_world),
                                                      (int64_t)std::floor(mid.z / brick_world))];
        dst.push_back(a); dst.push_back(b); dst.push_back(c);
    }

    r_plan.full = !collision_body.is_valid() || dirty_bricks.empty();
    if (r_plan.full) {
        for (const auto &kv : brick_shapes) {
            if (buckets.find(kv.first) == buckets.end()) r_plan.removals.push_back(kv.first);
        }
        for (auto &kv : buckets) {
            if (!kv.second.empty()) r_plan.bricks.emplace_back(kv.first, std::move(kv.second));
        }
    } else {
        for (const auto &dirty : dirty_bricks) {
            auto bucket = buckets.find(dirty.first);
            if (bucket == buckets.end() || bucket->second.empty()) {
                r_plan.removals.push_back(dirty.first);
            } else {
                r_plan.bricks.emplace_back(dirty.first, std::move(bucket->second));
            }
        }
    }
    return true;
}

bool VividSparseVoxelChunk::commit_collider(ColliderPlan &p_plan) {
    if (!is_inside_tree() || voxel_render_mode != (int)FULL_VOXEL) return false;
    // An incremental plan only patches an existing body; if that body is gone the plan is void.
    if (!p_plan.full && !collision_body.is_valid()) return false;
    if (p_plan.built.size() != p_plan.bricks.size()) return false;

    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    _ensure_collision_body();
    for (int64_t key : p_plan.removals) _remove_brick_shape(key);
    for (size_t i = 0; i < p_plan.bricks.size(); i++) {
        const int64_t key = p_plan.bricks[i].first;
        const RID shape = p_plan.built[i];
        auto it = brick_shapes.find(key);
        if (it != brick_shapes.end()) {
            for (size_t s = 0; s < shape_keys.size(); s++) {
                if (shape_keys[s] == key) { ps->body_set_shape(collision_body, (int)s, shape); break; }
            }
            ps->free_rid(it->second);
            it->second = shape;
        } else {
            ps->body_add_shape(collision_body, shape);
            brick_shapes[key] = shape;
            shape_keys.push_back(key);
        }
    }
    p_plan.built.clear(); // ownership moved to this chunk
    if (terrain_manager) {
        terrain_manager->report_collision_rebuild(chunk_coords, p_plan.build_usec, p_plan.face_count);
    }

    _retire_dirty_bricks(p_plan.revision);
    collider_edit_revision = p_plan.revision;
    VIVID_LOG_HOT("[BRICK-COL] chunk ", chunk_coords, p_plan.full ? " FULL " : " INCREMENTAL ",
                  (int)p_plan.bricks.size(), " brick(s), -", (int)p_plan.removals.size(), ", ",
                  p_plan.face_count, " faces");

    // P0-round2: heightmap collision may now be retired for this chunk.
    if (VividTerrainChunk *parent_chunk = Object::cast_to<VividTerrainChunk>(get_parent())) {
        parent_chunk->set_voxel_collision_active(true);
    }
    return true;
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): _cleanup_voxel_collision
// Runs on MAIN THREAD ONLY (via call_deferred from finalize_voxel_mesh).
// Removes all StaticBody3D collision children for non-LOD-0 chunks.
// ========================================================================

void VividSparseVoxelChunk::_cleanup_voxel_collision() {
    if (!is_inside_tree()) return;

    _free_collision();
    dirty_bricks.clear();

    // P0-round2: Notify parent chunk that voxel collision is no longer active.
    // (Heightmap MESH visibility is handled centrally in finalize_voxel_mesh().)
    VividTerrainChunk *parent_chunk = Object::cast_to<VividTerrainChunk>(get_parent());
    if (parent_chunk) {
        parent_chunk->set_voxel_collision_active(false);
    }
}

// ===== COL-SERVER helpers (main thread) =====

void VividSparseVoxelChunk::_ensure_collision_body() {
    if (collision_body.is_valid()) return;
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    collision_body = ps->body_create();
    ps->body_set_mode(collision_body, PhysicsServer3D::BODY_MODE_STATIC);
    ps->body_set_collision_layer(collision_body, vivid_layers::TERRAIN);
    ps->body_set_collision_mask(collision_body, vivid_layers::PLAYER);
    // Ray hits report this node as "collider" (the old StaticBody3D child was a node too).
    ps->body_attach_object_instance_id(collision_body, get_instance_id());
    // Mesh X/Z are chunk-local and Y is world: the body sits exactly where this node is.
    ps->body_set_state(collision_body, PhysicsServer3D::BODY_STATE_TRANSFORM, get_global_transform());
    if (Ref<World3D> world = get_world_3d(); world.is_valid()) {
        ps->body_set_space(collision_body, world->get_space());
    }
}

void VividSparseVoxelChunk::_remove_brick_shape(int64_t p_key) {
    auto it = brick_shapes.find(p_key);
    if (it == brick_shapes.end()) return;
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    const int last = (int)shape_keys.size() - 1;
    int idx = -1;
    for (int i = 0; i <= last; i++) {
        if (shape_keys[i] == p_key) { idx = i; break; }
    }
    if (idx >= 0) {
        // Dense indices: move the last shape into the hole, then drop the last slot.
        if (idx != last) {
            ps->body_set_shape(collision_body, idx, brick_shapes[shape_keys[last]]);
            shape_keys[idx] = shape_keys[last];
        }
        ps->body_remove_shape(collision_body, last);
        shape_keys.pop_back();
    }
    ps->free_rid(it->second);
    brick_shapes.erase(it);
}

void VividSparseVoxelChunk::_free_collision() {
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    if (ps) {
        if (collision_body.is_valid()) ps->free_rid(collision_body); // detaches its shapes
        for (const auto &kv : brick_shapes) ps->free_rid(kv.second);
    }
    collision_body = RID();
    brick_shapes.clear();
    shape_keys.clear();
}

// ===== UTILITY =====

Vector3 VividSparseVoxelChunk::get_world_position(int local_x, int local_y, int local_z) const {
    return world_offset + Vector3(local_x, local_y, local_z);
}

void VividSparseVoxelChunk::set_material_override(const Ref<Material> p_material) {
    // Cache it so NOTIFICATION_ENTER_TREE can (re)apply after mesh_instance exists.
    material_override_cache = p_material;
    if (mesh_instance) {
        mesh_instance->set_material_override(p_material);
    }
}



void VividSparseVoxelChunk::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_chunk_coords", "coords"), &VividSparseVoxelChunk::set_chunk_coords);
    ClassDB::bind_method(D_METHOD("get_chunk_coords"), &VividSparseVoxelChunk::get_chunk_coords);
    
    ClassDB::bind_method(D_METHOD("set_chunk_size", "size"), &VividSparseVoxelChunk::set_chunk_size);
    ClassDB::bind_method(D_METHOD("get_chunk_size"), &VividSparseVoxelChunk::get_chunk_size);
    
    ClassDB::bind_method(D_METHOD("set_biome_data", "data"), &VividSparseVoxelChunk::set_biome_data);
    ClassDB::bind_method(D_METHOD("set_heightmap_data", "data"), &VividSparseVoxelChunk::set_heightmap_data);
    
    ClassDB::bind_method(D_METHOD("set_lod_level", "level"), &VividSparseVoxelChunk::set_lod_level);
    ClassDB::bind_method(D_METHOD("get_lod_level"), &VividSparseVoxelChunk::get_lod_level);
    
    
    // NOT BOUND: carve_sphere / carve_box. They return VividEditBounds, a plain struct Godot
    // cannot marshal — but more to the point, a brush must not be aimed at one chunk. A spell
    // lands in world space and typically straddles 2-4 chunks, and the resulting remesh has to
    // go through the claim-gate. The GDScript-facing entry point therefore belongs on
    // VividTerrainManager, which owns both the chunk map and the gate; these stay pure C++.
    //
    // get_voxel / set_voxel / get_voxel_count / print_voxel_stats went with the binary
    // voxel_data store they served: nothing in the project called them, and a material byte
    // cannot express a CSG cut.
    
    ClassDB::bind_method(D_METHOD("set_material_override", "material"), &VividSparseVoxelChunk::set_material_override);
    
    // PROFESSIONAL NOTE (pre-alpha-0.15): Deferred collision methods (main-thread only)
    ClassDB::bind_method(D_METHOD("_cleanup_voxel_collision"), &VividSparseVoxelChunk::_cleanup_voxel_collision);
}
