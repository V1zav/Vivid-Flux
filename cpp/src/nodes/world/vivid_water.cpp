#include "vivid_water.h"
#include "vivid_water_mesh.h"
#include "vivid_water_sound.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_audio.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/gradient.hpp>
#include <godot_cpp/classes/gradient_texture1_d.hpp>
#include <godot_cpp/classes/gradient_texture2d.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/particle_process_material.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

using namespace godot;

namespace {
constexpr float SEE = 950.0f;      // the far shell ends there
constexpr float KEEP = 1500.0f;    // a mesh farther than this is dropped
constexpr int AT_ONCE = 2;         // domains in work
constexpr float SETTLE_PAUSE = 0.12f; // s without a new cut before the water is worked out again
constexpr double JUST_CUT = 3.0;      // s; water runs after such a cut, an older one it has long filled
constexpr float STAGE_MAX = 0.24f; // how much a long rain raises the water; less than the bank (BANK)
constexpr float RING_LIFE = 4.0f;
constexpr float CLOCK_WRAP = 3600.0f; // the shader's clock stays small enough for its floats
constexpr float MIST_REACH = 170.0f, MIST_DROP = 2.8f;
constexpr float STEAM_FROM = 30.0f; // degrees; lakes on hot basalt

float distance_to_domain(const Vector3 &p, int ix, int iz) {
    const float half = 0.5f * vivid_hydrology::SIZE;
    const float dx = MAX(0.0f, std::fabs(p.x - ix * vivid_hydrology::SIZE) - half);
    const float dz = MAX(0.0f, std::fabs(p.z - iz * vivid_hydrology::SIZE) - half);
    return std::sqrt(dx * dx + dz * dz);
}
} // namespace

struct VividWater::Mailbox {
    struct Letter { const vivid_hydrology::Map *map; int ix, iz; Ref<ArrayMesh> mesh; std::shared_ptr<const vivid_hydrology::Domain> now; };
    std::mutex mutex;
    std::vector<Letter> letters;
    std::vector<std::pair<int, std::vector<int16_t>>> waves; // the sounds, once
};

struct VividWater::SoundTask {
    uint64_t manager_id = 0;
    int source = 0;
    std::shared_ptr<Mailbox> mail;
};

// An edited chunk as the water knows it: own copy of the edits, and the heights a worker has worked out so far.
// One worker at a time has it (Basin::busy); a changed chunk gets a new one.
struct VividWater::Carved {
    std::weak_ptr<VividVoxelEdits> from;
    uint32_t revision = 0;
    VividVoxelEdits edits;
    std::vector<uint8_t> touched;
    std::vector<float> natural, now; // NaN: not asked yet
};

struct VividWater::Task {
    uint64_t manager_id = 0;
    Ref<VividBiomeData> biome; // keeps the map alive
    const vivid_hydrology::Map *map = nullptr;
    int ix = 0, iz = 0;
    int chunk_size = 32;
    std::shared_ptr<const vivid_hydrology::Domain> was; // on screen now, `since` seconds after its change
    bool moves = false; // the change is seen happening
    float since = 1e9f;
    double clock = 0.0, came_by = 1e300; // Held::at
    std::map<std::pair<int, int>, std::shared_ptr<Carved>> land; // edited chunks
    std::vector<vivid_hydrology::Held> held; // in closed pits, from the save
    std::shared_ptr<Mailbox> mail;
};

VividWater::VividWater() : mail(std::make_shared<Mailbox>()) {}
VividWater::~VividWater() = default;

void VividWater::_bind_methods() {
    ClassDB::bind_method(D_METHOD("state_at", "p_position"), &VividWater::state_at);
    ClassDB::bind_method(D_METHOD("splash", "p_position", "p_power"), &VividWater::splash);
    ClassDB::bind_method(D_METHOD("get_stage"), &VividWater::get_stage);
    ClassDB::bind_method(D_METHOD("landmarks", "p_position"), &VividWater::landmarks);
}

void VividWater::_ready() {
    add_to_group("water");
    const Ref<Shader> shader = ResourceLoader::get_singleton()->load("res://resources/shaders/water.gdshader");
    if (shader.is_null()) { VIVID_ERR("[WATER] res://resources/shaders/water.gdshader is missing"); return; }
    material.instantiate();
    material->set_shader(shader);
    material->set_shader_parameter("ripples", ImageTexture::create_from_image(bake_ripples(256)));
    material->set_render_priority(-1); // before rain, sparks and spells: they are in front of it or in it
    for (GPUParticles3D *&m : mist) m = _make_drops(70, 2.6f, 3.2f, 0.10f, false);
    spray = _make_drops(48, 0.8f, 0.16f, 0.65f, true);
    for (int k = 0; k < SOURCES; k++) {
        sources[k].player = memnew(AudioStreamPlayer3D);
        sources[k].player->set_bus(vivid_audio::AMBIENCE);
        sources[k].player->set_attenuation_model(AudioStreamPlayer3D::ATTENUATION_DISABLED);
        sources[k].player->set_attenuation_filter_db(0.0f);
        add_child(sources[k].player);
    }
}

void VividWater::_exit_tree() {
    if (muffled) vivid_audio::set_muffled(false); // the bus outlives the world
    muffled = false;
}

void VividWater::_bake_sound(void *p_userdata) {
    SoundTask *t = static_cast<SoundTask *>(p_userdata);
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (mgr && !mgr->shutting_down.load()) {
        static const vivid_water_sound::Kind KIND[SOURCES] = { vivid_water_sound::BROOK, vivid_water_sound::RIVER, vivid_water_sound::FALL };
        const uint64_t t0 = vivid_prof::now_usec();
        const std::vector<int16_t> wave = vivid_water_sound::bake(7.0f + 1.3f * t->source, KIND[t->source], 1 + t->source);
        vivid_log::write_fmt(vivid_log::LEVEL_INFO, "[WATER] sound %d made in %.0f ms on a worker", t->source, (double)(vivid_prof::now_usec() - t0) / 1000.0);
        std::lock_guard<std::mutex> lock(t->mail->mutex);
        t->mail->waves.push_back({ t->source, wave });
    }
    memdelete(t);
    if (mgr) mgr->jobs.background_in_flight.fetch_sub(1);
}

GPUParticles3D *VividWater::_make_drops(int p_amount, float p_life, float p_size, float p_alpha, bool p_once) {
    Ref<ParticleProcessMaterial> move;
    move.instantiate();
    move->set_emission_shape(ParticleProcessMaterial::EMISSION_SHAPE_BOX);
    move->set_direction(Vector3(0, 1, 0));
    move->set_spread(p_once ? 38.0f : 60.0f);
    move->set_param_min(ParticleProcessMaterial::PARAM_INITIAL_LINEAR_VELOCITY, p_once ? 2.0f : 0.8f);
    move->set_param_max(ParticleProcessMaterial::PARAM_INITIAL_LINEAR_VELOCITY, p_once ? 5.5f : 2.6f);
    move->set_param_min(ParticleProcessMaterial::PARAM_SCALE, 0.5f);
    move->set_param_max(ParticleProcessMaterial::PARAM_SCALE, 1.3f);
    const float pull = (float)ProjectSettings::get_singleton()->get_setting("physics/3d/default_gravity");
    move->set_gravity(Vector3(0, p_once ? -pull : -0.35f, 0));

    Ref<Gradient> soft;
    soft.instantiate();
    soft->set_color(0, Color(1, 1, 1, 1));
    soft->set_color(1, Color(1, 1, 1, 0));
    Ref<GradientTexture2D> puff;
    puff.instantiate();
    puff->set_gradient(soft);
    puff->set_fill(GradientTexture2D::FILL_RADIAL);
    puff->set_fill_from(Vector2(0.5f, 0.5f));
    puff->set_fill_to(Vector2(0.5f, 0.0f));
    puff->set_width(32);
    puff->set_height(32);
    Ref<Gradient> life; // in and out, or every puff would pop
    life.instantiate();
    life->set_color(0, Color(1, 1, 1, p_once ? 1.0f : 0.0f));
    life->set_color(1, Color(1, 1, 1, 0));
    if (!p_once) life->add_point(0.25f, Color(1, 1, 1, 1));
    Ref<GradientTexture1D> ramp;
    ramp.instantiate();
    ramp->set_gradient(life);
    move->set_color_ramp(ramp);

    Ref<StandardMaterial3D> look;
    look.instantiate();
    look->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
    look->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
    look->set_billboard_mode(BaseMaterial3D::BILLBOARD_PARTICLES);
    look->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
    look->set_albedo(Color(0.80f, 0.86f, 0.90f, p_alpha));
    look->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, puff);
    Ref<QuadMesh> quad;
    quad.instantiate();
    quad->set_size(Vector2(p_size, p_size));
    quad->set_material(look);

    GPUParticles3D *p = memnew(GPUParticles3D);
    p->set_amount(p_amount);
    p->set_lifetime(p_life);
    p->set_use_local_coordinates(false);
    p->set_process_material(move);
    p->set_draw_pass_mesh(0, quad);
    p->set_visibility_aabb(AABB(Vector3(-20, -10, -20), Vector3(40, 30, 40)));
    p->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
    p->set_one_shot(p_once);
    if (p_once) p->set_explosiveness_ratio(0.9f);
    p->set_emitting(false);
    add_child(p);
    return p;
}

// ===== Meshes =====

void VividWater::_work(void *p_userdata) {
    Task *t = static_cast<Task *>(p_userdata);
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (!mgr) { memdelete(t); return; } // only after the barrier drained; see VividVoxelJobs
    if (!mgr->shutting_down.load()) {
        const uint64_t t0 = vivid_prof::now_usec();
        const bool had = t->map->has(t->ix, t->iz);
        const vivid_hydrology::Domain &d = t->map->domain(t->ix, t->iz);
        std::shared_ptr<vivid_hydrology::Domain> now;
        if (!t->land.empty()) {
            // Both questions come one after the other for the same point: the land is worked out once.
            struct { float x = 1e30f, z = 0.0f, natural = 0.0f, now = 0.0f; } last;
            const int side = t->chunk_size + 1;
            // KNOWN-LAND: a dug world is tens of thousands of cut columns, and a new blow changes a few of them. What
            // is known of a chunk stays with it until its next edit; in between nothing is worked out twice.
            const auto land_at = [t, side](float x, float z, int &r_at) -> Carved * {
                const std::pair<int, int> c((int)std::floor(x / (float)t->chunk_size), (int)std::floor(z / (float)t->chunk_size));
                const auto it = t->land.find(c);
                if (it == t->land.end()) return nullptr;
                Carved &l = *it->second;
                const int x0 = c.first * t->chunk_size, z0 = c.second * t->chunk_size;
                if (l.touched.empty()) {
                    l.touched = l.edits.touched_columns(x0, z0, side);
                    l.natural.assign((size_t)side * side, NAN);
                    l.now.assign((size_t)side * side, NAN);
                }
                const int i = (int)std::floor(x) - x0, k = (int)std::floor(z) - z0;
                r_at = x == std::floor(x) && z == std::floor(z) ? k * side + i : -1; // -1: between the columns
                if (r_at >= 0) return l.touched[(size_t)r_at] ? &l : nullptr;
                for (const int v : { k, (int)std::ceil(z) - z0 }) for (const int u : { i, (int)std::ceil(x) - x0 })
                    if (l.touched[(size_t)v * side + u]) return &l;
                return nullptr;
            };
            const auto ask = [t, &last, &land_at](float x, float z) {
                if (last.x == x && last.z == z) return;
                last.x = x; last.z = z;
                int at = -1;
                Carved *l = land_at(x, z, at);
                if (l && at >= 0 && !std::isnan(l->now[(size_t)at])) {
                    last.natural = l->natural[(size_t)at];
                    last.now = l->now[(size_t)at];
                    return;
                }
                last.natural = last.now = t->biome->calculate_height(x, z);
                if (!l) return;
                last.now = l->edits.carve_height(x, z, last.natural);
                if (at >= 0) { l->natural[(size_t)at] = last.natural; l->now[(size_t)at] = last.now; }
            };
            const auto cut = [&last, &ask, &land_at](float x, float z) {
                int at = -1;
                if (!land_at(x, z, at)) return 0.0f;
                ask(x, z);
                return last.natural - last.now;
            };
            std::vector<vivid_hydrology::Changed> boxes;
            const float cs = (float)t->chunk_size;
            for (const auto &[c, e] : t->land) boxes.push_back({ c.first * cs, c.second * cs, (c.first + 1) * cs, (c.second + 1) * cs });
            std::vector<vivid_hydrology::Held> held = t->held;
            if (t->was) for (const vivid_hydrology::Held &h : t->was->held(t->since)) if (h.at <= t->came_by) held.push_back(h);
            now = d.settled([&last, &ask](float x, float z) { ask(x, z); return last.now; }, cut,
                            t->moves ? (t->was ? t->was.get() : &d) : nullptr, t->since, held, boxes);
        }
        if (now) for (vivid_hydrology::Pool &p : now->pools) {
            if (p.at >= 0.0) continue;
            p.at = t->clock;
            if (t->was) for (const vivid_hydrology::Pool &q : t->was->pools) if (q.at >= 0.0 && q.at <= t->came_by && q.has(p.x, p.z)) p.at = MIN(p.at, q.at);
        }
        const Ref<ArrayMesh> mesh = build_water_mesh(now ? *now : d);
        vivid_log::write_fmt(vivid_log::LEVEL_INFO,
                             "[WATER] domain (%d, %d): %d rivers, %d lakes, %d falls%s; net %.0f ms%s, with the mesh %.0f ms on a worker",
                             t->ix, t->iz, (int)d.chain_end.size(), (int)d.lakes.size(), (int)(now ? *now : d).falls.size(), now ? ", settled over cut land" : "", (double)d.build_ms,
                             had ? " (earlier)" : "", (double)(vivid_prof::now_usec() - t0) / 1000.0);
        std::lock_guard<std::mutex> lock(t->mail->mutex);
        t->mail->letters.push_back({ t->map, t->ix, t->iz, mesh, now });
    }
    memdelete(t); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

void VividWater::_forget() {
    for (Basin &b : basins) if (b.mesh) b.mesh->queue_free();
    basins.clear();
    rings.clear();
    rings_dirty = true;
}

void VividWater::_look_around(const Vector3 &p_eye) {
    for (size_t i = basins.size(); i-- > 0;) {
        if (basins[i].busy || distance_to_domain(p_eye, basins[i].ix, basins[i].iz) < KEEP) continue;
        const Basin &b = basins[i];
        for (const vivid_hydrology::Held &h : b.given) held.push_back({ { b.ix, b.iz }, h });
        if (b.now) for (const vivid_hydrology::Held &h : b.now->held(_since(b))) held.push_back({ { b.ix, b.iz }, h });
        if (basins[i].mesh) basins[i].mesh->queue_free();
        basins.erase(basins.begin() + (ptrdiff_t)i);
    }
    while (in_flight < AT_ONCE) {
        const int cx = vivid_hydrology::Map::index(p_eye.x), cz = vivid_hydrology::Map::index(p_eye.z);
        Basin best;
        float nearest = SEE;
        for (int iz = cz - 1; iz <= cz + 1; iz++) {
            for (int ix = cx - 1; ix <= cx + 1; ix++) {
                const float far = distance_to_domain(p_eye, ix, iz);
                if (far >= nearest) continue;
                bool known = false;
                for (const Basin &b : basins) known |= b.ix == ix && b.iz == iz;
                if (known) continue;
                nearest = far;
                best.ix = ix; best.iz = iz;
            }
        }
        if (nearest >= SEE) return;
        basins.push_back(best);
        _dispatch(basins.back());
    }
}

void VividWater::_dispatch(Basin &p_basin) {
    p_basin.busy = true;
    p_basin.stale = -1.0f;
    Task *t = memnew(Task);
    t->manager_id = terrain->get_instance_id();
    t->biome = terrain->get_biome_data();
    t->map = map;
    t->ix = p_basin.ix; t->iz = p_basin.iz;
    t->chunk_size = terrain->chunk_size;
    t->mail = mail;
    for (const Vector2i &c : terrain->persistence.edited_chunks_of(terrain->get_seed())) {
        const float x = (c.x + 0.5f) * t->chunk_size, z = (c.y + 0.5f) * t->chunk_size;
        if (vivid_hydrology::Map::index(x) != t->ix || vivid_hydrology::Map::index(z) != t->iz) continue; // a border is dry
        const std::shared_ptr<VividVoxelEdits> e = terrain->persistence.loaded_edits_of(terrain->get_seed(), c);
        if (!e || e->is_empty()) continue; // one not read yet says so when it is (edited)
        std::shared_ptr<Carved> &land = p_basin.land[{ c.x, c.y }];
        if (!land || land->from.lock() != e || land->revision != e->revision()) {
            land = std::make_shared<Carved>();
            land->from = e;
            land->revision = e->revision();
            land->edits.copy_from(*e);
        }
        t->land[{ c.x, c.y }] = land;
    }
    { // water of closed pits out of the save, as soon as all the land around them is read
        const HashSet<Vector2i> &on_disk = terrain->persistence.edited_chunks_of(terrain->get_seed());
        for (size_t i = held.size(); i-- > 0;) {
            const auto &[where, h] = held[i];
            if (where != std::pair<int, int>{ p_basin.ix, p_basin.iz }) continue;
            const Vector2i at((int)std::floor(h.x / t->chunk_size), (int)std::floor(h.z / t->chunk_size));
            bool read = true;
            for (int z = -1; z <= 1; z++) for (int x = -1; x <= 1; x++) {
                const Vector2i c = at + Vector2i(x, z);
                read = read && (!on_disk.has(c) || terrain->persistence.loaded_edits_of(terrain->get_seed(), c));
            }
            if (!read) continue;
            p_basin.given.push_back(h);
            held.erase(held.begin() + (ptrdiff_t)i);
        }
        t->held = p_basin.given;
    }
    // The last of the movement is over, or the cut is an old one read from the disk: the end at once.
    double latest = -1e9;
    for (const auto &[c, l] : t->land) latest = MAX(latest, l->edits.latest_time());
    t->was = p_basin.now;
    t->since = _since(p_basin);
    t->clock = terrain->get_world_time();
    t->came_by = p_basin.came_by;
    p_basin.came_by = 1e300;
    // Since a rewind the clock has not run for this land: what was just cut at that moment is just cut now.
    const double now = terrain->get_world_time();
    t->moves = p_basin.ready && now - latest - (latest <= p_basin.was_to ? MAX(0.0, p_basin.was_from - p_basin.was_to) : 0.0) < JUST_CUT;
    in_flight++;
    terrain->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividWater::_work, t);
}

void VividWater::save_held() {
    if (!terrain || !terrain->save_system || held_seed != terrain->get_seed()) return;
    Array pits;
    const auto add = [&pits](const vivid_hydrology::Held &h) {
        Dictionary e;
        e["x"] = h.x; e["z"] = h.z; e["volume"] = h.volume; e["at"] = h.at;
        pits.push_back(e);
    };
    for (const auto &[where, h] : held) add(h);
    for (const Basin &b : basins) {
        for (const vivid_hydrology::Held &h : b.given) add(h);
        if (b.now) for (const vivid_hydrology::Held &h : b.now->held(_since(b))) add(h);
    }
    terrain->save_system->save_water(held_seed, pits);
}

void VividWater::load_held() {
    _forget(); // they are of the world before
    map = nullptr;
    held.clear();
    held_seed = terrain->get_seed();
    if (!terrain->save_system) return;
    const Array pits = terrain->save_system->load_water(held_seed);
    for (int64_t i = 0; i < pits.size(); i++) {
        if (pits[i].get_type() != Variant::DICTIONARY) continue;
        const Dictionary e = pits[i];
        const vivid_hydrology::Held h{ (float)(double)e.get("x", 0.0), (float)(double)e.get("z", 0.0), (float)(double)e.get("volume", 0.0), (double)e.get("at", 0.0) };
        if (std::isfinite(h.x) && std::isfinite(h.z) && h.volume > 0.0f && h.volume < 1e6f) held.push_back({ { vivid_hydrology::Map::index(h.x), vivid_hydrology::Map::index(h.z) }, h });
    }
}

void VividWater::edited(const Vector2i &p_chunk) {
    const float cs = (float)terrain->chunk_size;
    const int ix = vivid_hydrology::Map::index((p_chunk.x + 0.5f) * cs), iz = vivid_hydrology::Map::index((p_chunk.y + 0.5f) * cs);
    for (Basin &b : basins) if (b.ix == ix && b.iz == iz) b.stale = 0.0f;
}

float VividWater::_since(const Basin &p_basin) const { return (float)MAX(0.0, (p_basin.back ? p_basin.head : terrain->get_world_time()) - p_basin.born); }

void VividWater::_tell_time(const Basin &p_basin) const {
    if (!p_basin.mesh) return;
    const double behind = p_basin.phase + (p_basin.back ? p_basin.head - terrain->get_world_time() : 0.0);
    p_basin.mesh->set_instance_shader_parameter("changed_at", (float)std::fmod(p_basin.born + p_basin.phase, (double)CLOCK_WRAP));
    p_basin.mesh->set_instance_shader_parameter("phase", (float)std::fmod(behind, (double)CLOCK_WRAP));
}

// ===== Back in time (REWIND) =====

void VividWater::begin_back(const std::vector<Vector2i> &p_chunks) {
    const float cs = (float)terrain->chunk_size;
    for (Basin &b : basins) {
        b.back = b.ready && std::any_of(p_chunks.begin(), p_chunks.end(), [&](const Vector2i &c) {
            return vivid_hydrology::Map::index((c.x + 0.5f) * cs) == b.ix && vivid_hydrology::Map::index((c.y + 0.5f) * cs) == b.iz;
        });
        b.head = terrain->get_world_time();
        b.aside.clear();
        if (!b.back || !b.now) continue;
        for (const vivid_hydrology::Held &h : b.now->held(_since(b))) {
            const Vector2i c((int)std::floor(h.x / cs), (int)std::floor(h.z / cs));
            if (std::find(p_chunks.begin(), p_chunks.end(), c) == p_chunks.end()) b.aside.push_back(h);
        }
    }
}

void VividWater::show_back(double p_head) {
    for (Basin &b : basins) {
        if (!b.back) continue;
        b.head = p_head;
        bool other = false;
        while (b.born > p_head && !b.past.empty()) { // the state before this one
            const Basin::Past was = b.past.back();
            b.past.pop_back();
            b.now = was.now;
            b.born = was.born;
            if (b.mesh) b.mesh->set_mesh(was.look);
            other = true;
        }
        if (other || b.mesh) _tell_time(b);
    }
}

void VividWater::end_back(double p_time) {
    const double now = terrain->get_world_time();
    for (Basin &b : basins) {
        if (!b.back) continue;
        b.back = false;
        // It goes on from that moment by today's clock.
        b.phase += p_time - now;
        b.born = now - MAX(0.0, p_time - b.born);
        b.was_from = now;
        b.was_to = p_time;
        b.came_by = p_time;
        const auto later = [p_time](const vivid_hydrology::Held &h) { return h.at > p_time; };
        b.given.erase(std::remove_if(b.given.begin(), b.given.end(), later), b.given.end());
        b.given.insert(b.given.end(), b.aside.begin(), b.aside.end());
        b.stale = 0.0f; // the land has the last word: a state it was still working out then, or one long forgotten
        _tell_time(b);
    }
}

const VividWater::Basin *VividWater::_basin_at(float p_x, float p_z) const {
    const int ix = vivid_hydrology::Map::index(p_x), iz = vivid_hydrology::Map::index(p_z);
    for (const Basin &b : basins) if (b.ix == ix && b.iz == iz) return &b;
    return nullptr;
}

void VividWater::_apply_sound() {
    // The sounds are made one by one, and only while no land waits for a thread.
    if (next_source < SOURCES && !basins.empty() && terrain->jobs.workers_in_flight.load() == 0 && terrain->jobs.background_in_flight.load() == 0) {
        SoundTask *t = memnew(SoundTask);
        t->manager_id = terrain->get_instance_id();
        t->source = next_source++;
        t->mail = mail;
        terrain->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
        WorkerThreadPool::get_singleton()->add_native_task(&VividWater::_bake_sound, t);
    }
    std::pair<int, std::vector<int16_t>> got;
    {
        std::lock_guard<std::mutex> lock(mail->mutex);
        if (mail->waves.empty()) return;
        got = std::move(mail->waves.back());
        mail->waves.pop_back();
    }
    PackedByteArray bytes;
    bytes.resize((int64_t)(got.second.size() * sizeof(int16_t)));
    memcpy(bytes.ptrw(), got.second.data(), got.second.size() * sizeof(int16_t));
    Ref<AudioStreamWAV> loop;
    loop.instantiate();
    loop->set_format(AudioStreamWAV::FORMAT_16_BITS);
    loop->set_mix_rate(vivid_water_sound::RATE);
    loop->set_data(bytes);
    loop->set_loop_mode(AudioStreamWAV::LOOP_FORWARD);
    loop->set_loop_end((int)got.second.size());
    sources[got.first].player->set_stream(loop);
}

void VividWater::_apply_one() {
    if (in_flight <= 0) return;
    Mailbox::Letter letter;
    {
        std::lock_guard<std::mutex> lock(mail->mutex);
        if (mail->letters.empty() || !terrain->take_turn(waited)) return;
        letter = mail->letters.back();
        mail->letters.pop_back();
    }
    in_flight--;
    if (letter.map != map) return; // of another world
    for (Basin &b : basins) {
        if (b.ix != letter.ix || b.iz != letter.iz || !b.busy) continue;
        b.busy = false;
        if (b.back) return; // of land that is no more; end_back asks again
        if (b.ready) {
            b.past.push_back({ b.born, b.now, b.mesh ? Ref<ArrayMesh>(b.mesh->get_mesh()) : Ref<ArrayMesh>() });
            if (b.past.size() > PAST_STATES) { // a landslide makes a state every half a second: the shortest one goes, not the one before it all
                size_t least = 0;
                const auto stood = [&](size_t i) { return (i + 1 < b.past.size() ? b.past[i + 1].born : terrain->get_world_time()) - b.past[i].born; };
                for (size_t i = 1; i < b.past.size(); i++) if (stood(i) < stood(least)) least = i;
                b.past.erase(b.past.begin() + (ptrdiff_t)least);
            }
        }
        b.ready = true;
        b.now = letter.now;
        b.given.clear();
        b.born = terrain->get_world_time();
        _tell_time(b);
        if (b.mesh) { b.mesh->set_mesh(letter.mesh); return; }
        if (letter.mesh.is_null()) return;
        b.mesh = memnew(MeshInstance3D);
        b.mesh->set_mesh(letter.mesh);
        b.mesh->set_material_override(material);
        b.mesh->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
        b.mesh->set_position(Vector3((b.ix - 0.5f) * vivid_hydrology::SIZE, 0.0f, (b.iz - 0.5f) * vivid_hydrology::SIZE));
        add_child(b.mesh);
        _tell_time(b);
        return;
    }
}

// ===== Every frame =====

void VividWater::_process(double delta) {
    if (!terrain || material.is_null() || terrain->shutting_down.load() || terrain->get_biome_data().is_null()) return;
    VIVID_PROF_SCOPE(WATER);
    const Camera3D *camera = get_viewport()->get_camera_3d();
    if (!camera) return;
    const Vector3 eye = camera->get_global_position();

    const vivid_hydrology::Map *now_map = &terrain->get_biome_data()->hydrology();
    if (now_map != map) { _forget(); map = now_map; look_timer = 0.0f; }
    look_timer -= (float)delta;
    if (look_timer <= 0.0f) {
        look_timer = 0.3f;
        _look_around(eye);
    }
    _apply_one();
    _apply_sound();
    for (Basin &b : basins) { // the edits of one blow come over a few frames, a digger's one after another
        if (b.back) continue;
        if (b.stale < 0.0f) {
            // All of it has arrived: a mesh without movement, or it would start again when the clock comes round.
            if (b.now && !b.busy && b.now->settles_in > 0.0f && _since(b) > b.now->settles_in + 1.0f && in_flight < AT_ONCE) _dispatch(b);
            continue;
        }
        b.stale += (float)delta;
        if (b.stale > SETTLE_PAUSE && !b.busy && in_flight < AT_ONCE) _dispatch(b);
    }

    const float clock = (float)std::fmod(terrain->get_world_time(), (double)CLOCK_WRAP);
    material->set_shader_parameter("clock", clock);
    for (size_t i = rings.size(); i-- > 0;) {
        const float age = clock - rings[i].born;
        if (age < 0.0f || age > RING_LIFE) { rings.erase(rings.begin() + (ptrdiff_t)i); rings_dirty = true; }
    }
    if (rings_dirty) {
        rings_dirty = false;
        PackedVector4Array sent;
        for (const Ring &r : rings) sent.push_back(Vector4(r.at.x, r.at.y, r.born, r.power));
        sent.resize(16);
        material->set_shader_parameter("rings", sent);
        material->set_shader_parameter("ring_count", (int)rings.size());
    }
    mist_timer -= (float)delta;
    if (mist_timer <= 0.0f) {
        mist_timer = 0.5f;
        _update_mist(eye);
        _listen(eye);
    }
    _speak(eye, (float)delta);
}

void VividWater::_update_mist(const Vector3 &p_eye) {
    struct Cloud { float far; Vector3 at; float half, size; };
    std::vector<Cloud> list;
    const auto add = [&](const Vector3 &p_at, float p_half, float p_size) {
        const float far = p_eye.distance_to(p_at);
        if (far < MIST_REACH) list.push_back({ far, p_at + Vector3(0.0f, 0.6f, 0.0f), p_half, MIN(1.0f, p_size) });
    };
    for (const Basin &b : basins) {
        if (!b.ready) continue;
        const vivid_hydrology::Domain &d = _domain(b);
        for (const vivid_hydrology::Fall &f : d.falls)
            if (f.top - f.foot >= MIST_DROP) add(Vector3(f.x, f.foot, f.z), f.half, (f.top - f.foot) / 12.0f);
        for (const vivid_hydrology::Lake &l : d.lakes)
            if (l.look.warmth > STEAM_FROM) add(Vector3(l.x, l.level, l.z), MIN(14.0f, 3.0f * std::sqrt((float)l.cells)), 0.2f);
    }
    std::sort(list.begin(), list.end(), [](const Cloud &a, const Cloud &b) { return a.far < b.far; });
    // A cloud stays at its place while that one is among the nearest; a free cloud takes a new one.
    bool taken[MISTS] = {};
    std::vector<const Cloud *> homeless;
    for (size_t i = 0; i < list.size() && i < (size_t)MISTS; i++) {
        bool found = false;
        for (int m = 0; m < MISTS && !found; m++)
            if (!taken[m] && mist[m]->is_emitting() && mist[m]->get_global_position().distance_squared_to(list[i].at) < 0.01f) taken[m] = found = true;
        if (!found) homeless.push_back(&list[i]);
    }
    for (int m = 0; m < MISTS; m++) {
        if (taken[m]) continue;
        if (homeless.empty()) { mist[m]->set_emitting(false); continue; }
        const Cloud &c = *homeless.back();
        homeless.pop_back();
        const Ref<ParticleProcessMaterial> move = mist[m]->get_process_material();
        move->set_emission_box_extents(Vector3(c.half, 0.4f, c.half));
        move->set_param_max(ParticleProcessMaterial::PARAM_INITIAL_LINEAR_VELOCITY, 1.6f + 2.6f * c.size);
        mist[m]->set_global_position(c.at);
        mist[m]->set_amount_ratio(0.35f + 0.65f * c.size);
        mist[m]->restart();
        mist[m]->set_emitting(true);
    }
}

// What is heard from here and where it comes from; twice a second. Water is loud where it breaks: a calm
// river says next to nothing, a lake nothing at all.
void VividWater::_listen(const Vector3 &p_ear) {
    for (SoundSource &v : sources) v.want = 0.0f;
    const auto offer = [&](int p_source, const Vector3 &p_at, float p_power, float p_reach) {
        const float far = p_ear.distance_to(p_at) / p_reach;
        if (far >= 1.0f) return;
        const float loud = p_power * (1.0f - far) * (1.0f - far);
        if (loud > sources[p_source].want) { sources[p_source].want = loud; sources[p_source].at = p_at; }
    };
    for (const Basin &b : basins) {
        if (!b.ready) continue;
        const vivid_hydrology::Domain &d = _domain(b);
        for (const vivid_hydrology::Node &n : d.nodes) {
            if (n.frozen || (n.move.from < 0.0f && _since(b) < n.move.begin)) continue; // dry, or not here yet
            const Vector3 at(n.x, n.level, n.z);
            const float quick = Math::smoothstep(0.4f, 3.0f, n.speed), broad = Math::smoothstep(1.5f, 8.0f, n.half);
            offer(BROOK, at, MIN(1.0f, 0.10f + 0.5f * quick + 0.4f * n.rough) * (1.0f - 0.5f * broad), 28.0f + 30.0f * n.rough);
            offer(RIVER, at, (0.7f * quick + 0.3f * n.rough) * (0.25f + 0.75f * broad), 40.0f + 70.0f * broad);
        }
        for (const vivid_hydrology::Fall &f : d.falls) {
            const float size = MIN(1.0f, (f.top - f.foot) / 12.0f);
            offer(FALL, Vector3(f.x, f.foot, f.z), 0.2f + 0.8f * size, 60.0f + 120.0f * size);
        }
    }
}

void VividWater::_speak(const Vector3 &p_ear, float p_delta) {
    const bool under = at(p_ear).in;
    if (under != muffled) vivid_audio::set_muffled(muffled = under);
    static const float MIX_DB[SOURCES] = { -14.0f, -11.0f, -4.0f }; // of a loop at -20 dBFS, right beside it
    for (int k = 0; k < SOURCES; k++) {
        SoundSource &v = sources[k];
        if (!v.player || v.player->get_stream().is_null()) continue;
        v.loud = Math::move_toward(v.loud, v.want, p_delta * 0.6f);
        if (v.loud < 0.004f) {
            if (v.player->is_playing()) v.player->stop();
            continue;
        }
        // Distance is in `loud` already; the player only gives the side it comes from. Close by, water is all round.
        const Vector3 from = v.player->is_playing() ? v.player->get_global_position().lerp(v.at, MIN(1.0f, 3.0f * p_delta)) : v.at;
        v.player->set_global_position(from);
        v.player->set_panning_strength(MIN(1.0f, p_ear.distance_to(from) / 14.0f));
        v.player->set_volume_db(20.0f * std::log10(v.loud) + MIX_DB[k]);
        if (!v.player->is_playing()) v.player->play();
    }
}

// ===== For the game =====

float VividWater::get_stage() const { return STAGE_MAX * flood; }

void VividWater::set_flood(float p_flood, float p_raining) {
    flood = CLAMP(p_flood, 0.0f, 1.0f);
    if (material.is_null()) return;
    material->set_shader_parameter("stage", get_stage());
    material->set_shader_parameter("raining", p_raining);
}

VividWater::State VividWater::at(const Vector3 &p_position) const {
    State s;
    if (!terrain || terrain->get_biome_data().is_null()) return s;
    const Ref<VividBiomeData> biome = terrain->get_biome_data();
    const Basin *basin = _basin_at(p_position.x, p_position.z);
    const bool cut = basin && basin->now;
    const vivid_hydrology::Water w = cut ? basin->now->water_at(p_position.x, p_position.z, _since(*basin)) : biome->water_at(p_position.x, p_position.z);
    if (!w.here) return s;
    s.level = w.level + get_stage();
    const float bed = cut ? terrain->ground_height(p_position.x, p_position.z) : biome->calculate_height(p_position.x, p_position.z);
    if (s.level <= bed) return s; // a bank or an island
    s.near = true;
    s.depth = s.level - bed;
    s.flow = Vector3(w.vx, 0.0f, w.vz);
    s.rough = w.rough;
    if (w.look) {
        s.warmth = w.look->warmth;
        s.tint = Color(w.look->r, w.look->g, w.look->b, w.look->clarity);
    }
    s.in = p_position.y < s.level;
    if (s.in && p_position.y < bed - 0.6f) {
        // Below the untouched bed: a pit dug in it is flooded, a tunnel under a sound one is dry.
        PhysicsDirectSpaceState3D *space = get_world_3d()->get_direct_space_state();
        s.in = space && space->intersect_ray(PhysicsRayQueryParameters3D::create(p_position,
                Vector3(p_position.x, s.level, p_position.z), vivid_layers::TERRAIN)).is_empty();
        s.near = s.in;
        s.depth = s.level - p_position.y;
    }
    return s;
}

bool VividWater::nearest_fall(const Vector3 &p_position, float p_reach, Vector3 &r_at, float &r_drop) const {
    bool found = false;
    for (const Basin &b : basins) {
        if (!b.ready) continue;
        for (const vivid_hydrology::Fall &f : _domain(b).falls) {
            const Vector3 at(f.x, f.foot, f.z);
            const float far = p_position.distance_to(at);
            if (far >= p_reach) continue;
            p_reach = far;
            r_at = at;
            r_drop = f.top - f.foot;
            found = true;
        }
    }
    return found;
}

void VividWater::splash(const Vector3 &p_position, float p_power) {
    if (!terrain) return;
    const float clock = (float)std::fmod(terrain->get_world_time(), (double)CLOCK_WRAP);
    if (rings.size() >= 16) rings.erase(rings.begin());
    rings.push_back({ Vector2(p_position.x, p_position.z), clock, MIN(p_power, 3.0f) * 0.5f });
    rings_dirty = true;
    if (p_power < 0.3f || !spray) return;
    const Ref<ParticleProcessMaterial> move = spray->get_process_material();
    const float size = MIN(2.5f, p_power);
    move->set_emission_box_extents(Vector3(0.3f, 0.05f, 0.3f) * size);
    move->set_param_max(ParticleProcessMaterial::PARAM_INITIAL_LINEAR_VELOCITY, 2.5f + 2.5f * size);
    spray->set_global_position(p_position);
    spray->set_amount_ratio(MIN(1.0f, 0.3f + 0.4f * p_power));
    spray->restart();
    spray->set_emitting(true);
}

Dictionary VividWater::state_at(const Vector3 &p_position) const {
    const State s = at(p_position);
    Dictionary d;
    d["in"] = s.in; d["near"] = s.near; d["level"] = s.level; d["depth"] = s.depth;
    d["flow"] = s.flow; d["rough"] = s.rough; d["warmth"] = s.warmth;
    return d;
}

Dictionary VividWater::landmarks(const Vector3 &p_position) const {
    Dictionary out;
    if (!terrain || terrain->get_biome_data().is_null()) return out;
    const Basin *basin = _basin_at(p_position.x, p_position.z);
    const vivid_hydrology::Domain &d = basin && basin->now ? *basin->now : terrain->get_biome_data()->hydrology().domain_of(p_position.x, p_position.z);
    Array falls, lakes, rivers;
    for (const vivid_hydrology::Fall &f : d.falls) {
        Dictionary e;
        e["at"] = Vector3(f.x, f.foot, f.z); e["drop"] = f.top - f.foot; e["way"] = Vector3(f.dx, 0, f.dz); e["width"] = 2.0f * f.half;
        falls.push_back(e);
    }
    for (const vivid_hydrology::Lake &l : d.lakes) {
        Dictionary e;
        e["at"] = Vector3(l.x, l.level, l.z); e["area"] = l.cells * vivid_hydrology::CELL * vivid_hydrology::CELL;
        e["frozen"] = l.frozen; e["closed"] = l.terminal; e["warmth"] = l.look.warmth;
        lakes.push_back(e);
    }
    for (const vivid_hydrology::Segment &s : d.segments) {
        const vivid_hydrology::Node &a = d.nodes[s.a], &b = d.nodes[s.b];
        Dictionary e;
        e["at"] = Vector3(a.x, a.level, a.z); e["way"] = Vector3(b.x - a.x, b.level - a.level, b.z - a.z);
        e["width"] = 2.0f * a.half; e["depth"] = a.depth; e["speed"] = a.speed; e["frozen"] = a.frozen; e["rough"] = a.rough; e["chain"] = s.chain; e["open"] = a.sheet >= 0;
        rivers.push_back(e);
    }
    Array pools;
    for (const vivid_hydrology::Pool &p : d.pools) {
        Dictionary e;
        e["at"] = Vector3(p.x, p.level, p.z); e["area"] = p.cells * p.step * p.step; e["deep"] = p.deep; e["arrives"] = p.move.end();
        pools.push_back(e);
    }
    out["pools"] = pools; out["settles_in"] = d.settles_in;
    out["falls"] = falls; out["lakes"] = lakes; out["rivers"] = rivers;
    return out;
}
