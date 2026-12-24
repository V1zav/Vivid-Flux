#ifndef VIVID_WEATHER_H
#define VIVID_WEATHER_H

#include <godot_cpp/classes/gpu_particles3d.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/node3d.hpp>

namespace godot {

class VividTerrainManager;

// WEATHER: fronts come by the clock, what they bring depends on the place (CLIMATE).
// The front is a pure function of (world seed, world clock): a run replays the same sky, rewinding
// the clock rewinds it. Over a point it falls as rain or as snow by the temperature there, and dry
// lands let part of the fronts pass without a drop: vivid_landform::climate_at gives both.
// What stays accumulates here for the whole world — wetness, snow cover, the flood that fills the
// puddles — and terrain.gdshader shows it by the temperature of each pixel, so while it rains in a
// valley the mountains over it turn white. Gameplay asks at the player (get_wetness / get_snow_cover)
// or anywhere (puddle_at). Found by group "weather".
class VividWeather : public Node3D {
    GDCLASS(VividWeather, Node3D)

public:
    enum Kind { CLEAR = 0, RAIN = 1, SNOW = 2, KIND_COUNT = 3 };

private:
    float slot_seconds = 180.0f; // length of one spell of weather
    float rain_share = 0.25f, snow_share = 0.2f; // warm fronts, cold ones
    int forced = -1;             // >= 0: this kind, whatever the clock says (debug, events)
    int kind = CLEAR;
    float falling = 0.0f;        // 0..1, how hard it falls right now
    float wetness = 0.0f, snow_cover = 0.0f; // where it is warm, where it is cold
    float flood = 0.0f;          // 0..1, how full the hollows are; dries last
    float chill = 0.0f;          // degrees the front over us takes away
    float temperature = 10.0f, humidity = 0.5f; // at the camera, front included
    float parameter_timer = 0.0f;
    PackedByteArray hollows;     // the picture terrain.gdshader fills with rain (bake_hollows)
    Ref<ImageTexture> hollows_texture;
    bool submerged = false;
    uint64_t sun_id = 0;         // the scene's DirectionalLight3D; clouds dim it
    float sun_energy = 1.0f;
    Color fog_color;
    float fog_sky = 0.0f;
    double snow_epoch = -1.0;    // cuts older than this world time are snowed over; < 0: not known yet
    float open_sky = 1.0f;       // 0 under a roof: nothing falls in a cave
    float roof_timer = 0.0f;
    float warm_up = 0.5f;        // both effects run faintly at start: their shaders compile while loading
    float fog_begin = 0.0f, fog_end = 0.0f; // the scene's own fog, restored in clear weather
    GPUParticles3D *rain = nullptr, *snow = nullptr;

    GPUParticles3D *_make_fall(bool p_snow);
    void _update_roof(const Vector3 &p_eye, double delta);
    void _update_air(const Vector3 &p_eye);

protected:
    static void _bind_methods();

public:
    void _ready() override;
    void _process(double delta) override;

    // Pure schedule, no node state (tests).
    // RAIN is a warm front here, SNOW a cold one.
    static int kind_at(int p_seed, double p_time, float p_slot, float p_rain, float p_snow);
    // What a front brings to a place. p_luck 0..1 is the front's own, p_now what falls there already.
    static int fall_at(int p_front, float p_temperature, float p_humidity, float p_luck, int p_now);

    void set_forced(int p_kind) { forced = p_kind >= KIND_COUNT ? -1 : p_kind; }
    int get_forced() const { return forced; }
    // The forced kind at once, on the ground as well: no build-up, no thaw (debug key).
    void force_now(int p_kind);
    int get_kind() const { return kind; }
    String get_kind_name() const;
    float get_wetness() const { return temperature > 0.0f ? wetness : 0.0f; }
    float get_snow_cover() const { return temperature < 1.5f ? snow_cover : 0.0f; }
    float get_flood() const { return flood; }
    void set_flood(float p_v) { flood = CLAMP(p_v, 0.0f, 1.0f); }
    float get_temperature() const { return temperature; }
    float get_humidity() const { return humidity; }
    // 0..1, how deep a rain puddle is here; the same rule as in terrain.gdshader. Main thread.
    float puddle_at(const Vector3 &p_position) const;
    void set_wetness(float p_v) { wetness = CLAMP(p_v, 0.0f, 1.0f); }
    void set_snow_cover(float p_v) { snow_cover = CLAMP(p_v, 0.0f, 1.0f); }
    void set_slot_seconds(float p_v) { slot_seconds = MAX(10.0f, p_v); }
    float get_slot_seconds() const { return slot_seconds; }
    void set_rain_share(float p_v) { rain_share = CLAMP(p_v, 0.0f, 1.0f); }
    float get_rain_share() const { return rain_share; }
    void set_snow_share(float p_v) { snow_share = CLAMP(p_v, 0.0f, 1.0f); }
    float get_snow_share() const { return snow_share; }
};

} // namespace godot

#endif // VIVID_WEATHER_H
