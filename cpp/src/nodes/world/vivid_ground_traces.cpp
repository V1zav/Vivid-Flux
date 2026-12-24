#include "vivid_ground_traces.h"
#include "vivid_weather.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <cmath>
#include <cstring>

using namespace godot;

namespace {
constexpr float UPLOAD_PERIOD = 0.1f; // the texture is 1 MB: at most ten uploads a second
constexpr float FADE_PERIOD = 1.0f;
inline int wrap(int v, int n) { return ((v % n) + n) % n; }
} // namespace

void VividGroundTraces::_bind_methods() {
    ClassDB::bind_method(D_METHOD("stamp", "p_position", "p_direction", "p_length", "p_width", "p_depth"), &VividGroundTraces::stamp);
    ClassDB::bind_method(D_METHOD("on_footstep", "p_position", "p_direction", "p_side"), &VividGroundTraces::on_footstep);
    ClassDB::bind_method(D_METHOD("sample", "p_position"), &VividGroundTraces::sample);
}

VividTerrainManager *VividGroundTraces::_terrain() const {
    return Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
}

void VividGroundTraces::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) { set_process(false); return; }
    add_to_group("ground_traces");
    depth.resize(RES * RES);
    depth.fill(0);
    image = Image::create_from_data(RES, RES, false, Image::FORMAT_R8, depth);
    texture = ImageTexture::create_from_image(image);
}

// Texels that enter the window on one side are the ones that left it on the other: wipe them.
void VividGroundTraces::_follow(const Vector3 &p_centre) {
    const float per_metre = (float)RES / WINDOW;
    const Vector2i want((int)std::floor(p_centre.x * per_metre) - RES / 2, (int)std::floor(p_centre.z * per_metre) - RES / 2);
    if (want == origin && has_origin) return;
    const Vector2i move = want - origin;
    const bool jump = !has_origin || std::abs(move.x) >= RES || std::abs(move.y) >= RES;
    origin = want;
    has_origin = true;
    if (!any) return;
    uint8_t *d = depth.ptrw();
    if (jump) {
        std::memset(d, 0, (size_t)RES * RES);
        any = false;
    } else {
        const int x0 = move.x > 0 ? want.x + RES - move.x : want.x;
        for (int k = 0; k < std::abs(move.x); k++) {
            const int x = wrap(x0 + k, RES);
            for (int z = 0; z < RES; z++) d[z * RES + x] = 0;
        }
        const int z0 = move.y > 0 ? want.y + RES - move.y : want.y;
        for (int k = 0; k < std::abs(move.y); k++) std::memset(d + (size_t)wrap(z0 + k, RES) * RES, 0, RES);
    }
    dirty = true;
}

void VividGroundTraces::stamp(const Vector3 &p_position, const Vector3 &p_direction, float p_length, float p_width, float p_depth) {
    if (!has_origin) return;
    const float per_metre = (float)RES / WINDOW;
    const float cx = p_position.x * per_metre, cz = p_position.z * per_metre;
    Vector2 along(p_direction.x, p_direction.z);
    along = along.length_squared() > 1e-6f ? along.normalized() : Vector2(0, 1);
    const float half_l = MAX(0.5f, 0.5f * p_length * per_metre), half_w = MAX(0.5f, 0.5f * p_width * per_metre);
    const int reach = (int)std::ceil(MAX(half_l, half_w)) + 1;
    uint8_t *d = depth.ptrw();
    for (int z = (int)cz - reach; z <= (int)cz + reach; z++) {
        for (int x = (int)cx - reach; x <= (int)cx + reach; x++) {
            if (x < origin.x || z < origin.y || x >= origin.x + RES || z >= origin.y + RES) continue;
            const float dx = (float)x + 0.5f - cx, dz = (float)z + 0.5f - cz;
            const float u = (dx * along.x + dz * along.y) / half_l, v = (-dx * along.y + dz * along.x) / half_w;
            const float edge = CLAMP(1.6f * (1.0f - std::sqrt(u * u + v * v)), 0.0f, 1.0f);
            uint8_t &t = d[(size_t)wrap(z, RES) * RES + wrap(x, RES)];
            t = MAX(t, (uint8_t)(255.0f * CLAMP(p_depth, 0.0f, 1.0f) * edge));
        }
    }
    any = dirty = true;
}

void VividGroundTraces::on_footstep(const Vector3 &p_position, const Vector3 &p_direction, int p_side) {
    (void)p_side;
    if (const VividTerrainManager *terrain = _terrain(); terrain && terrain->water) {
        const VividWater::State water = terrain->water->at(p_position);
        if (water.in) { // wading: the step is seen on the surface, not on the bed
            terrain->water->splash(Vector3(p_position.x, water.level, p_position.z), 0.4f);
            return;
        }
        if (const VividWeather *weather = Object::cast_to<VividWeather>(get_tree()->get_first_node_in_group("weather")))
            if (weather->puddle_at(p_position) > 0.25f) {
                terrain->water->splash(p_position, 0.35f);
                return;
            }
    }
    stamp(p_position, p_direction, 0.7f, 0.34f, 1.0f); // larger than a boot: snow gives way around it
}

float VividGroundTraces::sample(const Vector3 &p_position) const {
    if (!has_origin) return 0.0f;
    const float per_metre = (float)RES / WINDOW;
    const int x = (int)std::floor(p_position.x * per_metre), z = (int)std::floor(p_position.z * per_metre);
    if (x < origin.x || z < origin.y || x >= origin.x + RES || z >= origin.y + RES) return 0.0f;
    return (float)depth[(int64_t)wrap(z, RES) * RES + wrap(x, RES)] / 255.0f;
}

void VividGroundTraces::_fade(int p_amount) {
    uint8_t *d = depth.ptrw();
    uint8_t left = 0;
    for (int i = 0; i < RES * RES; i++) {
        d[i] = (uint8_t)(d[i] > p_amount ? d[i] - p_amount : 0);
        left |= d[i];
    }
    any = left != 0;
    dirty = true;
}

void VividGroundTraces::_process(double delta) {
    VIVID_PROF_SCOPE(TRACES);
    VividTerrainManager *terrain = _terrain();
    if (!terrain) return;
    const Vector3 centre = terrain->get_player_position();
    _follow(centre);

    fade_timer += (float)delta;
    if (fade_timer >= FADE_PERIOD) {
        if (any) _fade(MAX(1, (int)std::lround(255.0f * fade_timer / fade_seconds)));
        fade_timer = 0.0f;
    }
    upload_timer -= (float)delta;
    if (dirty && upload_timer <= 0.0f) {
        image->set_data(RES, RES, false, Image::FORMAT_R8, depth);
        texture->update(image);
        dirty = false;
        upload_timer = UPLOAD_PERIOD;
    }
    terrain->set_ground_parameter("trace_map", texture);
    terrain->set_ground_parameter("trace_center", Vector3(centre.x, any ? 1.0f : 0.0f, centre.z));
    terrain->set_ground_parameter("trace_window", WINDOW);
}
