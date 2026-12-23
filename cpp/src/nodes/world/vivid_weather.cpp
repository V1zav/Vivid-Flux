#include "vivid_weather.h"
#include "vivid_ground_traces.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/gradient.hpp>
#include <godot_cpp/classes/gradient_texture2d.hpp>
#include <godot_cpp/classes/particle_process_material.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <cmath>

using namespace godot;

namespace {
constexpr float CHANGE_SECONDS = 12.0f;  // clear sky <-> full fall
constexpr float SNOW_UP = 70.0f, SNOW_DOWN = 120.0f; // seconds for the cover to build / melt
constexpr float WET_UP = 20.0f, WET_DOWN = 80.0f;
constexpr float BURY_SECONDS = 25.0f;    // full snowfall that covers a fresh cut
constexpr float FOG_IN_FALL = 0.55f;     // visibility under full rain or snow
constexpr float ROOF_REACH = 40.0f;
} // namespace

void VividWeather::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_forced", "p_kind"), &VividWeather::set_forced);
    ClassDB::bind_method(D_METHOD("get_forced"), &VividWeather::get_forced);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "forced", PROPERTY_HINT_ENUM, "By the clock:-1,Clear:0,Rain:1,Snow:2"), "set_forced", "get_forced");
    ClassDB::bind_method(D_METHOD("set_slot_seconds", "p_v"), &VividWeather::set_slot_seconds);
    ClassDB::bind_method(D_METHOD("get_slot_seconds"), &VividWeather::get_slot_seconds);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "slot_seconds", PROPERTY_HINT_RANGE, "10,1200,5"), "set_slot_seconds", "get_slot_seconds");
    ClassDB::bind_method(D_METHOD("set_rain_share", "p_v"), &VividWeather::set_rain_share);
    ClassDB::bind_method(D_METHOD("get_rain_share"), &VividWeather::get_rain_share);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "rain_share", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_rain_share", "get_rain_share");
    ClassDB::bind_method(D_METHOD("set_snow_share", "p_v"), &VividWeather::set_snow_share);
    ClassDB::bind_method(D_METHOD("get_snow_share"), &VividWeather::get_snow_share);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "snow_share", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_snow_share", "get_snow_share");
    ClassDB::bind_method(D_METHOD("get_kind"), &VividWeather::get_kind);
    ClassDB::bind_method(D_METHOD("get_wetness"), &VividWeather::get_wetness);
    ClassDB::bind_method(D_METHOD("set_wetness", "p_v"), &VividWeather::set_wetness);
    ClassDB::bind_method(D_METHOD("get_snow_cover"), &VividWeather::get_snow_cover);
    ClassDB::bind_method(D_METHOD("set_snow_cover", "p_v"), &VividWeather::set_snow_cover);
    ADD_SIGNAL(MethodInfo("weather_changed", PropertyInfo(Variant::INT, "kind")));
}

int VividWeather::kind_at(int p_seed, double p_time, float p_slot, float p_rain, float p_snow) {
    const int64_t slot = (int64_t)std::floor(p_time / (double)p_slot);
    if (slot <= 0) return CLEAR; // a new world starts under a clear sky
    // Golden-ratio steps: close to the configured shares over any stretch, no long droughts.
    const double u = (double)((uint32_t)p_seed * 2654435761u) / 4294967296.0 + (double)slot * 0.6180339887498949;
    const double f = u - std::floor(u);
    return f < p_rain ? RAIN : (f < (double)p_rain + p_snow ? SNOW : CLEAR);
}

void VividWeather::force_now(int p_kind) {
    set_forced(p_kind);
    if (forced < 0) return; // back to the clock: from here on it changes at its own pace
    if (kind != forced) emit_signal("weather_changed", forced);
    kind = forced;
    falling = kind == CLEAR ? 0.0f : 1.0f;
    wetness = kind == RAIN ? 1.0f : 0.0f;
    snow_cover = kind == SNOW ? 1.0f : 0.0f;
}

String VividWeather::get_kind_name() const {
    static const char *const NAMES[KIND_COUNT] = { "Clear", "Rain", "Snow" };
    return NAMES[kind];
}

GPUParticles3D *VividWeather::_make_fall(bool p_snow) {
    Ref<ParticleProcessMaterial> move;
    move.instantiate();
    move->set_emission_shape(ParticleProcessMaterial::EMISSION_SHAPE_BOX);
    move->set_emission_box_extents(Vector3(22.0f, 1.0f, 22.0f));
    move->set_direction(Vector3(0.12f, -1.0f, 0.05f));
    move->set_spread(p_snow ? 14.0f : 1.5f);
    const float speed = p_snow ? 3.5f : 24.0f;
    move->set_param_min(ParticleProcessMaterial::PARAM_INITIAL_LINEAR_VELOCITY, speed * 0.85f);
    move->set_param_max(ParticleProcessMaterial::PARAM_INITIAL_LINEAR_VELOCITY, speed * 1.15f);
    move->set_gravity(Vector3());

    Ref<QuadMesh> quad;
    quad.instantiate();
    quad->set_size(p_snow ? Vector2(0.075f, 0.075f) : Vector2(0.014f, 0.7f));
    Ref<StandardMaterial3D> look;
    look.instantiate();
    look->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
    look->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
    look->set_billboard_mode(p_snow ? BaseMaterial3D::BILLBOARD_PARTICLES : BaseMaterial3D::BILLBOARD_FIXED_Y);
    look->set_albedo(p_snow ? Color(0.92f, 0.95f, 1.0f, 0.85f) : Color(0.72f, 0.8f, 0.9f, 0.28f));
    if (p_snow) { // a soft round flake instead of a square
        Ref<Gradient> fall_off;
        fall_off.instantiate();
        fall_off->set_color(0, Color(1, 1, 1, 1));
        fall_off->set_color(1, Color(1, 1, 1, 0));
        Ref<GradientTexture2D> flake;
        flake.instantiate();
        flake->set_gradient(fall_off);
        flake->set_fill(GradientTexture2D::FILL_RADIAL);
        flake->set_fill_from(Vector2(0.5f, 0.5f));
        flake->set_fill_to(Vector2(0.5f, 0.0f));
        flake->set_width(32);
        flake->set_height(32);
        look->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, flake);
    }
    quad->set_material(look);

    GPUParticles3D *p = memnew(GPUParticles3D);
    p->set_amount(p_snow ? 5000 : 3500);
    p->set_lifetime(p_snow ? 6.0 : 1.0);
    p->set_use_local_coordinates(false);
    p->set_process_material(move);
    p->set_draw_pass_mesh(0, quad);
    p->set_visibility_aabb(AABB(Vector3(-30, -30, -30), Vector3(60, 60, 60)));
    p->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    p->set_emitting(false);
    add_child(p);
    return p;
}

void VividWeather::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) { set_process(false); return; }
    add_to_group("weather");
    rain = _make_fall(false);
    snow = _make_fall(true);
    const Ref<Environment> env = get_world_3d()->get_environment();
    if (env.is_valid()) {
        fog_begin = env->get_fog_depth_begin();
        fog_end = env->get_fog_depth_end();
    }
}

void VividWeather::_update_roof(const Vector3 &p_eye, double delta) {
    roof_timer -= (float)delta;
    if (roof_timer > 0.0f) return;
    roof_timer = 0.25f;
    PhysicsDirectSpaceState3D *space = get_world_3d()->get_direct_space_state();
    if (!space) return;
    const bool roofed = !space->intersect_ray(PhysicsRayQueryParameters3D::create(p_eye,
            p_eye + Vector3(0.0f, ROOF_REACH, 0.0f), vivid_layers::TERRAIN)).is_empty();
    open_sky = roofed ? 0.0f : 1.0f;
}

void VividWeather::_process(double delta) {
    VIVID_PROF_SCOPE(WEATHER);
    VividTerrainManager *terrain = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
    const Camera3D *camera = get_viewport()->get_camera_3d();
    if (!terrain || !camera) return;
    const float dt = (float)delta * terrain->get_time_scale();

    const int target = forced >= 0 ? forced : kind_at(terrain->get_seed(), terrain->get_world_time(), slot_seconds, rain_share, snow_share);
    // One kind fades out before the next one starts, so rain never turns to snow mid-air.
    const bool same = target == kind;
    falling = Math::move_toward(falling, same && kind != CLEAR ? 1.0f : 0.0f, dt / CHANGE_SECONDS);
    if (!same && falling <= 0.0f) {
        kind = target;
        emit_signal("weather_changed", kind);
        VIVID_LOG("[WEATHER] ", get_kind_name(), " at world time ", terrain->get_world_time());
    }

    const float raining = kind == RAIN ? falling : 0.0f, snowing = kind == SNOW ? falling : 0.0f;
    if (snowing > 0.0f) snow_cover = MIN(1.0f, snow_cover + snowing * dt / SNOW_UP);
    else snow_cover = MAX(0.0f, snow_cover - (1.0f + 2.0f * raining) * dt / SNOW_DOWN);
    // Thawing snow wets the ground as well.
    const float wet_target = MAX(raining, snowing <= 0.0f && snow_cover > 0.0f ? 0.5f : 0.0f);
    wetness = Math::move_toward(wetness, wet_target, dt / (wet_target > wetness ? WET_UP : WET_DOWN));
    const double now = terrain->get_world_time();
    if (snow_epoch < 0.0) {
        // Entering a world: everything cut before its last scheduled snowfall lies under snow.
        snow_epoch = 0.0;
        for (int64_t slot = (int64_t)(now / slot_seconds) - 1, seen = 0; slot > 0 && seen < 200; slot--, seen++) {
            if (kind_at(terrain->get_seed(), ((double)slot + 0.5) * slot_seconds, slot_seconds, rain_share, snow_share) != SNOW) continue;
            snow_epoch = (double)(slot + 1) * slot_seconds - BURY_SECONDS;
            break;
        }
    }
    if (snowing > 0.0f) snow_epoch += (now - snow_epoch) * MIN(1.0, (double)(snowing * dt * 3.0f / BURY_SECONDS));
    terrain->set_ground_parameter("snow_epoch", snow_epoch);
    terrain->set_ground_parameter("wetness", wetness);
    terrain->set_ground_parameter("snow_cover", snow_cover);
    if (VividGroundTraces *traces = Object::cast_to<VividGroundTraces>(get_tree()->get_first_node_in_group("ground_traces")))
        traces->set_fade_seconds(150.0f - 100.0f * falling);

    // Particles live in a box around the camera; nothing is simulated elsewhere.
    const Vector3 eye = camera->get_global_position();
    set_global_position(eye + Vector3(0.0f, 11.0f, 0.0f));
    if (falling > 0.0f) _update_roof(eye, delta);
    if (warm_up > 0.0f) warm_up -= (float)delta;
    for (GPUParticles3D *p : { rain, snow }) {
        const float ratio = MAX((p == rain ? raining : snowing) * open_sky, warm_up > 0.0f ? 0.03f : 0.0f);
        p->set_emitting(ratio > 0.02f);
        if (ratio > 0.02f) p->set_amount_ratio(ratio);
    }

    const Ref<Environment> env = get_world_3d()->get_environment();
    if (env.is_valid() && fog_end > 0.0f) {
        const float k = Math::lerp(1.0f, FOG_IN_FALL, falling);
        env->set_fog_depth_begin(fog_begin * k * k);
        env->set_fog_depth_end(fog_end * k);
    }
}
