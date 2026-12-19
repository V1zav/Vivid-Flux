#ifndef VIVID_MARCHING_CUBES_MESHER_H
#define VIVID_MARCHING_CUBES_MESHER_H

// PROFESSIONAL NOTE: VividMarchingCubesMesher — Marching Cubes implementation for voxel terrain.
// Uses precomputed lookup tables (EdgeTable[256], TriTable[256][16]) for fast mesh generation.
// Input: density grid (flat array, 33x33x33 for chunk 32 with overlap).
// Output: Godot Array (vertices, indices, normals, uvs) — indexed mesh with vertex sharing.

#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/array.hpp>

namespace godot {

// Forward declaration
class VividBiomeData;

class VividMarchingCubesMesher {
public:
    // ===== STATIC LOOKUP TABLES =====
    // PROFESSIONAL NOTE: Precomputed Marching Cubes tables for all 256 configurations
    
    // Edge table: which edges are intersected for each cube configuration
    static const int EDGE_TABLE[256];
    
    // Triangle table: which vertices form triangles for each cube configuration
    // Each entry has up to 16 values (5 triangles max, -1 terminated)
    static const int TRI_TABLE[256][16];
    
    // Edge vertex indices (which cube vertices define each edge)
    static const int EDGE_VERTICES[12][2];
    
    // ===== MESH GENERATION =====
    
    struct MeshData {
        PackedVector3Array vertices;
        PackedVector3Array normals;
        PackedVector2Array uvs;
        PackedInt32Array indices;
        PackedColorArray colors; // PROFESSIONAL NOTE: Vertex colors for material blending
    };
    
    // PROFESSIONAL NOTE: Generate mesh from density grid using Marching Cubes
    // density_grid: flat array of size grid_size^3 (e.g., 33^3 for chunk 32 with overlap)
    // grid_size: number of vertices along each axis (chunk_size + 1)
    // chunk_size: logical chunk size in voxels (e.g., 32)
    // step: LOD step (1=full detail, 2=half, 4=quarter)
    // world_offset: DEPRECATED - vertices are generated in LOCAL space (0,0,0 origin)
    //               Node position handles world placement. Kept for API compatibility.
    // overlap: number of overlapping voxels on each boundary (default 1 for seamless chunks)
    // grid_size_y: number of grid cells along Y. 0 → cubic (== grid_size). When > grid_size the
    //          grid is TALLER in Y at scale=1 (1 world unit per Y cell), so high-relief chunks
    //          are covered without holes AND all chunks sample the same integer world-Y planes
    //          → no vertical cross-chunk cracks (mountain void + seam fix, 2026-08-12).
    static MeshData generate_mesh(
        const float* density_grid,
        int grid_size,
        int chunk_size,
        int step = 1,
        const Vector3& world_offset = Vector3(0, 0, 0),
        int overlap = 1,
        int grid_size_y = 0
    );
    
    // PROFESSIONAL NOTE: Apply voxel modifications (deltas) to density grid
    static void apply_modifications(
        float* density_grid,
        int grid_size,
        int chunk_size,
        const Vector3& chunk_world_pos,
        const Array& modifications
    );
    
    // ===== VERTEX INTERPOLATION =====
    
    // PROFESSIONAL NOTE: Interpolate vertex position on edge between two cube vertices
    static Vector3 interpolate_vertex(
        const Vector3& p1, const Vector3& p2,
        float val1, float val2,
        float iso_level = 0.0f
    );
    
    // ===== UTILITY =====
    
    // PROFESSIONAL NOTE: Calculate grid index from 3D coordinates (cubic: X=Y=Z=grid_size).
    static int grid_index(int x, int y, int z, int grid_size) {
        return z * grid_size * grid_size + y * grid_size + x;
    }

    // Non-cubic layout: X=Z=gx, Y=gy. index = (z*gy + y)*gx + x. Reduces to the cubic form
    // when gx==gy. Used for the taller-Y grid (mountain void + vertical seam fix).
    static int grid_index(int x, int y, int z, int gx, int gy) {
        return (z * gy + y) * gx + x;
    }
    static float get_density(const float* grid, int x, int y, int z, int gx, int gy) {
        if (x < 0 || x >= gx || y < 0 || y >= gy || z < 0 || z >= gx) {
            return 0.0f;
        }
        return grid[grid_index(x, y, z, gx, gy)];
    }

    // PROFESSIONAL NOTE: Get density value from grid
    static float get_density(const float* grid, int x, int y, int z, int grid_size) {
        if (x < 0 || x >= grid_size || y < 0 || y >= grid_size || z < 0 || z >= grid_size) {
            return 0.0f;
        }
        return grid[grid_index(x, y, z, grid_size)];
    }
};

} // namespace godot

#endif // VIVID_MARCHING_CUBES_MESHER_H