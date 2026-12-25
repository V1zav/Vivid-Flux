#include "vivid_voxel_sampler.h"
#include "vivid_marching_cubes_mesher.h"
#include "../../data/resources/vivid_biome_data.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace godot;

// ============================================================================
// GRID BOUNDS
// ============================================================================

void VividVoxelSampler::compute_grid_bounds(const PackedFloat32Array &heightmap,
                                            int surface_depth,
                                            float p_required_floor_y,
                                            float p_required_ceiling_y,
                                            int p_step,
                                            float &out_origin_y,
                                            int &out_size_y) {
    const int n = heightmap.size();
    if (n <= 0) { out_origin_y = 0.0f; out_size_y = 0; return; }

    // Single pass for min and max. These used to be two separate scans over the same array,
    // one of them alongside an average that nothing downstream needed at full precision.
    const float *h = heightmap.ptr();
    float min_h = h[0], max_h = h[0];
    for (int i = 1; i < n; i++) {
        if (h[i] < min_h) min_h = h[i];
        if (h[i] > max_h) max_h = h[i];
    }

    // The grid must sit below the lowest SURFACE and below the deepest EXCAVATION anywhere in
    // range of this chunk, whichever is lower, with surface_depth of solid rock underneath
    // either way. Without the second term a mined shaft eventually reaches the bottom sample
    // plane and the player drops through the hole where the world stops being sampled; without
    // that term being CROSS-CHUNK, the same happens one cell wide along a chunk border.
    float floor_h = min_h;
    if (p_required_floor_y < floor_h) floor_h = p_required_floor_y;

    // floor() keeps the origin on an integer world-Y plane, which is the invariant that lets
    // neighbouring chunks with different reliefs still sample identical Y planes.
    // LOD-GRID-Y: at step 2 or 4 the cells are that tall and are counted from the origin, so it has to lie on
    // a multiple of the step, or two chunks of the same step cut the same border at other heights and their
    // vertices do not meet (62 of 283 had no partner, a skirt hid it).
    const float cell = (float)std::max(1, p_step);
    out_origin_y = std::floor((std::floor(floor_h) - (float)surface_depth) / cell) * cell;

    // VOID + VERTICAL SEAM FIX (2026-08-12): fixed X/Z size but ADAPTIVE Y height at scale 1,
    // so high-relief chunks are covered without holes and every chunk still samples the same
    // integer world-Y planes.
    // Height spans origin..max_h. It therefore GROWS as the player digs — sampling and meshing
    // for that chunk cost proportionally more. That is the honest price of an unbounded shaft in
    // a single-layer chunk grid; the structural answer is stacking chunks in Y, which this
    // project does not have. Digging to Y = -50 under a +10 surface takes the grid from ~30 to
    // ~70 planes, which is fine. There is deliberately no cap here: a cap is exactly the bug
    // this change removes, just at a different depth.
    if (p_required_ceiling_y > max_h) max_h = p_required_ceiling_y;
    const int margin_top = 2;
    out_size_y = (int)std::ceil(max_h - out_origin_y) + margin_top + 1;
}

// ============================================================================
// CHUNK SAMPLING (halo-aware)
// ============================================================================

VividVoxelGrid VividVoxelSampler::sample_chunk(const VividBiomeData *biome,
                                               const PackedFloat32Array &heightmap,
                                               int full_res,
                                               int chunk_size,
                                               const Vector3 &chunk_world_pos,
                                               int lod_step,
                                               float surface_y,
                                               int surface_depth,
                                               int grid_size_y,
                                               int p_halo) {
    VividVoxelGrid out;
    if (!biome || full_res < 2 || heightmap.size() != full_res * full_res) return out;

    const int halo = p_halo < 0 ? 0 : p_halo;
    const int ext_res = full_res + 2 * halo;
    const float scale = (float)chunk_size / (float)(full_res - 1);

    out.size_xz = ext_res;
    out.size_y = grid_size_y;
    out.halo = halo;
    out.scale_xz = scale;
    out.world_origin = Vector3(chunk_world_pos.x - (float)halo * scale,
                               chunk_world_pos.y,
                               chunk_world_pos.z - (float)halo * scale);

    if (halo == 0) {
        out.density = build_density_grid(biome, heightmap, full_res, chunk_size,
                                         chunk_world_pos, lod_step, surface_y,
                                         surface_depth, grid_size_y);
        return out;
    }

    // Extended heightmap: interior copied, halo evaluated analytically at its true world
    // position. Both sides of a chunk border therefore see identical heights.
    PackedFloat32Array ext_heights;
    ext_heights.resize(ext_res * ext_res);
    {
        float *dst = ext_heights.ptrw();
        const float *src = heightmap.ptr();
        for (int iz = 0; iz < ext_res; iz++) {
            const int oz = iz - halo;
            const bool z_in = (oz >= 0 && oz < full_res);
            const float wz = out.world_origin.z + (float)iz * scale;
            for (int ix = 0; ix < ext_res; ix++) {
                const int ox = ix - halo;
                if (z_in && ox >= 0 && ox < full_res) {
                    dst[iz * ext_res + ix] = src[oz * full_res + ox];
                } else {
                    dst[iz * ext_res + ix] =
                        biome->calculate_height(out.world_origin.x + (float)ix * scale, wz);
                }
            }
        }
    }

    // Keep X/Z sample spacing identical to the un-haloed grid: the extended grid spans
    // (ext_res - 1) samples at the same scale. full_res is chunk_size + 1 everywhere in this
    // codebase, so scale is exactly 1.0 and this is exact; lround rather than a truncating
    // cast in case that ever stops holding.
    const int ext_chunk_size = (int)std::lround(scale * (double)(ext_res - 1));

    out.density = build_density_grid(biome, ext_heights, ext_res, ext_chunk_size,
                                     out.world_origin, lod_step, surface_y,
                                     surface_depth, grid_size_y);
    return out;
}

// ============================================================================
// DENSITY GRID FILL
// ============================================================================

// PROFESSIONAL NOTE (Seam Fix): uses a caller-provided heightmap
// (height_data_cache after sync_chunk_edges). This guarantees the same edge-synced
// heights are used for both heightmap mesh and voxel density.
PackedFloat32Array VividVoxelSampler::build_density_grid(
    const VividBiomeData* biome_data,
    const PackedFloat32Array& height_data_cache,
    int grid_size,
    int chunk_size,
    const Vector3& chunk_world_pos,
    int lod_step,
    float surface_y,
    int surface_depth,
    int grid_size_y
) {
    PackedFloat32Array grid;
    if (!biome_data || height_data_cache.size() != grid_size * grid_size) return grid;

    // Use the provided heightmap instead of precomputing
    const float* heightmap_ptr = height_data_cache.ptr();

    // WORKER-SAFETY (2026-09-08): the Time::get_singleton()->get_ticks_msec() timing that
    // used to bracket this function ran on WorkerThreadPool — Godot API off the main thread,
    // against this file's own rules — and its only consumer was VIVID_LOG_WORKER, a no-op.
    // Removed; profile from the main thread around the result handlers instead.

    // VOID + VERTICAL SEAM FIX (2026-08-12): grid is grid_size cells in X/Z and `gy` cells in Y
    // (gy >= grid_size for tall chunks). Y uses scale=1 (1 world unit per cell) so every chunk
    // samples the SAME integer world-Y planes → no vertical cracks between chunks, and tall
    // chunks are covered without holes. X/Z keep `scale`.
    const int gy = (grid_size_y > 0) ? grid_size_y : grid_size;
    int total_size = grid_size * grid_size * gy;
    grid.resize(total_size);
    float* grid_ptr = grid.ptrw();
    float scale = chunk_size / (float)(grid_size - 1);

    // COLUMN FILL (2026-09-08): every loop below writes whole (x, z) columns through
    // VividBiomeData::fill_density_column instead of one get_density_from_heightmap() call
    // per voxel. That hoists the Y-invariant 2D overhang noise to once per column and lets
    // the biome skip 3D cave noise outside the depth band where the carve can still move the
    // iso-surface. Both are GDExtension boundary ptrcalls, so they dominate this function.
    //
    // Memory order is unchanged (X stays contiguous, Y strides by grid_size), so a column
    // walk is strided — but one z-slab is grid_size * gy floats (~6 KB at 33x48), i.e. the
    // whole working set stays in L1. A cache line beats a boundary call by ~5x either way.
    //

    // ===== CASE 1: FULL DETAIL (lod_step <= 1) — USE PROVIDED HEIGHTMAP =====
    if (lod_step <= 1) {
        for (int z = 0; z < grid_size; z++) {
            for (int x = 0; x < grid_size; x++) {
                biome_data->fill_density_column(
                    heightmap_ptr[z * grid_size + x],
                    chunk_world_pos.x + x * scale,
                    chunk_world_pos.z + z * scale,
                    chunk_world_pos.y,          // world_y0: scale=1 in Y
                    1.0f,                       // world_dy
                    gy,
                    grid_size,                  // stride between consecutive Y in this layout
                    grid_ptr + VividMarchingCubesMesher::grid_index(x, 0, z, grid_size, gy)
                );
            }
        }
        return grid;
    }

    // ===== CASE 2: DEPTH-AWARE LOD WITH PROVIDED HEIGHTMAP =====
    if (surface_y > 0.0f) {
        float local_surface_y = surface_y - chunk_world_pos.y;
        int surface_grid_y = (int)local_surface_y;   // scale=1 in Y

        // Scan heightmap to find actual local min/max Y for this chunk
        float hmap_min = heightmap_ptr[0];
        float hmap_max = heightmap_ptr[0];
        for (int i = 1; i < grid_size * grid_size; i++) {
            float h = heightmap_ptr[i];
            if (h < hmap_min) hmap_min = h;
            if (h > hmap_max) hmap_max = h;
        }
        int local_min_y = std::max(0, (int)std::floor(hmap_min - chunk_world_pos.y));
        int local_max_y = std::min(gy - 1, (int)std::ceil(hmap_max - chunk_world_pos.y));

        // Use the WIDER of [avg ± depth] and [min_max range] as the surface band
        int surface_max_y = std::min(gy, std::max(surface_grid_y + surface_depth + 1, local_max_y + 1));
        int surface_min_y = std::max(0, std::min(surface_grid_y - surface_depth, local_min_y));

        // --- Surface zone: step=1 with PROVIDED HEIGHTMAP ---
        const int surface_count = surface_max_y - surface_min_y;
        for (int z = 0; z < grid_size; z++) {
            for (int x = 0; x < grid_size; x++) {
                biome_data->fill_density_column(
                    heightmap_ptr[z * grid_size + x],
                    chunk_world_pos.x + x * scale,
                    chunk_world_pos.z + z * scale,
                    chunk_world_pos.y + surface_min_y,   // scale=1 in Y
                    1.0f,
                    surface_count,
                    grid_size,
                    grid_ptr + VividMarchingCubesMesher::grid_index(x, surface_min_y, z, grid_size, gy)
                );
            }
        }

        // --- Underground zone (y < surface_min_y): SPARSE COARSE GRID + TRILINEAR ---
        if (surface_min_y > 0) {
            int coarse_x = (grid_size - 1) / lod_step + 1;   // X and Z
            int coarse_y = (gy - 1) / lod_step + 1;          // Y (non-cubic)
            std::vector<float> coarse_grid(coarse_x * coarse_x * coarse_y);
            auto cidx = [&](int cx, int cy, int cz) { return (cz * coarse_y + cy) * coarse_x + cx; };

            // Fill the coarse grid column-wise. cy * lod_step never exceeds gy - 1
            // (coarse_y is derived from it), so the Y run is uniform.
            for (int cz = 0; cz < coarse_x; cz++) {
                for (int cx = 0; cx < coarse_x; cx++) {
                    int gxi = std::min(cx * lod_step, grid_size - 1);
                    int gzi = std::min(cz * lod_step, grid_size - 1);

                    biome_data->fill_density_column(
                        heightmap_ptr[gzi * grid_size + gxi],
                        chunk_world_pos.x + gxi * scale,
                        chunk_world_pos.z + gzi * scale,
                        chunk_world_pos.y,                  // cy = 0 → gyi = 0
                        (float)lod_step,                    // scale=1 in Y, coarse step
                        coarse_y,
                        coarse_x,                           // stride between consecutive cy
                        coarse_grid.data() + cidx(0, 0, cz) + cx
                    );
                }
            }

            // Trilinear interpolation for underground zone
            for (int y = 0; y < surface_min_y; y++) {
                for (int z = 0; z < grid_size; z++) {
                    for (int x = 0; x < grid_size; x++) {
                        int sx = x / lod_step;
                        int sy = y / lod_step;
                        int sz = z / lod_step;

                        int sx_next = std::min(sx + 1, coarse_x - 1);
                        int sy_next = std::min(sy + 1, coarse_y - 1);
                        int sz_next = std::min(sz + 1, coarse_x - 1);

                        float fx = (float)(x - sx * lod_step) / lod_step;
                        float fy = (float)(y - sy * lod_step) / lod_step;
                        float fz = (float)(z - sz * lod_step) / lod_step;

                        float v000 = coarse_grid[cidx(sx, sy, sz)];
                        float v100 = coarse_grid[cidx(sx_next, sy, sz)];
                        float v010 = coarse_grid[cidx(sx, sy_next, sz)];
                        float v110 = coarse_grid[cidx(sx_next, sy_next, sz)];
                        float v001 = coarse_grid[cidx(sx, sy, sz_next)];
                        float v101 = coarse_grid[cidx(sx_next, sy, sz_next)];
                        float v011 = coarse_grid[cidx(sx, sy_next, sz_next)];
                        float v111 = coarse_grid[cidx(sx_next, sy_next, sz_next)];

                        float v00 = v000 + (v100 - v000) * fx;
                        float v01 = v001 + (v101 - v001) * fx;
                        float v10 = v010 + (v110 - v010) * fx;
                        float v11 = v011 + (v111 - v011) * fx;

                        float v0 = v00 + (v10 - v00) * fy;
                        float v1 = v01 + (v11 - v01) * fy;

                        grid_ptr[VividMarchingCubesMesher::grid_index(x, y, z, grid_size, gy)] = v0 + (v1 - v0) * fz;
                    }
                }
            }
        }

        // Fill above surface_max_y with air (negative density)
        for (int y = surface_max_y; y < gy; y++) {
            for (int z = 0; z < grid_size; z++) {
                for (int x = 0; x < grid_size; x++) {
                    float surface_height = heightmap_ptr[z * grid_size + x];
                    float world_y = chunk_world_pos.y + y;            // scale=1 in Y
                    grid_ptr[VividMarchingCubesMesher::grid_index(x, y, z, grid_size, gy)] = surface_height - world_y;
                }
            }
        }

    } else {
        // ===== CASE 3: GLOBAL LOD (no surface_y) — FULL GRID WITH PROVIDED HEIGHTMAP =====
        for (int z = 0; z < grid_size; z++) {
            for (int x = 0; x < grid_size; x++) {
                biome_data->fill_density_column(
                    heightmap_ptr[z * grid_size + x],
                    chunk_world_pos.x + x * scale,
                    chunk_world_pos.z + z * scale,
                    chunk_world_pos.y,          // scale=1 in Y
                    1.0f,
                    gy,
                    grid_size,
                    grid_ptr + VividMarchingCubesMesher::grid_index(x, 0, z, grid_size, gy)
                );
            }
        }
    }

    return grid;
}
