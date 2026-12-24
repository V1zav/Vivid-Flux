#ifndef VIVID_PLAYER_DEBUG_H
#define VIVID_PLAYER_DEBUG_H

#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/variant/vector3.hpp>

namespace godot {
class VividCrosshair;
class VividMinimap;
class VividPlayer;
class VividTerrainManager;

// HUD text, crosshair and minimap (in play and in debug mode) and the developer's keys: teleports, trial cuts
// of the ground, a gravity bubble, the weather. A part of the player, not a node: it needs the
// player's eye and state and no scene wiring of its own, so it is live the moment the scene runs.
class VividPlayerDebug {
public:
    enum HudMode { HUD_PLAY = 0, HUD_DEBUG = 1, HUD_OFF = 2, HUD_MODE_COUNT = 3 };

    explicit VividPlayerDebug(VividPlayer &p_player) : player(p_player) {}

    void setup(); // finds FPSLabel/Display in the scene, adds the minimap and the crosshair
    void update(double delta);
    void handle_input(const Ref<InputEvent> &p_event);

    void load_hud_mode();           // from the settings file
    void set_hud_mode(int p_mode);  // and remember it there
    int get_hud_mode() const { return hud_mode; }

private:
    VividPlayer &player;
    Label *fps_label = nullptr;
    VividMinimap *minimap = nullptr;
    VividCrosshair *crosshair = nullptr;
    float target_timer = 0.0f;
    bool on_target = false;
    void _update_crosshair(double delta);
    int hud_mode = HUD_PLAY;
    float hud_timer = 0.0f;

    VividTerrainManager *_terrain() const; // do not keep between frames
    void _spawn_gravity_zone();
    void _place_dummy();
    uint64_t dummy_id = 0;
    void _next_weather();
    void _teleport_to_origin();
    void _unstuck();
    void _teleport_to_nearest_biome(int p_biome); // 0=Plains 1=Hills 2=Mountains

    // Aims a CSG brush at whatever the camera is looking at and fires it.
    void _rewind(bool p_all); // the last blow at the place aimed at, or all there were
    enum Cut { CUT_SPHERE, CUT_BLADE, CUT_FLAT, CUT_SLANT };
    void _deform(Cut p_cut);
    // Camera ray against terrain collision; falls back to the analytic surface under the feet
    // when the ray misses (terrain far from the player carries no collider at all).
    bool _aim_terrain_point(const VividTerrainManager &p_terrain, Vector3 &r_point) const;
};

} // namespace godot

#endif // VIVID_PLAYER_DEBUG_H
