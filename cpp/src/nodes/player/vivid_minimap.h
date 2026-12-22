#ifndef VIVID_MINIMAP_H
#define VIVID_MINIMAP_H

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <memory>
#include <mutex>

namespace godot {

class VividTerrainManager;

// MINIMAP: a north-up map of the land around the player with the player, enemies, loot and the
// extraction point on it. The picture is computed on a worker straight from the generator (no
// second camera, so nothing is drawn twice) and only when the player nears its edge. It shows the
// land as generated: holes dug by the player are not on it.
class VividMinimap : public Control {
    GDCLASS(VividMinimap, Control);

protected:
    static void _bind_methods() {}

public:
    VividMinimap();
    void _process(double delta) override;
    void _draw() override;

private:
    static constexpr int PIXELS = 192;             // side of the picture
    static constexpr float METRES_PER_PIXEL = 4.0f;
    static constexpr float VIEW_RADIUS = 200.0f;   // metres shown from the player to the edge
    static constexpr float SIDE = 210.0f;          // on screen
    static constexpr float REDRAW_SECONDS = 1.0f / 30.0f;

    struct Result {
        std::mutex mutex;
        PackedByteArray pixels;
        bool ready = false;
    };
    struct Task;
    static void _build(void *p_userdata);
    void _request(VividTerrainManager *p_manager, const Vector2 &p_centre);
    void _mark(const StringName &p_group, const Color &p_color, const Vector2 &p_player);

    std::shared_ptr<Result> result; // outlives this node if a worker still holds it
    Ref<ImageTexture> texture;
    Vector2 centre, asked;          // of the picture shown / of the one being computed
    int seed_shown = 0, seed_asked = 0;
    bool in_flight = false;
    float redraw = 0.0f;
};

} // namespace godot

#endif // VIVID_MINIMAP_H
