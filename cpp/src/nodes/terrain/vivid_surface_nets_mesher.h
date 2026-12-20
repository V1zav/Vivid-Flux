#ifndef VIVID_SURFACE_NETS_MESHER_H
#define VIVID_SURFACE_NETS_MESHER_H

// VividSurfaceNetsMesher — dual-contouring meshing over the same density grid the
// Marching-Cubes path uses. Feature-flagged alternative, not a replacement:
// VividTerrainManager::voxel_mesh_algorithm picks one at runtime.
//
// Why it exists (cel-shading + terramorphing):
//   Marching Cubes emits up to 5 independent triangles per cube with fresh vertices, so a
//   cut surface arrives as a sliver-heavy triangle soup that has to be welded afterwards.
//   Hard toon light ramps land on those slivers as crawling, dirty bands.
//   Surface Nets places exactly ONE vertex per crossed cell and connects cells across
//   sign-changing grid edges, producing a regular quad lattice. Same iso-surface, an
//   evenly distributed vertex set, and roughly a third of the vertices — with no weld pass,
//   because the output is indexed by construction.
//
// Sharp features: plain Surface Nets puts the vertex at the average of the edge crossings
// (the "mass point"), which rounds convex edges just like Marching Cubes. p_sharpness
// blends that toward a QEF/particle solution fitted to the crossing points and their
// density gradients, which pulls the vertex onto the intersection of the incident planes —
// that is what turns a sword cut into a chiselled face instead of polygonal soap.
// 0 = plain Surface Nets, 1 = full feature snap.
//
// CHUNK SEAMS — why p_min_halo exists. A dual-mesh quad needs the four cells around a
// sign-changing grid edge, and geometry only spans [first cell centre, last cell centre].
// Without a halo a chunk therefore loses a `step`-wide strip on its minimum-X / -Z borders,
// and the neighbour loses its own — a visible gap of up to `step` world units per border.
// Marching Cubes has no such gap because its geometry is primal: it lives inside the cube,
// not between cells.
//
// The fix is to hand the mesher a density grid extended by `step` samples on the minimum X
// and Z sides, filled from the same analytic heightmap the neighbour used, and to set
// p_min_halo to that count. Ownership then falls out of the existing cx >= 1 / cz >= 1
// guard: a chunk emits exactly the quads for grid edges inside its own half-open
// [0, chunk_size) range, its neighbour emits the rest, and the shared border vertices are
// computed identically by both. No gap, no overlap.
//
// Y is not chunk-partitioned, so it takes no halo. The lost minimum-Y strip sits at the
// bottom of the density grid — `surface_depth` units below the lowest terrain — and is
// never visible.
//
// Worker-thread safe: POD in, POD out. No Godot Object API, no scene tree, no logging.

#include "vivid_marching_cubes_mesher.h"

namespace godot {

class VividSurfaceNetsMesher {
public:
    // Same MeshData as the Marching-Cubes path, so the node layer consumes either
    // algorithm unchanged.
    using MeshData = VividMarchingCubesMesher::MeshData;

    // density_grid : flat density field, layout (z * grid_size_y + y) * grid_size + x.
    //                Positive = solid, negative = air (project convention).
    // grid_size    : cells along X and Z.
    // chunk_size   : logical chunk size in world units (X/Z scale = chunk_size/(grid_size-1)).
    // step         : LOD step, matching the Marching-Cubes path.
    // world_offset_y: world-space Y of grid row 0. Y is scale=1 (1 world unit per cell), so
    //                every chunk samples the same integer world-Y planes — same vertical
    //                seam guarantee as the Marching-Cubes path.
    // grid_size_y  : cells along Y. 0 → cubic (== grid_size).
    // p_sharpness  : 0..1 feature snap, see above.
    // p_min_halo   : extra grid samples on the minimum X and Z sides (see CHUNK SEAMS above).
    //                Emitted vertices are shifted back by this many samples so the output stays
    //                in the chunk's own local space. 0 reintroduces the border gap.
    // p_max_halo   : extra grid samples on the maximum X and Z sides. Contributes no geometry —
    //                the ownership bound excludes those cells — but it is what lets the density
    //                GRADIENT stay centred at the chunk's far border. Without it the normals of
    //                the last row of vertices are computed one-sided while the neighbour computes
    //                the same world positions centred, and the two disagree: a shading seam along
    //                every chunk edge, worst where the gradient is largest, i.e. on steep rock.
    //
    // Vertices are LOCAL to the chunk (node position places the chunk), matching
    // VividMarchingCubesMesher::generate_mesh. Normals are outward-facing and already
    // normalized — callers must NOT run the Marching-Cubes normal-accumulation pass on them.
    // ===== LOD SKIRTS (LOD-SKIRT, 2026-12-20) =====
    // Two chunks meshed at different steps sample different world positions along their
    // shared border, so their border vertices cannot coincide: a crack. Each open edge of the
    // mesh that lies on the chunk border (within the halo band) gets a vertical quad hanging
    // p_depth units down, wound consistently with the surface so its front faces the
    // neighbour, with the top vertex's normal and UV so it shades as the surface does. Applied
    // to every voxel chunk that is not FULL_VOXEL: both sides of a LOD boundary then cover the
    // crack, and on same-step borders the skirt sits inside the ground, unseen.
    // Open edges away from the border (grid floor, holes) are left alone. Returns skirt quads.
    static int add_border_skirts(MeshData &p_mesh, int p_chunk_size, int p_step, float p_depth);

    static MeshData generate_mesh(
        const float* density_grid,
        int grid_size,
        int chunk_size,
        int step,
        float world_offset_y,
        int grid_size_y = 0,
        float p_sharpness = 0.6f,
        int p_min_halo = 0,
        int p_max_halo = 0
    );

    // BRICK MESHING. Same grid, same density, but only the quads whose owning grid edge falls
    // inside the half-open CELL range [p_cell_lo, p_cell_hi). Everything else is identical, so
    // the union of all bricks reproduces generate_mesh() exactly.
    //
    // Why this is seam-free for free: a brick's border cells read their gradient context from
    // the SAME density array as their neighbour brick — the halo is already in memory, it is
    // the rest of the chunk. Only the chunk's own outer border needs the sampler's 2*step halo,
    // which is unchanged. Two bricks therefore solve identical Hermite data for a shared border
    // vertex and place it at the same position; the duplicate vertex is coincident, not a crack.
    //
    // The brick range is INTERSECTED with the chunk's own ownership range (derived from
    // p_min_halo / p_max_halo) before anything is emitted. That intersection is not optional:
    // a brick sitting on the chunk's border covers halo cells that belong to the NEIGHBOURING
    // chunk, and emitting them would put a duplicated, z-fighting sheet of geometry along every
    // chunk edge — the exact defect the chunk-level ownership rule exists to prevent.
    // Callers therefore pass raw brick ranges; correctness is enforced here.
    static MeshData generate_brick_mesh(
        const float* density_grid,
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
    );
};

} // namespace godot

#endif // VIVID_SURFACE_NETS_MESHER_H
