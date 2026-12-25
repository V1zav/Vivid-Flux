#ifndef VIVID_WATER_H
#define VIVID_WATER_H

#include "../../data/resources/vivid_hydrology.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/audio_stream_player3d.hpp>
#include <godot_cpp/classes/gpu_particles3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace godot {

class VividTerrainManager;

// WATER: the visible and the tangible side of vivid_hydrology. One mesh per 1280 m domain, built on
// a worker ahead of the player, so nothing here costs the main thread more than an upload. Made by
// VividTerrainManager as its child; found by group "water".
//   at()      what a body at a point is in: gameplay asks this and never the mesh
//   splash()  rings on the surface and drops in the air
class VividWater : public Node3D {
    GDCLASS(VividWater, Node3D)

public:
    struct State {
        bool in = false;        // the point is under water
        bool near = false;      // there is water at this place, over or under the point
        float level = 0.0f;     // height of the surface
        float depth = 0.0f;     // from the surface down to the ground
        Vector3 flow;           // m/s
        float rough = 0.0f, warmth = 10.0f;
        Color tint;
    };

private:
    struct Mailbox;
    struct Task;
    struct Carved;
    struct SoundTask;
    struct Basin { // a domain on screen
        int ix = 0, iz = 0;
        bool ready = false;
        MeshInstance3D *mesh = nullptr; // null when it is dry
        std::shared_ptr<const vivid_hydrology::Domain> now; // WATER-SETTLES: over cut land; null = as generated
        bool busy = false;              // a worker has it
        std::map<std::pair<int, int>, std::shared_ptr<Carved>> land; // KNOWN-LAND: edited chunks in it
        std::vector<vivid_hydrology::Held> given; // read from the save and on the way to `now`
        float stale = -1.0f;            // seconds since the land in it was cut; < 0: nothing new
        double born = 0.0;              // world time when `now` came on screen; its water moves until born + settles_in
        // REWIND: a state and its water are functions of time, so an earlier one only has to be shown.
        struct Past { double born; std::shared_ptr<const vivid_hydrology::Domain> now; Ref<ArrayMesh> look; };
        std::vector<Past> past;         // states before this one, oldest first
        bool back = false;              // a rewind shows it
        double head = 0.0;              // the moment shown then
        double phase = 0.0;             // seconds its ripples are behind the clock, after rewinds
        std::vector<vivid_hydrology::Held> aside; // pits outside the land that goes back: they keep what they have
        double came_by = 1e300;         // after a rewind: water that came later than this is gone
        double was_from = -1e300, was_to = 0.0; // the last rewind: from then on it is as at was_to
    };

    VividTerrainManager *terrain = nullptr; // the parent
    std::shared_ptr<Mailbox> mail;          // workers answer here; outlives whoever dies first
    const vivid_hydrology::Map *map = nullptr; // compared, never read: another one means another world
    std::vector<Basin> basins;
    int in_flight = 0, waited = 0;
    float look_timer = 0.0f, mist_timer = 0.0f;
    Ref<ShaderMaterial> material;
    float flood = 0.0f; // 0..1, how far the rain has raised the water

    struct Ring { Vector2 at; float born, power; };
    std::vector<Ring> rings;
    bool rings_dirty = false;
    static constexpr int MISTS = 5;
    GPUParticles3D *mist[MISTS] = {};
    GPUParticles3D *spray = nullptr;
    enum { BROOK = 0, RIVER, FALL, SOURCES }; // of vivid_water_sound
    struct SoundSource { AudioStreamPlayer3D *player = nullptr; Vector3 at; float loud = 0.0f, want = 0.0f; };
    SoundSource sources[SOURCES]; // each at the place one hears it best from
    int next_source = 0;   // still to be made
    bool muffled = false; // the ears are under water

    static void _work(void *p_userdata);
    static void _bake_sound(void *p_userdata);
    void _forget();
    void _look_around(const Vector3 &p_eye);
    void _dispatch(Basin &p_basin);
    const vivid_hydrology::Domain &_domain(const Basin &p_basin) const { return p_basin.now ? *p_basin.now : map->domain(p_basin.ix, p_basin.iz); }
    float _since(const Basin &p_basin) const;
    const Basin *_basin_at(float p_x, float p_z) const;
    void _apply_one();
    // Water in closed pits cannot be told from the land: it is kept with the world (water.json). Here is what
    // no domain on screen has yet.
    std::vector<std::pair<std::pair<int, int>, vivid_hydrology::Held>> held;
    int held_seed = 0;
    void _tell_time(const Basin &p_basin) const;
    static constexpr size_t PAST_STATES = 8; // of one basin; an older moment is worked out from the land
    void _apply_sound();
    void _update_mist(const Vector3 &p_eye);
    void _listen(const Vector3 &p_ear);
    void _speak(const Vector3 &p_ear, float p_delta);
    GPUParticles3D *_make_drops(int p_amount, float p_life, float p_size, float p_alpha, bool p_once);

protected:
    static void _bind_methods();

public:
    VividWater();
    ~VividWater();
    void init(VividTerrainManager *p_terrain) { terrain = p_terrain; }
    void _ready() override;
    void _process(double delta) override;
    void _exit_tree() override;

    State at(const Vector3 &p_position) const;
    // The nearest fall within reach: the middle of its foot and how high it is.
    bool nearest_fall(const Vector3 &p_position, float p_reach, Vector3 &r_at, float &r_drop) const;
    void splash(const Vector3 &p_position, float p_power); // 0.1 a step .. 1 a body .. 5 a rock
    void edited(const Vector2i &p_chunk); // the land there was cut
    void load_held(); // of the world that is on now; saved with its clock
    void save_held();
    // VividRewind: the basins of these chunks show their past until end_back.
    void begin_back(const std::vector<Vector2i> &p_chunks);
    void show_back(double p_head);
    void end_back(double p_time);
    void set_flood(float p_flood, float p_raining);        // VividWeather
    float get_stage() const;

    Dictionary state_at(const Vector3 &p_position) const; // the same for GDScript: tests, HUD
    Dictionary landmarks(const Vector3 &p_position) const; // falls, lakes and rivers of the domain around a point
};

} // namespace godot

#endif // VIVID_WATER_H
