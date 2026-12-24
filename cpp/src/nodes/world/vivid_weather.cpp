#include "vivid_weather.h"
#include "vivid_ground_traces.h"
#include "vivid_water.h"
#include "vivid_water_mesh.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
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
#include <godot_cpp/classes/window.hpp>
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
constexpr float SUN_IN_FALL = 0.22f;     // direct light that comes through the clouds
constexpr float FLOOD_UP = 55.0f, FLOOD_DOWN = 240.0f; // puddles fill after the ground is wet and dry after it (Lagarde 2012)
constexpr float COLD_FRONT = -12.0f;     // degrees; enough for snow in the lowland of a cool world
constexpr float CHILL_RATE = 0.8f, WARM_RATE = 0.25f; // degrees a second: the front comes fast, warmth creeps back
constexpr float FREEZING = 0.5f, FREEZING_SLACK = 1.0f; // rain below it is snow; the slack keeps a border from flickering
constexpr float FLOOD_SPAN = 0.38f;      // share of flat ground under water after a long rain (terrain.gdshader)
constexpr int HOLLOWS = 256;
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
    ClassDB::bind_method(D_METHOD("get_flood"), &VividWeather::get_flood);
    ClassDB::bind_method(D_METHOD("set_flood", "p_v"), &VividWeather::set_flood);
    ClassDB::bind_method(D_METHOD("get_temperature"), &VividWeather::get_temperature);
    ClassDB::bind_method(D_METHOD("get_humidity"), &VividWeather::get_humidity);
    ClassDB::bind_method(D_METHOD("puddle_at", "p_position"), &VividWeather::puddle_at);
    ClassDB::bind_method(D_METHOD("force_now", "p_kind"), &VividWeather::force_now);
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

int VividWeather::fall_at(int p_front, float p_temperature, float p_humidity, float p_luck, int p_now) {
    if (p_front == CLEAR) return CLEAR;
    if (p_luck > 0.25f + p_humidity) return CLEAR; // three of four fronts pass a desert by, none a marsh
    const float edge = FREEZING + (p_now == SNOW ? FREEZING_SLACK : (p_now == RAIN ? -FREEZING_SLACK : 0.0f));
    return p_temperature < edge ? SNOW : RAIN;
}

float VividWeather::puddle_at(const Vector3 &p_position) const {
    if (flood <= 0.0f || hollows.is_empty()) return 0.0f;
    const VividTerrainManager *terrain = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
    if (!terrain) return 0.0f;
    const float dx = terrain->ground_height(p_position.x + 1.0f, p_position.z) - terrain->ground_height(p_position.x - 1.0f, p_position.z);
    const float dz = terrain->ground_height(p_position.x, p_position.z + 1.0f) - terrain->ground_height(p_position.x, p_position.z - 1.0f);
    const float up = 1.0f / std::sqrt(1.0f + 0.25f * (dx * dx + dz * dz));
    auto tap = [&](float p_span) {
        const int x = (int)std::floor(p_position.x / p_span * HOLLOWS) & (HOLLOWS - 1);
        const int z = (int)std::floor(p_position.z / p_span * HOLLOWS) & (HOLLOWS - 1);
        return (float)hollows[(int64_t)z * HOLLOWS + x] / 255.0f;
    };
    const float hollow = 0.65f * tap(31.0f) + 0.35f * tap(9.3f);
    return CLAMP((flood * FLOOD_SPAN * (float)Math::smoothstep(0.975, 0.995, (double)up) - hollow) / 0.12f, 0.0f, 1.0f);
}

void VividWeather::force_now(int p_kind) {
    set_forced(p_kind);
    if (forced < 0) return; // back to the clock: from here on it changes at its own pace
    if (kind != forced) emit_signal("weather_changed", forced);
    kind = forced;
    falling = kind == CLEAR ? 0.0f : 1.0f;
    wetness = snow_cover = falling;
    flood = kind == RAIN ? 1.0f : 0.0f;
    chill = kind == SNOW ? -100.0f : 0.0f; // _process holds it to what snow here needs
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
    const TypedArray<Node> suns = get_tree()->get_root()->find_children("*", "DirectionalLight3D", true, false);
    if (!suns.is_empty()) {
        const DirectionalLight3D *sun = Object::cast_to<DirectionalLight3D>(suns[0]);
        sun_id = sun->get_instance_id();
        sun_energy = sun->get_param(Light3D::PARAM_ENERGY);
    }
    const Ref<Image> picture = bake_hollows(HOLLOWS);
    hollows = picture->get_data(); // the first mip is first
    hollows_texture = ImageTexture::create_from_image(picture);
    const Ref<Environment> env = get_world_3d()->get_environment();
    if (env.is_valid()) {
        fog_begin = env->get_fog_depth_begin();
        fog_end = env->get_fog_depth_end();
        fog_color = env->get_fog_light_color();
        fog_sky = env->get_fog_sky_affect();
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

    const Vector3 eye = camera->get_global_position();
    const Ref<VividBiomeData> biome = terrain->get_biome_data();
    if (biome.is_null()) return;

    // CLIMATE: the front brings its own cold, the place decides what falls out of it.
    const vivid_landform::Climate here = biome->climate_at(eye.x, eye.z, terrain->ground_height(eye.x, eye.z));
    const int front = forced >= 0 ? forced : kind_at(terrain->get_seed(), terrain->get_world_time(), slot_seconds, rain_share, snow_share);
    float cold = front == SNOW ? COLD_FRONT : 0.0f;
    if (forced == SNOW) cold = MIN(cold, -4.0f - here.temperature); // asked for: whatever the place is like
    if (forced == RAIN) cold = MAX(0.0f, 4.0f - here.temperature);
    chill = Math::move_toward(MAX(chill, MIN(cold, COLD_FRONT * 3.0f)), cold, dt * (cold < chill ? CHILL_RATE : WARM_RATE));
    if (forced > CLEAR) chill = cold;
    temperature = here.temperature + chill;
    humidity = here.humidity;
    const uint32_t slot = (uint32_t)(int64_t)(terrain->get_world_time() / slot_seconds);
    const float luck = (float)((slot * 2654435769u + (uint32_t)terrain->get_seed() * 40503u) >> 8) / 16777216.0f;
    const int target = forced >= 0 ? forced : fall_at(front, temperature, humidity, luck, kind);

    // One kind fades out before the next one starts, so rain never turns to snow mid-air.
    const bool same = target == kind;
    falling = Math::move_toward(falling, same && kind != CLEAR ? 1.0f : 0.0f, dt / CHANGE_SECONDS);
    if (!same && falling <= 0.0f) {
        kind = target;
        emit_signal("weather_changed", kind);
        VIVID_LOG("[WEATHER] ", get_kind_name(), " at world time ", terrain->get_world_time(), ", ", temperature, " degrees, humidity ", humidity);
    }

    const float raining = kind == RAIN ? falling : 0.0f, snowing = kind == SNOW ? falling : 0.0f;
    // Whatever falls here, it falls as snow over the cold ground in sight and as rain over the warm:
    // both kinds of cover grow, terrain.gdshader shows each where the temperature lets it lie.
    if (falling > 0.0f) snow_cover = MIN(1.0f, snow_cover + falling * dt / SNOW_UP);
    else snow_cover = MAX(0.0f, snow_cover - dt / SNOW_DOWN);
    // Thawing snow wets the ground as well.
    const float wet_target = MAX(falling, falling <= 0.0f && snow_cover > 0.0f ? 0.5f : 0.0f);
    wetness = Math::move_toward(wetness, wet_target, dt / (wet_target > wetness ? WET_UP : WET_DOWN));
    if (raining > 0.0f) flood = MIN(1.0f, flood + raining * dt / FLOOD_UP);
    else if (temperature > 0.0f) flood = MAX(0.0f, flood - dt / FLOOD_DOWN); // frozen puddles stay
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
    if (falling > 0.0f) snow_epoch += (now - snow_epoch) * MIN(1.0, (double)(falling * dt * 3.0f / BURY_SECONDS));
    terrain->set_ground_parameter("snow_epoch", snow_epoch);
    terrain->set_ground_parameter("wetness", wetness);
    terrain->set_ground_parameter("snow_cover", snow_cover);
    terrain->set_ground_parameter("flood", flood);
    terrain->set_ground_parameter("raining", raining);
    const float base = biome->climate_base(eye.x, eye.z);
    // Slow things in steps: every new value is a write into every copy of the ground material.
    terrain->set_ground_parameter("air_temperature", Math::snapped(base + chill, 0.05f));
    terrain->set_ground_parameter("snow_level", Math::snapped(CLAMP(vivid_landform::snow_line(base), 12.0f, 90.0f), 0.25f));
    parameter_timer -= (float)delta;
    if (parameter_timer <= 0.0f) { // copies of the material appear later than we do
        parameter_timer = 1.0f;
        terrain->set_ground_parameter("hollows", hollows_texture);
    }
    if (terrain->water) terrain->water->set_flood(flood, raining);
    if (VividGroundTraces *traces = Object::cast_to<VividGroundTraces>(get_tree()->get_first_node_in_group("ground_traces")))
        traces->set_fade_seconds(150.0f - 100.0f * falling);

    // Particles live in a box around the camera; nothing is simulated elsewhere.
    set_global_position(eye + Vector3(0.0f, 11.0f, 0.0f));
    if (falling > 0.0f) _update_roof(eye, delta);
    if (warm_up > 0.0f) warm_up -= (float)delta;
    for (GPUParticles3D *p : { rain, snow }) {
        const float ratio = MAX((p == rain ? raining : snowing) * open_sky, warm_up > 0.0f ? 0.03f : 0.0f);
        p->set_visible(!submerged);
        p->set_emitting(ratio > 0.02f);
        if (ratio > 0.02f) p->set_amount_ratio(ratio);
    }

    if (DirectionalLight3D *sun = Object::cast_to<DirectionalLight3D>(ObjectDB::get_instance(sun_id)))
        sun->set_param(Light3D::PARAM_ENERGY, sun_energy * Math::lerp(1.0f, SUN_IN_FALL, falling));
    _update_air(eye);
}

// Everything that decides how far one sees: the one owner of the scene's fog.
void VividWeather::_update_air(const Vector3 &p_eye) {
    const Ref<Environment> env = get_world_3d()->get_environment();
    if (env.is_null() || fog_end <= 0.0f) return;
    const VividTerrainManager *terrain = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
    const VividWater::State water = terrain && terrain->water ? terrain->water->at(p_eye) : VividWater::State();
    if (water.in) {
        // Under water light dies out over a few metres, and what is left has the water's colour.
        const Color tint = water.tint;
        env->set_fog_depth_begin(0.0f);
        env->set_fog_depth_end(5.0f + 26.0f * tint.a);
        env->set_fog_light_color(Color(tint.r * 1.5f, tint.g * 1.5f, tint.b * 1.5f));
        env->set_fog_sky_affect(1.0f);
        submerged = true;
        return;
    }
    if (submerged) {
        submerged = false;
        env->set_fog_light_color(fog_color);
        env->set_fog_sky_affect(fog_sky);
    }
    const float k = Math::lerp(1.0f, FOG_IN_FALL, falling);
    env->set_fog_depth_begin(fog_begin * k * k);
    env->set_fog_depth_end(fog_end * k);
}
