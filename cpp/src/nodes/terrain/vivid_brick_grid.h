#ifndef VIVID_BRICK_GRID_H
#define VIVID_BRICK_GRID_H

// VividBrickGrid — the chunk's cell grid partitioned into sub-volumes ("bricks").
//
// WHY: a chunk currently produces ONE mesh surface and ONE ConcavePolygonShape3D. A spell that
// carves a 2-metre crater forces a full 64^3 remesh and, far worse, a full BVH rebuild of ~9k
// triangles on the main thread. The brick is the unit that makes the cost of an edit
// independent of chunk_size: mark the 1-2 bricks the brush touched, re-mesh only those, rebuild
// only their collision shapes.
//
// WHAT IS *NOT* BRICKED: voxel storage. There is none to brick — density is an analytic
// function of world position (heightmap + noise) sampled on demand by VividVoxelSampler, and
// player edits live in a sparse map (VividVoxelEdits). Bricks partition WORK and OUTPUT
// (mesh surfaces, collision shapes, dirty ranges), not data.
//
// BRICK SIZE IS CONSTANT WORK, NOT A FRACTION OF THE CHUNK. `cells_per_brick` is an absolute
// cell count, deliberately not chunk_size / N: the point of a brick is that re-meshing one
// costs a fixed, small amount regardless of how big chunks happen to be. Deriving it from
// chunk_size would make a brick in a 64-chunk do 8x the work of a brick in a 32-chunk, which is
// exactly the coupling this exists to remove. Everything else here — brick counts, ranges,
// partial edge bricks — IS derived from the grid, so nothing breaks when chunk_size changes.
//
// Header-only, pure integer maths, no Godot Object API: usable from worker threads.

#include <godot_cpp/variant/vector3i.hpp>
#include <algorithm>

namespace godot {

// Cells along one brick axis. Absolute, not a fraction of chunk_size — see the note above.
// One value, one owner: collision bucketing and any future partial remesh must agree on it.
static const int VIVID_BRICK_CELLS = 8;

struct VividBrickGrid {
    // Cells along each axis of one brick. Work unit — see the note above.
    int cells_per_brick = 8;

    // Cell counts of the chunk's grid (X and Z share a count; Y is adaptive from relief).
    int cells_xz = 0;
    int cells_y = 0;

    // Bricks per axis, rounded UP: the last brick on an axis may be partial, which is fine
    // because every range below is clamped to the grid.
    int bricks_xz = 0;
    int bricks_y = 0;

    static VividBrickGrid make(int p_cells_xz, int p_cells_y, int p_cells_per_brick) {
        VividBrickGrid g;
        g.cells_per_brick = std::max(1, p_cells_per_brick);
        g.cells_xz = std::max(0, p_cells_xz);
        g.cells_y = std::max(0, p_cells_y);
        g.bricks_xz = (g.cells_xz + g.cells_per_brick - 1) / g.cells_per_brick;
        g.bricks_y = (g.cells_y + g.cells_per_brick - 1) / g.cells_per_brick;
        return g;
    }

    int brick_count() const { return bricks_xz * bricks_y * bricks_xz; }
    bool is_valid() const { return brick_count() > 0; }

    // Linear brick id. Y-major inside a column so the bricks of one column are contiguous —
    // that is the order collision culling walks when it looks for the topmost solid brick.
    int brick_index(int ix, int iy, int iz) const {
        return (iz * bricks_y + iy) * bricks_xz + ix;
    }
    Vector3i brick_coords(int index) const {
        const int ix = index % bricks_xz;
        const int iy = (index / bricks_xz) % bricks_y;
        const int iz = index / (bricks_xz * bricks_y);
        return Vector3i(ix, iy, iz);
    }

    Vector3i brick_of_cell(int cx, int cy, int cz) const {
        return Vector3i(cx / cells_per_brick, cy / cells_per_brick, cz / cells_per_brick);
    }

    // Half-open cell range [lo, hi) covered by a brick, clamped to the grid.
    void cell_range(const Vector3i &brick, int out_lo[3], int out_hi[3]) const {
        out_lo[0] = brick.x * cells_per_brick;
        out_lo[1] = brick.y * cells_per_brick;
        out_lo[2] = brick.z * cells_per_brick;
        out_hi[0] = std::min(out_lo[0] + cells_per_brick, cells_xz);
        out_hi[1] = std::min(out_lo[1] + cells_per_brick, cells_y);
        out_hi[2] = std::min(out_lo[2] + cells_per_brick, cells_xz);
    }

    bool contains(const Vector3i &brick) const {
        return brick.x >= 0 && brick.x < bricks_xz &&
               brick.y >= 0 && brick.y < bricks_y &&
               brick.z >= 0 && brick.z < bricks_xz;
    }
};

} // namespace godot

#endif // VIVID_BRICK_GRID_H
