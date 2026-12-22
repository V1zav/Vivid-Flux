#ifndef VIVID_GROUND_TRACES_H
#define VIVID_GROUND_TRACES_H

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

namespace godot {

class VividTerrainManager;

// GROUND-TRACES: marks left on soft ground (footprints now; drag marks, scorch, landings later).
// A square window of the world around the player, wrapped (toroidal), one byte of depth per
// texel; terrain.gdshader reads it and decides what a mark looks like on snow, mud or dust.
// Marks are never geometry: the terrain grid is one metre.
//
// Whoever touches the ground calls stamp(), or connects a footstep(position, direction, side)
// signal to on_footstep(). The caller decides that contact happened, so a character that floats
// leaves nothing without a special case here. Found by group "ground_traces".
class VividGroundTraces : public Node3D {
    GDCLASS(VividGroundTraces, Node3D)

private:
    static constexpr int RES = 1024;
    static constexpr float WINDOW = 64.0f; // metres

    PackedByteArray depth;
    Ref<Image> image;
    Ref<ImageTexture> texture;
    Vector2i origin;       // world texel of the window's min corner
    bool has_origin = false;
    bool dirty = false;    // CPU data newer than the texture
    bool any = false;      // some texel is non-zero
    float upload_timer = 0.0f, fade_timer = 0.0f;
    float fade_seconds = 150.0f;

    VividTerrainManager *_terrain() const;
    void _follow(const Vector3 &p_centre);
    void _fade(int p_amount);

protected:
    static void _bind_methods();

public:
    void _ready() override;
    void _process(double delta) override;

    // Oval mark, metres. p_depth 0..1.
    void stamp(const Vector3 &p_position, const Vector3 &p_direction, float p_length, float p_width, float p_depth);
    void on_footstep(const Vector3 &p_position, const Vector3 &p_direction, int p_side);
    // Depth under a world point, 0..1. Tracking, tests.
    float sample(const Vector3 &p_position) const;
    // How long a mark lasts; weather shortens it (snowfall and rain fill marks in).
    void set_fade_seconds(float p_seconds) { fade_seconds = MAX(1.0f, p_seconds); }
    float get_fade_seconds() const { return fade_seconds; }
};

} // namespace godot

#endif // VIVID_GROUND_TRACES_H
