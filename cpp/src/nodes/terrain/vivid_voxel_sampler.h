#ifndef VIVID_VOXEL_SAMPLER_H
#define VIVID_VOXEL_SAMPLER_H

// VividVoxelSampler — turns a chunk's heightmap into the 3D density field a mesher consumes.
//
// WHY IT EXISTS. This responsibility had no owner. The grid fill lived as a static method on
// VividMarchingCubesMesher, so the Surface Nets path had to call into the MARCHING CUBES class
// to obtain density; the halo heightmap and the grid's Y placement lived inline inside
// VividSparseVoxelChunk::generate_voxel_mesh_data, mixed in with node state, LOD flags and
// mesh assembly. Three files each held a piece of one computation.
//
// Everything here is a pure function of (biome, heightmap, chunk position, LOD step, halo).
// No node state, no scene tree, no Godot Object API beyond the biome's own const noise reads —
// so it runs on WorkerThreadPool unchanged, and it is the natural place to add per-brick
// sampling when terraforming needs to re-mesh a sub-volume instead of a whole chunk.
//
// NOT a subsystem of VividTerrainManager: it holds no state and is not owned by anything. The
// manager keeps its streaming and threading; this is the maths it used to be tangled with.

#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/vector3.hpp>

namespace godot {

class VividBiomeData;

// A sampled density field plus the grid geometry needed to interpret it.
// Layout matches VividMarchingCubesMesher::grid_index(x, y, z, size_xz, size_y):
//   index = (z * size_y + y) * size_xz + x   — X contiguous, Y strided.
struct VividVoxelGrid {
    PackedFloat32Array density;
    int size_xz = 0;            // samples along X and Z, halo included
    int size_y = 0;             // samples along Y
    int halo = 0;               // halo samples on EACH of the min and max X/Z sides
    Vector3 world_origin;       // world position of sample (0, 0, 0), halo included
    float scale_xz = 1.0f;      // world units per sample in X/Z (Y is always 1.0)

    bool is_valid() const { return density.size() > 0 && size_xz > 0 && size_y > 0; }
};

class VividVoxelSampler {
public:
    // Vertical extent of the grid for one chunk.
    // The origin is floored to an integer world-Y and Y spacing is 1.0, so every chunk samples
    // the SAME world-Y planes regardless of its own relief — the invariant that keeps vertical
    // chunk joins seamless.
    //
    // p_required_floor_y: the lowest world Y this chunk's grid must reach, FLT_MAX when no
    // excavation is near it. NOT "the deepest edit in this chunk" -- a chunk that a brush only
    // reached through its halo has no edits of its own and still has to reach that floor, or it
    // and its neighbour mesh different vertical extents of the same shared seam. See the GRID
    // FLOOR note in vivid_voxel_edits.h.
    // The grid is a FINITE slab, and it used to be sized only from the terrain:
    // [min_h - surface_depth, max_h + margin]. Dig past the bottom of that slab and there are
    // no density samples below, therefore no mesh and no collider — the player falls out of the
    // world. On flat plains min_h is around 2, so the floor sat at roughly Y = -6, which is why
    // it read as a hard clamp at zero. There is no Y=0 clamp anywhere in the density path; the
    // limit was always this slab. The grid now also reaches surface_depth BELOW the deepest
    // excavation, which is what makes the underground effectively unbounded: the field itself
    // is solid rock all the way down (base = surface_height - world_y grows without limit), so
    // the only thing that ever stopped it was where we chose to stop sampling.
    static void compute_grid_bounds(const PackedFloat32Array &heightmap,
                                    int surface_depth,
                                    float p_required_floor_y,
                                    float p_required_ceiling_y, // -FLT_MAX: no added ground
                                    int p_step, // LOD-GRID-Y: cells of a coarse mesh start at the origin
                                    float &out_origin_y,
                                    int &out_size_y);

    // Builds the density field for one chunk.
    //
    // p_halo: extra samples on each of the min AND max X/Z sides, in samples (pass `step` for
    // the Surface Nets path, 0 for Marching Cubes). Halo heights come from the biome's analytic
    // calculate_height() at the true world position — the same function that produced the
    // neighbour's cached heightmap there — so both sides of a border agree exactly.
    //
    // Worker-thread safe.
    static VividVoxelGrid sample_chunk(const VividBiomeData *biome,
                                       const PackedFloat32Array &heightmap,
                                       int full_res,
                                       int chunk_size,
                                       const Vector3 &chunk_world_pos,
                                       int lod_step,
                                       float surface_y,
                                       int surface_depth,
                                       int grid_size_y,
                                       int p_halo);

    // Raw grid fill with no halo handling — the caller supplies a heightmap already sized
    // grid_size^2. Kept public because the Marching Cubes path uses it directly.
    static PackedFloat32Array build_density_grid(const VividBiomeData *biome_data,
                                                 const PackedFloat32Array &height_data_cache,
                                                 int grid_size,
                                                 int chunk_size,
                                                 const Vector3 &chunk_world_pos,
                                                 int lod_step,
                                                 float surface_y,
                                                 int surface_depth,
                                                 int grid_size_y = 0);
};

} // namespace godot

#endif // VIVID_VOXEL_SAMPLER_H
