#ifndef VIVID_FAR_TERRAIN_H
#define VIVID_FAR_TERRAIN_H

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <cstdint>
#include <mutex>
#include <vector>

namespace godot {

class VividTerrainManager;

// FAR-SHELL: the land beyond the streamed chunks. One coarse mesh out to ~900 m, computed on a
// worker straight from the generator (no chunks, no colliders, no cache files) and rebuilt only
// when the player has moved a few chunks from its centre. It covers the area of the real chunks
// too: a 64x64 mask says which chunks are on screen, and the vertex shader collapses the shell's
// tiles there. So a chunk that has not streamed in yet shows its coarse shape, never a hole.
// The land is drawn as the player left it (FAR-EDITS): the worker carves its heights with the edits
// of every edited chunk under the shell, and the shell is built anew when they change.
//
// A plain member of VividTerrainManager. Main thread only, except the task body, which touches
// its own payload and the mutex-protected result slot (CLAUDE.md §2 worker rules).
class VividFarTerrain {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }
    void process(const Vector3 &p_player_pos); // once per frame, game only
    // This chunk's edits changed. Main thread.
    void edited(const Vector2i &p_coords);
    // Whether the shell on screen shows everything edited() has been told up to now.
    uint32_t edit_stamp() const { return stamp; }
    bool shows(uint32_t p_stamp) const { return (int32_t)(shown_stamp - p_stamp) >= 0; }
    void hurry() { if (stale) in_a_hurry = true; } // somebody waits for what it does not show yet
    int radius_m() const;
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
    bool _in_reach(const Vector2i &p_coords) const;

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
    int waited = 0; // FRAME-SHARE
    uint32_t stamp = 0, building_stamp = 0, shown_stamp = 0;
    bool stale = false, stale_in_sight = false; // edits it does not show; some where only it is on screen
    bool in_a_hurry = false;
    uint64_t edited_usec = 0, asked_usec = 0; // the last edit; the last shell asked for
    std::vector<Vector2i> to_load; // edited chunks whose edits are still on disk
    static constexpr uint64_t EDIT_PAUSE_USEC = 1000000; // under real chunks the shell can wait for a lull
    static constexpr uint64_t SIGHT_PAUSE_USEC = 1500000; // between shells while edits go on in sight: a slope that ran down asked for one every step

    std::mutex result_mutex;
    Ref<ArrayMesh> result;           // surface arrays from the worker
    bool result_ready = false;
};

} // namespace godot

#endif // VIVID_FAR_TERRAIN_H
