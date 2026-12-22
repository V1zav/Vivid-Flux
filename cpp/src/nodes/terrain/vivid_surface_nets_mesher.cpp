#include "vivid_surface_nets_mesher.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace godot;

namespace {

// Corner bit layout used throughout this file: i = x_bit | (y_bit << 1) | (z_bit << 2).
// Deliberately NOT the Marching-Cubes table ordering — Surface Nets uses no lookup tables,
// and this layout makes the gradient differences below fall out as index pairs.
constexpr int CORNER_DX[8] = { 0, 1, 0, 1, 0, 1, 0, 1 };
constexpr int CORNER_DY[8] = { 0, 0, 1, 1, 0, 0, 1, 1 };
constexpr int CORNER_DZ[8] = { 0, 0, 0, 0, 1, 1, 1, 1 };

// The 12 cell edges as corner-index pairs, in the same bit layout.
constexpr int EDGE_CORNERS[12][2] = {
    { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },   // along X
    { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },   // along Y
    { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }    // along Z
};

// Central-difference gradient of the density field at a grid sample, in GRID units.
// Clamped at the grid border (one-sided difference there) so border cells still get a
// usable normal instead of a zero vector.
inline Vector3 grid_gradient(const float *g, int gx, int gy, int x, int y, int z) {
    const int xp = std::min(x + 1, gx - 1), xm = std::max(x - 1, 0);
    const int yp = std::min(y + 1, gy - 1), ym = std::max(y - 1, 0);
    const int zp = std::min(z + 1, gx - 1), zm = std::max(z - 1, 0);
    auto at = [&](int ax, int ay, int az) { return g[(az * gy + ay) * gx + ax]; };
    return Vector3(
        (at(xp, y, z) - at(xm, y, z)) / (float)std::max(1, xp - xm),
        (at(x, yp, z) - at(x, ym, z)) / (float)std::max(1, yp - ym),
        (at(x, y, zp) - at(x, y, zm)) / (float)std::max(1, zp - zm)
    );
}

} // namespace

// Shared implementation. `own_lo` / `own_hi` are the half-open CELL range this call owns —
// the whole chunk for generate_mesh(), one brick for generate_brick_mesh(). Everything else
// (density, gradients, QEF) is read from the full grid regardless of the range, which is why a
// brick's border vertices land exactly where its neighbour brick puts them.
static VividSurfaceNetsMesher::MeshData mesh_range(
    const float *density_grid,
    int grid_size,
    int chunk_size,
    int step,
    float world_offset_y,
    int grid_size_y,
    float p_sharpness,
    int p_min_halo,
    const int own_lo[3],
    const int own_hi[3]
) {
    VividSurfaceNetsMesher::MeshData result;
    if (!density_grid || grid_size < 2 || step < 1) return result;

    const int gx = grid_size;
    const int gy = (grid_size_y > 0) ? grid_size_y : grid_size;

    // Cells per axis. Matches the Marching-Cubes path's (grid_size - overlap) / step with
    // overlap = 1, so both algorithms cover exactly the same cells and share seam behaviour.
    const int nx = (gx - 1) / step;
    const int ny = (gy - 1) / step;
    const int nz = (gx - 1) / step;
    if (nx < 1 || ny < 1 || nz < 1) return result;

    // X/Z carry the chunk's horizontal scale; Y is 1 world unit per cell (vertical seam fix).
    const float mesh_scale = (float)chunk_size / (float)(gx - 1);
    const float sharpness = std::max(0.0f, std::min(1.0f, p_sharpness));

    // Shift emitted X/Z back over the minimum-side halo so vertices land in the chunk's own
    // local space. The halo cells still produce vertices — the quads on the chunk's minimum
    // border need them — they simply sit at negative local coordinates, exactly where the
    // neighbour's own border vertices sit.
    const float halo_offset = (float)p_min_halo * mesh_scale;

    // OWNED cell range, clamped to the grid. Lower bound is at least 1 on every axis because a
    // quad references cell cx-1: cell 0 can never own an edge, whatever the caller asks for.
    const int lo[3] = { std::max(1, own_lo[0]), std::max(1, own_lo[1]), std::max(1, own_lo[2]) };
    const int hi[3] = { std::min(nx, own_hi[0]), std::min(ny, own_hi[1]), std::min(nz, own_hi[2]) };
    if (lo[0] >= hi[0] || lo[1] >= hi[1] || lo[2] >= hi[2]) return result;

    // VERTEX range: one cell wider on the low side, because the quads of the owned range read
    // the vertices of cells lo-1. Those extra vertices are emitted but only referenced, never
    // owned — the same relationship the chunk halo has with its neighbour, one level down.
    const int vlo[3] = { lo[0] - 1, lo[1] - 1, lo[2] - 1 };
    const int vhi[3] = { hi[0], hi[1], hi[2] };
    const int vdim[3] = { vhi[0] - vlo[0], vhi[1] - vlo[1], vhi[2] - vlo[2] };

    auto sample = [&](int x, int y, int z) { return density_grid[(z * gy + y) * gx + x]; };

    // cell_vertex[cell] = index into out_verts, or -1 when the cell holds no surface.
    // Allocated for the VERTEX range only. Sizing it to the whole chunk would cost ~845 KB per
    // brick call at chunk_size 64 — the allocation alone would dwarf the meshing work.
    std::vector<int32_t> cell_vertex((size_t)vdim[0] * vdim[1] * vdim[2], -1);
    auto cell_idx = [&](int cx, int cy, int cz) {
        return (size_t)((cz - vlo[2]) * vdim[1] + (cy - vlo[1])) * vdim[0] + (cx - vlo[0]);
    };

    std::vector<Vector3> out_verts;
    std::vector<Vector3> out_norms;
    std::vector<Vector2> out_uvs;
    std::vector<int32_t> out_indices;
    out_verts.reserve(1024);

    // ===== PASS 1: one vertex per crossed cell, over the vertex range =====
    for (int cz = vlo[2]; cz < vhi[2]; cz++) {
        for (int cy = vlo[1]; cy < vhi[1]; cy++) {
            for (int cx = vlo[0]; cx < vhi[0]; cx++) {
                const int x = cx * step, y = cy * step, z = cz * step;

                float d[8];
                int solid_mask = 0;
                for (int i = 0; i < 8; i++) {
                    d[i] = sample(x + CORNER_DX[i] * step,
                                  y + CORNER_DY[i] * step,
                                  z + CORNER_DZ[i] * step);
                    if (d[i] >= 0.0f) solid_mask |= (1 << i);
                }
                // Fully inside or fully outside — no surface in this cell.
                if (solid_mask == 0 || solid_mask == 0xFF) continue;

                // Edge crossings, in cell-local unit space [0,1]^3.
                Vector3 crossings[12];
                int crossing_count = 0;
                Vector3 mass_point(0, 0, 0);

                for (int e = 0; e < 12; e++) {
                    const int a = EDGE_CORNERS[e][0], b = EDGE_CORNERS[e][1];
                    const bool sa = (solid_mask >> a) & 1;
                    const bool sb = (solid_mask >> b) & 1;
                    if (sa == sb) continue;

                    const float da = d[a], db = d[b];
                    const float denom = da - db;
                    const float t = (std::abs(denom) < 1e-6f) ? 0.5f
                                  : std::max(0.0f, std::min(1.0f, da / denom));

                    Vector3 pa((float)CORNER_DX[a], (float)CORNER_DY[a], (float)CORNER_DZ[a]);
                    Vector3 pb((float)CORNER_DX[b], (float)CORNER_DY[b], (float)CORNER_DZ[b]);
                    Vector3 p = pa + (pb - pa) * t;

                    crossings[crossing_count++] = p;
                    mass_point += p;
                }
                if (crossing_count == 0) continue;
                mass_point /= (float)crossing_count;

                Vector3 local = mass_point;

                // ===== Sharp-feature snap (QEF, particle/Gauss-Seidel form) =====
                // Each crossing lies on the iso-surface with a known gradient, i.e. it
                // defines a plane. Descending toward the intersection of those planes
                // recovers the crease where a cut meets an untouched face — a plain mass
                // point averages it away, which is exactly the "polygonal soap" that makes
                // toon ramps crawl. Clamped inside the cell so quads cannot self-intersect.
                if (sharpness > 0.0f && crossing_count >= 2) {
                    Vector3 plane_n[12];
                    for (int i = 0; i < crossing_count; i++) {
                        // Gradient at the nearest grid corner of this crossing. Exact enough
                        // for the descent and far cheaper than a trilinear gradient sample.
                        const int gxi = x + (int)std::lround(crossings[i].x) * step;
                        const int gyi = y + (int)std::lround(crossings[i].y) * step;
                        const int gzi = z + (int)std::lround(crossings[i].z) * step;
                        Vector3 n = grid_gradient(density_grid, gx, gy, gxi, gyi, gzi);
                        plane_n[i] = (n.length_squared() > 1e-12f) ? n.normalized() : Vector3(0, 1, 0);
                    }

                    Vector3 p = mass_point;
                    for (int iter = 0; iter < 8; iter++) {
                        Vector3 force(0, 0, 0);
                        for (int i = 0; i < crossing_count; i++) {
                            force += plane_n[i] * plane_n[i].dot(crossings[i] - p);
                        }
                        p += force / (float)crossing_count;
                    }
                    // Keep the vertex strictly inside its own cell.
                    const float lo = 0.02f, hi = 0.98f;
                    p.x = std::max(lo, std::min(hi, p.x));
                    p.y = std::max(lo, std::min(hi, p.y));
                    p.z = std::max(lo, std::min(hi, p.z));

                    local = mass_point + (p - mass_point) * sharpness;
                }

                // Trilinear gradient over the cell's 8 corners → surface normal.
                // Density rises into solid, so the gradient points INTO the solid; negate for
                // the outward normal (same convention the Marching-Cubes path fixes up by
                // negating its accumulated face normals).
                Vector3 grad(
                    ((d[1] - d[0]) + (d[3] - d[2]) + (d[5] - d[4]) + (d[7] - d[6])) * 0.25f,
                    ((d[2] - d[0]) + (d[3] - d[1]) + (d[6] - d[4]) + (d[7] - d[5])) * 0.25f,
                    ((d[4] - d[0]) + (d[5] - d[1]) + (d[6] - d[2]) + (d[7] - d[3])) * 0.25f
                );
                // Corner spacing differs per axis (mesh_scale in X/Z, 1.0 in Y), so convert
                // the per-cell differences to per-world-unit before normalizing — otherwise
                // slopes are lit as if the chunk were cubic.
                const float sx = mesh_scale * (float)step;
                const float sy = 1.0f * (float)step;
                grad = Vector3(grad.x / sx, grad.y / sy, grad.z / sx);
                Vector3 normal = (grad.length_squared() > 1e-12f)
                    ? (-grad).normalized() : Vector3(0, 1, 0);

                Vector3 vpos(
                    ((float)x + local.x * (float)step) * mesh_scale - halo_offset,
                    ((float)y + local.y * (float)step) + world_offset_y,
                    ((float)z + local.z * (float)step) * mesh_scale - halo_offset
                );

                cell_vertex[cell_idx(cx, cy, cz)] = (int32_t)out_verts.size();
                out_verts.push_back(vpos);
                out_norms.push_back(normal);
                out_uvs.push_back(Vector2(vpos.x, vpos.z)); // planar, matches the MC path
            }
        }
    }

    if (out_verts.empty()) return result;

    // ===== PASS 2: quads across sign-changing grid edges =====
    // A grid edge whose endpoints differ in sign is shared by exactly 4 cells; their
    // vertices form one quad of the dual mesh. Requires the three preceding cells to exist,
    // hence the cx/cy/cz >= 1 guards.
    //
    // With p_min_halo == step those guards are also the chunk OWNERSHIP rule: cx >= 1 is
    // exactly "this grid edge lies at local X >= 0", so each edge in [0, chunk_size) is
    // emitted by this chunk and every edge past it by the neighbour. Neither gap nor overlap.
    //
    // Winding matches the Marching-Cubes path (triangle cross product points INTO the
    // solid), so both algorithms behave identically under Godot's face culling. Shading uses
    // ARRAY_NORMAL above, which is outward in both.
    auto emit_quad = [&](int32_t a, int32_t b, int32_t c, int32_t dd, bool flip) {
        if (a < 0 || b < 0 || c < 0 || dd < 0) return;
        if (flip) {
            out_indices.push_back(a); out_indices.push_back(c); out_indices.push_back(b);
            out_indices.push_back(a); out_indices.push_back(dd); out_indices.push_back(c);
        } else {
            out_indices.push_back(a); out_indices.push_back(b); out_indices.push_back(c);
            out_indices.push_back(a); out_indices.push_back(c); out_indices.push_back(dd);
        }
    };

    for (int cz = lo[2]; cz < hi[2]; cz++) {
        for (int cy = lo[1]; cy < hi[1]; cy++) {
            for (int cx = lo[0]; cx < hi[0]; cx++) {
                if (cell_vertex[cell_idx(cx, cy, cz)] < 0) continue;
                // One guard for all three edge directions. Two roles at once:
                //   structural — the quad needs the cells at cx-1 / cy-1 / cz-1 to exist;
                //   ownership  — with p_min_halo == step it says "this grid edge is at local
                //                X and Z >= 0", so the neighbour owns everything before it.
                // Dropping cx from the +X test (or cz from the +Z test) because those quads
                // do not structurally need it makes both chunks emit the seam plane, which is
                // a duplicated, z-fighting sheet of geometry along every border.
                // The upper bound excludes the max-side halo cells, which exist only so the
                // gradient stays centred there.
                const int x = cx * step, y = cy * step, z = cz * step;
                const bool s0 = sample(x, y, z) >= 0.0f;

                // +X edge → quad in the YZ plane.
                {
                    const bool s1 = sample(x + step, y, z) >= 0.0f;
                    if (s0 != s1) {
                        emit_quad(cell_vertex[cell_idx(cx, cy - 1, cz - 1)],
                                  cell_vertex[cell_idx(cx, cy,     cz - 1)],
                                  cell_vertex[cell_idx(cx, cy,     cz    )],
                                  cell_vertex[cell_idx(cx, cy - 1, cz    )],
                                  s0);
                    }
                }
                // +Y edge → quad in the XZ plane.
                {
                    const bool s1 = sample(x, y + step, z) >= 0.0f;
                    if (s0 != s1) {
                        emit_quad(cell_vertex[cell_idx(cx - 1, cy, cz - 1)],
                                  cell_vertex[cell_idx(cx,     cy, cz - 1)],
                                  cell_vertex[cell_idx(cx,     cy, cz    )],
                                  cell_vertex[cell_idx(cx - 1, cy, cz    )],
                                  !s0);
                    }
                }
                // +Z edge → quad in the XY plane.
                {
                    const bool s1 = sample(x, y, z + step) >= 0.0f;
                    if (s0 != s1) {
                        emit_quad(cell_vertex[cell_idx(cx - 1, cy - 1, cz)],
                                  cell_vertex[cell_idx(cx,     cy - 1, cz)],
                                  cell_vertex[cell_idx(cx,     cy,     cz)],
                                  cell_vertex[cell_idx(cx - 1, cy,     cz)],
                                  s0);
                    }
                }
            }
        }
    }

    if (out_indices.empty()) return result;

    // Single crossing of the extension boundary per array — Packed*Array::append/set are
    // ptrcalls into the engine, not memory writes.
    const int vcount = (int)out_verts.size();
    const int icount = (int)out_indices.size();
    result.vertices.resize(vcount);
    std::memcpy(result.vertices.ptrw(), out_verts.data(), sizeof(Vector3) * vcount);
    result.normals.resize(vcount);
    std::memcpy(result.normals.ptrw(), out_norms.data(), sizeof(Vector3) * vcount);
    result.uvs.resize(vcount);
    std::memcpy(result.uvs.ptrw(), out_uvs.data(), sizeof(Vector2) * vcount);
    result.indices.resize(icount);
    std::memcpy(result.indices.ptrw(), out_indices.data(), sizeof(int32_t) * icount);

    return result;
}

// ============================================================================
// PUBLIC ENTRY POINTS
// ============================================================================

VividSurfaceNetsMesher::MeshData VividSurfaceNetsMesher::generate_mesh(
    const float *density_grid,
    int grid_size,
    int chunk_size,
    int step,
    float world_offset_y,
    int grid_size_y,
    float p_sharpness,
    int p_min_halo,
    int p_max_halo
) {
    if (!density_grid || grid_size < 2 || step < 1) return MeshData();

    const int gy = (grid_size_y > 0) ? grid_size_y : grid_size;
    const int nx = (grid_size - 1) / step;
    const int ny = (gy - 1) / step;

    // Whole-chunk ownership, expressed in the same cell range the brick path uses: start after
    // the min-side halo cells, stop before the max-side ones. Identical to the bounds this
    // function carried inline before bricks existed.
    const int lo_cell = p_min_halo / step;
    const int hi_cell = p_max_halo / step;
    const int lo[3] = { lo_cell, 1, lo_cell };
    const int hi[3] = { nx - hi_cell, ny, nx - hi_cell };

    return mesh_range(density_grid, grid_size, chunk_size, step, world_offset_y,
                      grid_size_y, p_sharpness, p_min_halo, lo, hi);
}

VividSurfaceNetsMesher::MeshData VividSurfaceNetsMesher::generate_brick_mesh(
    const float *density_grid,
    int grid_size,
    int chunk_size,
    int step,
    float world_offset_y,
    int grid_size_y,
    float p_sharpness,
    int p_min_halo,
    int p_max_halo,
    const int p_cell_lo[3],
    const int p_cell_hi[3]
) {
    if (!density_grid || !p_cell_lo || !p_cell_hi || grid_size < 2 || step < 1) return MeshData();

    const int gy = (grid_size_y > 0) ? grid_size_y : grid_size;
    const int nx = (grid_size - 1) / step;
    const int ny = (gy - 1) / step;

    // Chunk ownership, identical to generate_mesh().
    const int lo_cell = p_min_halo / step;
    const int hi_cell = p_max_halo / step;
    const int chunk_lo[3] = { lo_cell, 1, lo_cell };
    const int chunk_hi[3] = { nx - hi_cell, ny, nx - hi_cell };

    // Intersect. Without this a border brick would claim the neighbour's halo cells.
    const int lo[3] = { std::max(p_cell_lo[0], chunk_lo[0]),
                        std::max(p_cell_lo[1], chunk_lo[1]),
                        std::max(p_cell_lo[2], chunk_lo[2]) };
    const int hi[3] = { std::min(p_cell_hi[0], chunk_hi[0]),
                        std::min(p_cell_hi[1], chunk_hi[1]),
                        std::min(p_cell_hi[2], chunk_hi[2]) };
    if (lo[0] >= hi[0] || lo[1] >= hi[1] || lo[2] >= hi[2]) return MeshData();

    return mesh_range(density_grid, grid_size, chunk_size, step, world_offset_y,
                      grid_size_y, p_sharpness, p_min_halo, lo, hi);
}

// ===== LOD-SKIRT =====
int VividSurfaceNetsMesher::add_border_skirts(MeshData &p_mesh, int p_chunk_size, int p_step,
                                              float p_depth) {
    const int vcount = (int)p_mesh.vertices.size();
    const int icount = (int)p_mesh.indices.size();
    if (vcount == 0 || icount < 3) return 0;

    // Raw pointers: Packed array element access is a GDExtension call per read.
    const Vector3 *v = p_mesh.vertices.ptr();
    const int32_t *idx = p_mesh.indices.ptr();

    // Directed edges of every triangle; an undirected edge seen once is open.
    std::unordered_map<uint64_t, int> edge_uses;
    edge_uses.reserve((size_t)icount);
    auto key = [](int32_t a, int32_t b) {
        const uint32_t lo = (uint32_t)std::min(a, b), hi = (uint32_t)std::max(a, b);
        return ((uint64_t)lo << 32) | hi;
    };
    for (int t = 0; t + 2 < icount; t += 3) {
        for (int e = 0; e < 3; e++) edge_uses[key(idx[t + e], idx[t + (e + 1) % 3])]++;
    }

    const float band = 2.0f * (float)p_step; // halo width: border vertices live within it
    const float cs = (float)p_chunk_size;
    auto on_border = [&](const Vector3 &p) {
        return p.x <= band || p.x >= cs - band || p.z <= band || p.z >= cs - band;
    };

    std::vector<std::pair<int32_t, int32_t>> open; // directed as in their triangle
    for (int t = 0; t + 2 < icount; t += 3) {
        for (int e = 0; e < 3; e++) {
            const int32_t a = idx[t + e], b = idx[t + (e + 1) % 3];
            if (edge_uses[key(a, b)] != 1) continue;
            if (!on_border(v[a]) || !on_border(v[b])) continue;
            open.emplace_back(a, b);
        }
    }
    if (open.empty()) return 0;

    // One lowered copy per skirt vertex.
    std::unordered_map<int32_t, int32_t> lowered;
    std::vector<Vector3> nv, nn;
    std::vector<Vector2> nu;
    const Vector3 *n = p_mesh.normals.ptr();
    const Vector2 *u = p_mesh.uvs.ptr();
    const bool has_n = (int)p_mesh.normals.size() == vcount;
    const bool has_u = (int)p_mesh.uvs.size() == vcount;
    auto add = [&](std::unordered_map<int32_t, int32_t> &p_made, int32_t a, const Vector3 &p_pos) {
        auto it = p_made.find(a);
        if (it != p_made.end()) return it->second;
        const int32_t id = vcount + (int32_t)nv.size();
        nv.push_back(p_pos);
        nn.push_back(has_n ? n[a] : Vector3(0, 1, 0));
        nu.push_back(has_u ? u[a] : Vector2());
        p_made.emplace(a, id);
        return id;
    };
    // LOD-LIP: a dual mesh stops inside its last cell, up to p_step short of the chunk's +X/+Z
    // border, and a finer or heightmap neighbour starts right at that border. That is a gap in
    // plan view — no vertical skirt can cover it. So on those two sides the surface is first
    // continued along its own slope to just past the border, a hair below the neighbour.
    std::unordered_map<int32_t, int32_t> extended;
    const float last_cell = cs - (float)p_step - 1e-3f;
    auto lip_pos = [&](int32_t a) {
        Vector3 p = v[a];
        const float dx = p.x >= last_cell ? std::max(0.0f, (float)(cs + 0.25f - p.x)) : 0.0f;
        const float dz = p.z >= last_cell ? std::max(0.0f, (float)(cs + 0.25f - p.z)) : 0.0f;
        if (dx == 0.0f && dz == 0.0f) return p;
        const Vector3 m = has_n ? n[a] : Vector3(0, 1, 0);
        const float up = m.y < 0.0f ? -1.0f : 1.0f;
        const float rise = -(float)(m.x * dx + m.z * dz) / (up * std::max(0.35f, std::abs((float)m.y)));
        return p + Vector3(dx, rise - 0.04f * up, dz);
    };
    // SKIRT-SLIT: a skirt goes into the ground, never into the air. Under a slit's roof that is up,
    // and in a thin shelf it stops short of the other face: hung straight down by a fixed depth it
    // closed every slit with a wall one chunk wide.
    std::unordered_map<int32_t, float> depth_of;
    for (const auto &e : open) { depth_of.emplace(e.first, p_depth); depth_of.emplace(e.second, p_depth); }
    std::vector<int32_t> rim;
    for (const auto &d : depth_of) rim.push_back(d.first);
    for (auto &d : depth_of) {
        const float up = has_n && n[d.first].y < 0.0f ? -1.0f : 1.0f;
        for (const int32_t o : rim) {
            const float gap = ((float)v[d.first].y - (float)v[o].y) * up;
            if (gap <= 0.05f || gap >= d.second * 1.1f || !has_n || (float)n[o].y * up > -0.2f) continue;
            if (std::abs(v[o].x - v[d.first].x) > 1.1f * (float)p_step || std::abs(v[o].z - v[d.first].z) > 1.1f * (float)p_step) continue;
            d.second = 0.9f * gap;
        }
        d.second *= up;
    }
    std::vector<int32_t> ni;
    ni.reserve(open.size() * 6);
    for (const auto &e : open) {
        // The surface triangle runs a->b; the face across that edge runs b->a.
        int32_t a = e.first, b = e.second;
        const Vector3 ap = lip_pos(a), bp = lip_pos(b);
        const int32_t al = add(lowered, a, ap - Vector3(0.0f, depth_of[a], 0.0f)), bl = add(lowered, b, bp - Vector3(0.0f, depth_of[b], 0.0f));
        if (ap != v[a] || bp != v[b]) {
            const int32_t ax = add(extended, a, ap), bx = add(extended, b, bp);
            ni.push_back(b); ni.push_back(a); ni.push_back(ax);
            ni.push_back(b); ni.push_back(ax); ni.push_back(bx);
            a = ax;
            b = bx;
        }
        ni.push_back(b); ni.push_back(a); ni.push_back(al);
        ni.push_back(b); ni.push_back(al); ni.push_back(bl);
    }

    const int add_v = (int)nv.size();
    p_mesh.vertices.resize(vcount + add_v);
    std::memcpy(p_mesh.vertices.ptrw() + vcount, nv.data(), sizeof(Vector3) * add_v);
    if (has_n) {
        p_mesh.normals.resize(vcount + add_v);
        std::memcpy(p_mesh.normals.ptrw() + vcount, nn.data(), sizeof(Vector3) * add_v);
    }
    if (has_u) {
        p_mesh.uvs.resize(vcount + add_v);
        std::memcpy(p_mesh.uvs.ptrw() + vcount, nu.data(), sizeof(Vector2) * add_v);
    }
    p_mesh.indices.resize(icount + (int)ni.size());
    std::memcpy(p_mesh.indices.ptrw() + icount, ni.data(), sizeof(int32_t) * ni.size());
    return (int)open.size();
}
