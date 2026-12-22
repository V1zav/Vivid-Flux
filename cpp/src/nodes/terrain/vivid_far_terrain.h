#ifndef VIVID_FAR_TERRAIN_H
#define VIVID_FAR_TERRAIN_H

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <cstdint>
#include <mutex>

namespace godot {

class VividTerrainManager;

// FAR-SHELL: the land beyond the streamed chunks. One coarse mesh out to ~900 m, computed on a
// worker straight from the generator (no chunks, no colliders, no cache files) and rebuilt only
// when the player has moved a few chunks from its centre. It covers the area of the real chunks
// too: a 64x64 mask says which chunks are on screen, and the vertex shader collapses the shell's
// tiles there. So a chunk that has not streamed in yet shows its coarse shape, never a hole.
// Player edits are not drawn on the shell.
//
// A plain member of VividTerrainManager. Main thread only, except the task body, which touches
// its own payload and the mutex-protected result slot (CLAUDE.md §2 worker rules).
class VividFarTerrain {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }
    void process(const Vector3 &p_player_pos); // once per frame, game only
    // The shell's own copy of the terrain material (weather writes the same parameters to both).
    Ref<ShaderMaterial> get_material() const { return material; }

private:
    static constexpr int MASK_SIZE = 64;    // chunks; toroidal, must exceed the shell's diameter
    static constexpr int BLOCK = 4;         // far tiles are BLOCK x BLOCK chunks
    static constexpr int NEAR_BLOCKS = 3;   // radius of the per-chunk tiles, in blocks
    static constexpr int FAR_BLOCKS = 7;    // radius of the whole shell, in blocks

    struct Task;
    static void _build(void *p_userdata);
    void _request(const Vector2i &p_center);
    void _apply();
    void _update_mask();

    VividTerrainManager *manager = nullptr;
    MeshInstance3D *instance = nullptr; // child of the manager
    Ref<ShaderMaterial> material;
    Ref<Image> mask_image;
    Ref<ImageTexture> mask_texture;
    PackedByteArray mask;
    Vector2i center;
    int built_seed = 0;
    bool requested = false; // a shell for (center, built_seed) exists or is being computed
    bool in_flight = false;

    std::mutex result_mutex;
    Array result;           // surface arrays from the worker
    bool result_ready = false;
};

} // namespace godot

#endif // VIVID_FAR_TERRAIN_H
