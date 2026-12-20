#include "vivid_sparse_voxel_chunk.h"
#include "vivid_terrain_manager.h"
#include "vivid_marching_cubes_mesher.h"
#include "vivid_surface_nets_mesher.h"
#include "vivid_voxel_sampler.h"
#include "vivid_voxel_edits.h"
#include "vivid_brick_grid.h"
#include "vivid_voxel_modification.h"
#include "../../data/resources/vivid_biome_data.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/surface_tool.hpp>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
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
                terrain_manager->wait_for_workers();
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
    // A cleared store is not "unsaved": it must never be persisted over the chunk's real file.
    // (Persisting is the owner's job and happens BEFORE this, in VividTerrainChunk.)
    persisted_edit_revision = edits.revision();

    // Chunks come from a pool, so a recycled node must not carry the previous life's collider
    // handles. The nodes themselves are owned by the scene tree; only the cached pointers are
    // dropped here.
    collision_body = nullptr;
    brick_shapes.clear();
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
        VIVID_LOG("[EDIT-PERSIST] restored chunk ", chunk_coords, " edits=", edits.edit_count());
    } else {
        VIVID_ERR("[EDIT-PERSIST] chunk ", chunk_coords, ": saved edit file is not a valid edit store; ignored");
    }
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

VividEditBounds VividSparseVoxelChunk::carve_sphere(const Vector3 &p_center, float p_radius) {
    const VividEditBounds b = edits.carve_sphere(p_center, p_radius, _sampled_region());
    _mark_dirty_bricks(b);
    return b;
}

VividEditBounds VividSparseVoxelChunk::carve_box(const Vector3 &p_center, const Vector3 &p_half_extents,
                                                const Basis &p_basis) {
    const VividEditBounds b = edits.carve_box(p_center, p_half_extents, p_basis, _sampled_region());
    _mark_dirty_bricks(b);
    return b;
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
    PackedVector2Array &out_uvs,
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
    out_uvs.clear();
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
                                           edits.required_floor_y(), origin_y, grid_h);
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
        VividVoxelGrid grid = VividVoxelSampler::sample_chunk(
            biome_data.ptr(), height_data_cache, full_res, chunk_size,
            world_offset, step, avg_surface_y, surface_depth, grid_h, halo);
        if (!grid.is_valid()) return;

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

        out_vertices = sn.vertices;
        out_normals = sn.normals;
        out_uvs = sn.uvs;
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
        out_uvs = mesh_data.uvs;
        out_indices = mesh_data.indices;
        out_normals.resize(mc_vcount);
        std::memcpy(out_normals.ptrw(), smooth_normals.data(), sizeof(Vector3) * mc_vcount);
        out_has_mesh = true;
    } else {
        // ===== FULL PATH: LOD 0 — smooth normals + welding =====
        std::vector<Vector3> w_verts, w_norms;
        std::vector<Vector2> w_uvs;
        std::vector<int32_t> w_indices;
        weld_vertices(
            mc_verts, smooth_normals.data(), mc_uvs, mc_vcount,
            mc_indices, mc_icount,
            w_verts, w_norms, w_uvs, w_indices
        );
        publish_mesh(w_verts, w_norms, w_uvs, w_indices,
                     out_vertices, out_normals, out_uvs, out_indices);
        out_has_mesh = true;
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15 FIX): finalize_voxel_mesh
// Creates ArrayMesh, applies material. NO SceneTree queries here — this
// may be called from a background thread via _voxelize_chunk_task.
// Collision is handled separately via deferred _setup_voxel_collision().
// ========================================================================

void VividSparseVoxelChunk::finalize_voxel_mesh(const PackedVector3Array &vertices,
                                                 const PackedVector3Array &normals,
                                                 const PackedVector2Array &uvs,
                                                 const PackedInt32Array &indices,
                                                 uint32_t p_edit_revision) {
    if (vertices.size() == 0 || !mesh_instance) {
        if (mesh_instance && mesh_instance->is_inside_tree()) {
            mesh_instance->call_deferred("set_mesh", Ref<ArrayMesh>());
        }
        // No voxel surface → the parent heightmap mesh is the visible surface.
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
    arrays[Mesh::ARRAY_TEX_UV] = uvs;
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

    // PROFESSIONAL NOTE: Collision deferred to main thread — get_children()
    // is NOT safe to call from background threads.
    // _setup_voxel_collision checks voxel_render_mode (FULL_VOXEL only)
    // to decide whether to create collision. Independent of heightmap collision flag.
    if (vertices.size() > 0) {
        if (voxel_render_mode == (int)FULL_VOXEL) {
            call_deferred("_setup_voxel_collision", vertices, indices, (int64_t)p_edit_revision);
        } else {
            // DEPTH_AWARE / HEIGHTMAP_ONLY: no voxel collision needed
            call_deferred("_cleanup_voxel_collision");
        }
    } else {
        call_deferred("_cleanup_voxel_collision");
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): _setup_voxel_collision
// Runs on MAIN THREAD ONLY (via call_deferred from finalize_voxel_mesh).
// Creates ConcavePolygonShape3D from mesh faces for LOD 0.
// ========================================================================

// PROFESSIONAL NOTE: _setup_voxel_collision is independent of generate_heightmap_collisions.
// Voxel collision is created for FULL_VOXEL chunks (closest to player) regardless of the
// heightmap collision flag. The generate_heightmap_collisions flag only controls heightmap
// collisions (StaticBody3D on VividTerrainChunk), NOT voxel collisions.
void VividSparseVoxelChunk::_setup_voxel_collision(const PackedVector3Array &p_vertices,
                                                   const PackedInt32Array &p_indices,
                                                   int64_t p_edit_revision) {
    if (p_indices.size() < 3 || !is_inside_tree()) return;
    VIVID_PROF_SCOPE(COLLIDER);
    const uint32_t mesh_revision = (uint32_t)p_edit_revision;

    // Only FULL_VOXEL chunks carry voxel collision; the rest have no collider to update.
    if (voxel_render_mode != (int)FULL_VOXEL) {
        return;
    }

    // ===== BRICKED, INCREMENTAL COLLISION =====
    //
    // Splitting the chunk collider into per-brick shapes was only half the fix. The stutter
    // survived because every remesh still threw the whole StaticBody3D away and rebuilt all N
    // brick BVHs — N small trees instead of one big one is the same total work. What removes
    // the stall is keeping the body and its shapes ALIVE across remeshes and calling set_faces
    // only on the bricks a brush actually wrote.
    //
    // Two paths:
    //   FULL      — no body yet, or a streaming remesh (LOD / render-mode change) where the
    //               entire mesh is different and nothing is known to be untouched.
    //   INCREMENTAL — a deformation: dirty_bricks names the handful of bricks that changed, so
    //               every other shape is still exactly correct and is left alone.
    //
    // Underground and air bricks are free either way: solid rock and open air have no sign
    // change, Surface Nets emits no cells, so those buckets never exist.
    // Nothing changed since the collider was built: same revision, no dirty bricks. Results
    // are applied in dispatch order (one claim per chunk), so the revision never goes backwards.
    if (collision_body != nullptr && dirty_bricks.empty() && mesh_revision == collider_edit_revision) {
        VIVID_LOG_HOT("[BRICK-COL] chunk ", chunk_coords, " SKIP (unchanged, rev ",
                      (int64_t)mesh_revision, ")");
        return;
    }

    const uint64_t bvh_t0 = Time::get_singleton()->get_ticks_usec();
    const Vector3 *verts = p_vertices.ptr();
    const int32_t *idx = p_indices.ptr();
    const int vert_count = p_vertices.size();
    const int face_count = p_indices.size() / 3;

    const float brick_world = _brick_world_size();
    if (brick_world <= 0.0f) return;

    // Bucketing is pure arithmetic over the triangle soup and costs microseconds; the expensive
    // part is set_faces (the BVH build). So bucket everything, then build only what changed.
    // Mesh X/Z are chunk-local, mesh Y is already world Y — the same frame _mark_dirty_bricks
    // converts into.
    std::unordered_map<int64_t, std::vector<Vector3>> buckets;
    {
        for (int t = 0; t < face_count; t++) {
            const int32_t i0 = idx[t * 3 + 0], i1 = idx[t * 3 + 1], i2 = idx[t * 3 + 2];
            if ((uint32_t)i0 >= (uint32_t)vert_count || (uint32_t)i1 >= (uint32_t)vert_count ||
                (uint32_t)i2 >= (uint32_t)vert_count) {
                continue; // malformed index; never expected from our meshers
            }
            const Vector3 &a = verts[i0];
            const Vector3 &b = verts[i1];
            const Vector3 &c = verts[i2];
            // Centroid decides the owner: every triangle lands in exactly one brick, so the
            // union of the buckets is the original soup — none duplicated, none dropped.
            const Vector3 mid = (a + b + c) / 3.0f;
            const int64_t key = brick_key((int64_t)std::floor(mid.x / brick_world),
                                          (int64_t)std::floor(mid.y / brick_world),
                                          (int64_t)std::floor(mid.z / brick_world));
            std::vector<Vector3> &dst = buckets[key];
            dst.push_back(a); dst.push_back(b); dst.push_back(c);
        }
    }

    // set_faces time is accumulated separately so the log tells BVH cost from our own overhead.
    uint64_t set_faces_usec = 0;
    auto make_shape = [&set_faces_usec](const std::vector<Vector3> &tris) {
        PackedVector3Array pf;
        pf.resize((int)tris.size());
        std::memcpy(pf.ptrw(), tris.data(), sizeof(Vector3) * tris.size());
        Ref<ConcavePolygonShape3D> shape;
        shape.instantiate();
        const uint64_t t0 = Time::get_singleton()->get_ticks_usec();
        shape->set_faces(pf); // <- the BVH build
        set_faces_usec += Time::get_singleton()->get_ticks_usec() - t0;
        return shape;
    };

    const bool incremental = (collision_body != nullptr) && !dirty_bricks.empty();
    int rebuilt = 0;

    if (incremental) {
        // COLLISION GAP FIX, per brick: CollisionShape3D::set_shape swaps the shape on a body
        // that never leaves the tree, so there is no frame in which this chunk has no collider.
        // This is a strictly stronger guarantee than the old build-new-then-free-old dance,
        // which briefly had two bodies and relied on ordering.
        // Every dirty brick is rebuilt, including ones dirtied AFTER this mesh was snapshotted:
        // their geometry here is merely unchanged, so rebuilding is harmless, and their entries
        // survive _retire_dirty_bricks for the mesh that does contain the cut.
        for (const auto &dirty : dirty_bricks) {
            const int64_t key = dirty.first;
            auto bucket = buckets.find(key);
            auto existing = brick_shapes.find(key);

            if (bucket == buckets.end() || bucket->second.empty()) {
                // The brush emptied this brick — drop its collider so the hole is real.
                if (existing != brick_shapes.end()) {
                    if (CollisionShape3D *cs = existing->second) {
                        collision_body->remove_child(cs);
                        cs->queue_free();
                    }
                    brick_shapes.erase(existing);
                }
                continue;
            }

            Ref<ConcavePolygonShape3D> shape = make_shape(bucket->second);
            rebuilt++;

            if (existing != brick_shapes.end() && existing->second) {
                existing->second->set_shape(shape);
            } else {
                CollisionShape3D *cs = memnew(CollisionShape3D);
                cs->set_shape(shape);
                collision_body->add_child(cs);
                brick_shapes[key] = cs;
            }
        }
        _retire_dirty_bricks(mesh_revision);
        collider_edit_revision = mesh_revision;
    } else {
        // FULL rebuild. Build the populated body first, attach it, and only then retire the old
        // one — the chunk is never without a collider at any point in the frame.
        TypedArray<Node> old_bodies;
        {
            TypedArray<Node> children = get_children();
            for (int i = 0; i < children.size(); i++) {
                if (Object::cast_to<StaticBody3D>(children[i])) old_bodies.push_back(children[i]);
            }
        }

        StaticBody3D *body = memnew(StaticBody3D);
        body->set_collision_layer(2);
        body->set_collision_mask(1);

        std::unordered_map<int64_t, CollisionShape3D *> fresh;
        for (const auto &kv : buckets) {
            if (kv.second.empty()) continue;
            CollisionShape3D *cs = memnew(CollisionShape3D);
            cs->set_shape(make_shape(kv.second));
            body->add_child(cs);
            fresh[kv.first] = cs;
            rebuilt++;
        }

        add_child(body);

        for (int i = 0; i < old_bodies.size(); i++) {
            if (StaticBody3D *old_body = Object::cast_to<StaticBody3D>(old_bodies[i])) {
                remove_child(old_body);
                old_body->queue_free();
            }
        }

        collision_body = body;
        brick_shapes.swap(fresh);
        _retire_dirty_bricks(mesh_revision);
        collider_edit_revision = mesh_revision;
    }

    const uint64_t bvh_usec = Time::get_singleton()->get_ticks_usec() - bvh_t0;
    if (terrain_manager) {
        terrain_manager->report_collision_rebuild(chunk_coords, bvh_usec, face_count);
    }
    VIVID_LOG_HOT("[BRICK-COL] chunk ", chunk_coords, incremental ? " INCREMENTAL " : " FULL ",
                  rebuilt, "/", (int)buckets.size(), " brick BVH(s), ", face_count, " faces, ",
                  (double)bvh_usec / 1000.0, " ms (set_faces ", (double)set_faces_usec / 1000.0, " ms)");

    // P0-round2: heightmap collision may now be retired for this chunk.
    if (VividTerrainChunk *parent_chunk = Object::cast_to<VividTerrainChunk>(get_parent())) {
        parent_chunk->set_voxel_collision_active(true);
    }
}

// ========================================================================
// PROFESSIONAL NOTE (pre-alpha-0.15): _cleanup_voxel_collision
// Runs on MAIN THREAD ONLY (via call_deferred from finalize_voxel_mesh).
// Removes all StaticBody3D collision children for non-LOD-0 chunks.
// ========================================================================

void VividSparseVoxelChunk::_cleanup_voxel_collision() {
    if (!is_inside_tree()) return;

    // Drop the cached handles BEFORE freeing the nodes they point at. The incremental path
    // dereferences collision_body and brick_shapes directly; leaving them set here would hand
    // the next remesh a pointer to a queue_freed node.
    collision_body = nullptr;
    brick_shapes.clear();
    dirty_bricks.clear();

    TypedArray<Node> children = get_children();
    for (int i = 0; i < children.size(); i++) {
        StaticBody3D *old_body = Object::cast_to<StaticBody3D>(children[i]);
        if (old_body) {
            remove_child(old_body);
            old_body->queue_free();
        }
    }
    
    // P0-round2: Notify parent chunk that voxel collision is no longer active.
    // (Heightmap MESH visibility is handled centrally in finalize_voxel_mesh().)
    VividTerrainChunk *parent_chunk = Object::cast_to<VividTerrainChunk>(get_parent());
    if (parent_chunk) {
        parent_chunk->set_voxel_collision_active(false);
    }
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
    ClassDB::bind_method(D_METHOD("_setup_voxel_collision", "vertices", "indices", "edit_revision"), &VividSparseVoxelChunk::_setup_voxel_collision);
    ClassDB::bind_method(D_METHOD("_cleanup_voxel_collision"), &VividSparseVoxelChunk::_cleanup_voxel_collision);
}
