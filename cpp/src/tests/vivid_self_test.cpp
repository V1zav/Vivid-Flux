#include "vivid_profiler.h"
#include "../nodes/terrain/vivid_blocks.h"
#include "../nodes/terrain/vivid_ground_statics.h"
#include "../nodes/terrain/vivid_history.h"
#include "vivid_self_test.h"
#include "../core/vivid_input.h"
#include "../core/vivid_settings.h"
#include "../core/vivid_audio.h"
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/fast_noise_lite.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/input_map.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#ifdef VIVID_VERBOSE

#include "../core/vivid_log.h"
#include "../nodes/enemy/vivid_enemy_path.h"
#include "../nodes/magic/vivid_beam_optics.h"
#include "../data/resources/vivid_landform.h"
#include "../data/resources/vivid_move.h"
#include "../nodes/combat/vivid_strike.h"
#include "../nodes/combat/vivid_strike_sound.h"
#include "../nodes/player/vivid_melee.h"
#include "../data/resources/vivid_enemy_data.h"
#include "../nodes/world/vivid_weather.h"
#include "../nodes/character/vivid_gaze.h"
#include "../nodes/character/vivid_inertia.h"
#include "../nodes/character/vivid_life.h"
#include "../nodes/character/vivid_springs.h"
#include "../nodes/world/vivid_water_mesh.h"
#include "../nodes/world/vivid_water_sound.h"
#include "../core/vivid_fluid.h"
#include "../data/resources/vivid_hydrology.h"
#include "../data/elements/vivid_spell_filter.h"
#include "../nodes/terrain/vivid_marching_cubes_mesher.h"
#include "../nodes/terrain/vivid_surface_nets_mesher.h"
#include "../nodes/terrain/vivid_terrain_persistence.h"
#include "../nodes/terrain/vivid_sparse_voxel_chunk.h"
#include "../nodes/terrain/vivid_voxel_edits.h"
#include "../nodes/terrain/vivid_voxel_sampler.h"
#include "../data/resources/vivid_biome_data.h"
#include "../nodes/terrain/vivid_world_save_system.h"

#include <godot_cpp/core/class_db.hpp>

#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <functional>
#include <map>
#include <thread>
#include <vector>

namespace godot {
namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool p_ok, const char *p_name, const char *p_detail = "") {
    g_checks++;
    if (!p_ok) g_failures++;
    vivid_log::write_fmt(p_ok ? vivid_log::LEVEL_INFO : vivid_log::LEVEL_ERROR, "[TEST] %s %s %s",
                         p_ok ? "PASS" : "FAIL", p_name, p_detail);
}

// Density convention (VividVoxelEdits / meshers): > 0 solid, < 0 air. Grid layout
// [(z * size_y + y) * size_xz + x], Y is one world unit per sample.
struct Grid {
    int sx, sy;
    std::vector<float> d;
    Grid(int p_sx, int p_sy, float p_fill) : sx(p_sx), sy(p_sy), d((size_t)p_sx * p_sy * p_sx, p_fill) {}
    float &at(int x, int y, int z) { return d[((size_t)z * sy + y) * sx + x]; }
};

// Flat ground at world height h: solid below, air above.
Grid plane_grid(int p_sx, int p_sy, float p_h) {
    Grid g(p_sx, p_sy, 0.0f);
    for (int z = 0; z < p_sx; z++)
        for (int y = 0; y < p_sy; y++)
            for (int x = 0; x < p_sx; x++) g.at(x, y, z) = p_h - (float)y;
    return g;
}

// ---------------------------------------------------------------- VividVoxelEdits

// COW-EDITS: a snapshot shares the baked samples and must not see what is cut after it.
void test_edits_snapshot() {
    VividVoxelEdits live, copy;
    live.carve_sphere(Vector3(8, 8, 8), 3.0f);
    live.bake_primitives();
    copy.copy_from(live);
    const std::vector<uint8_t> before = copy.serialize();
    live.carve_sphere(Vector3(20, 8, 20), 3.0f);
    live.bake_primitives();
    check(copy.revision() != live.revision() && copy.serialize() == before, "edits.snapshot_keeps_its_samples");
    check(live.edit_count() == 2 * copy.edit_count(), "edits.live_store_goes_on");
    const int count = live.edit_count();
    copy.clear();
    check(live.edit_count() == count, "edits.cleared_snapshot_leaves_the_store");
}

// SAVE-WORKER, against real files in the folders of two throwaway worlds.
void test_edit_saving() {
    const int A = 990000001, B = 990000002, CS = 32;
    const Vector2i at(3, -2), other(4, -2);
    VividWorldSaveSystem *disk = memnew(VividWorldSaveSystem);
    const auto wipe = [&](int seed) {
        const String world = disk->get_world_dir(seed), dir = world + String("voxel_deltas");
        if (DirAccess::dir_exists_absolute(dir)) {
            const PackedStringArray files = DirAccess::get_files_at(dir);
            for (int64_t i = 0; i < files.size(); i++) DirAccess::remove_absolute(dir.path_join(files[i]));
            DirAccess::remove_absolute(dir);
        }
        DirAccess::remove_absolute(world);
    };
    const auto cut = [&](VividTerrainPersistence &p, int seed, const Vector2i &c, float y) {
        p.edits_of(seed, c, true, CS)->carve_sphere(Vector3(c.x * CS + 16.0f, y, c.y * CS + 16.0f), 3.0f);
        p.mark_edited(seed, c);
    };
    // Brushes of the chunk as a fresh start would find them, -1 = no file.
    const auto saved = [&](int seed, const Vector2i &c) {
        VividTerrainPersistence fresh;
        fresh.init(disk);
        const std::shared_ptr<VividVoxelEdits> e = fresh.edits_of(seed, c, false, CS);
        return e ? e->primitive_count() : -1;
    };
    wipe(A);
    wipe(B);
    {
        VividTerrainPersistence p;
        p.init(disk);
        cut(p, A, at, 10.0f);
        p.save_some_edits(A);
        cut(p, A, at, 20.0f); // while the first state is on its way
        p.save_all_edits(A);
        check(saved(A, at) == 2, "save.newest_state_wins");

        cut(p, A, at, 30.0f);
        cut(p, A, other, 10.0f);
        for (int i = 0; i < 2000 && saved(A, other) < 0; i++) {
            p.save_some_edits(A);
            OS::get_singleton()->delay_usec(1000);
        }
        p.save_some_edits(A);
        check(saved(A, other) == 1 && saved(A, at) == 2, "save.same_chunk_waits_its_period");

        cut(p, A, other, 20.0f);
        p.save_all_edits(A);
        check(saved(A, at) == 3 && saved(A, other) == 2, "save.all_waits_for_nothing");
        check(DirAccess::get_files_at(disk->get_world_dir(A) + String("voxel_deltas")).size() == 2, "save.no_temporary_files_left");
    }
    {
        VividTerrainPersistence p;
        p.init(disk);
        const Vector2i third(9, 9);
        cut(p, A, third, 10.0f);
        p.save_some_edits(A);
        cut(p, B, at, 10.0f); // the seed changes under a running write
        p.save_all_edits(B);
        check(saved(A, third) == 1 && saved(B, third) == -1 && saved(B, at) == 1, "save.write_stays_in_its_world");

        cut(p, B, third, 10.0f);
        cut(p, B, other, 10.0f);
        p.save_some_edits(B);
        p.forget_edits();
        wipe(B);
        p.save_some_edits(B);
        p.save_all_edits(B);
        OS::get_singleton()->delay_usec(30000);
        check(!DirAccess::dir_exists_absolute(disk->get_world_dir(B)), "save.deleted_world_stays_deleted");
    }
    {
        VividTerrainPersistence p;
        p.init(disk);
        const Vector2i blocked(7, 7);
        const String path = disk->voxel_deltas_path(B, blocked);
        cut(p, B, blocked, 10.0f);
        DirAccess::make_dir_recursive_absolute(path); // nothing can be renamed over a folder
        p.save_some_edits(B);
        p.edits_of(B, blocked, true, CS);
        OS::get_singleton()->delay_usec(200000);
        p.save_some_edits(B); // takes in the failure
        DirAccess::remove_absolute(path);
        p.save_all_edits(B);
        check(saved(B, blocked) == 1, "save.failed_write_is_tried_again");
    }
    wipe(A);
    wipe(B);
    memdelete(disk);
}

// HISTORY: a few remembered moments give the whole flight back (vivid_history.h).
void test_history() {
    using namespace vivid_history;
    char buf[160];
    constexpr double DT = 1.0 / 60.0;
    const Vector3 pull(0, -14.7f, 0);
    { // free fall is a parabola and a parabola is two keys, however long it takes
        Track t;
        const Vector3 from(3, 200, 1), v(4, 6, -2);
        const auto place = [&](double s) { return from + v * (float)s + pull * (float)(0.5 * s * s); };
        t.stop(10.0, Transform3D(Basis(), from));
        for (int i = 1; i <= 300; i++) t.add(10.0 + i * DT, Transform3D(Basis(), place(i * DT)), v + pull * (float)(i * DT), 2.0f);
        t.stop(15.0, Transform3D(Basis(), place(5.0)));
        float worst = 0.0f, later = 0.0f; // it stood still and was thrown: the jerk may be off by what the eye misses
        for (int i = 1; i < 300; i++) {
            const float off = t.at(10.0 + (i + 0.5) * DT).origin.distance_to(place((i + 0.5) * DT));
            worst = std::max(worst, off);
            if (i > 20) later = std::max(later, off);
        }
        std::snprintf(buf, sizeof(buf), "%d keys, off by %.3f m, after the start by %.3f", t.key_count(), worst, later);
        check(t.key_count() <= 4 && worst < 0.07f && later < 0.02f, "history.free_fall_is_two_keys", buf);
        check(t.speed(12.0).distance_to(v + pull * 2.0f) < 0.2f, "history.gives_the_speed_too");
    }
    { // a stone that bounces, turns and comes to rest
        Track t;
        std::vector<std::pair<Transform3D, double>> truth;
        Vector3 at(0, 12, 0), v(3, 0, 1);
        double time = 0.0, turned = 0.0, spin = 1.0; // nothing changes the spin in the air
        t.stop(0.0, Transform3D(Basis(), at));
        const Vector3 axis = Vector3(1, 0, 2).normalized();
        for (int i = 1; i <= 600; i++) {
            v += pull * (float)DT;
            at += v * (float)DT;
            if (at.y < 1.0f && v.y < 0.0f) { at.y = 1.0f; v.y *= -0.5f; v.x *= 0.7f; v.z *= 0.7f; if (std::abs(v.y) < 0.4f) v = Vector3(v.x * 0.9f, 0, v.z * 0.9f); spin = Vector2(v.x, v.z).length(); }
            turned += spin * DT;
            time = i * DT;
            const Transform3D xf(Basis(axis, (float)turned), at);
            t.add(time, xf, v, 1.0f);
            truth.push_back({ xf, time });
        }
        t.stop(time, truth.back().first);
        float off = 0.0f, askew = 0.0f;
        for (const auto &e : truth) {
            const Transform3D xf = t.at(e.second);
            off = std::max(off, xf.origin.distance_to(e.first.origin));
            askew = std::max(askew, (float)(xf.basis.get_column(0).distance_to(e.first.basis.get_column(0))));
        }
        std::snprintf(buf, sizeof(buf), "%d keys, %d bytes for 10 s (every step: %d), off by %.2f m and %.2f rad", t.key_count(), (int)(t.key_count() * sizeof(Track::Key)), (int)(600 * sizeof(Track::Key)), off, askew);
        check(t.key_count() < 60 && off < 0.15f && askew < 0.25f, "history.a_bouncing_stone", buf);
        const int count = t.key_count();
        t.stop(time + 3600.0, truth.back().first);
        t.stop(time + 7200.0, truth.back().first);
        std::vector<std::pair<double, double>> spans;
        t.moving(time + 1.0, spans);
        check(t.key_count() <= count + 2 && spans.empty() && !t.moved_after(time + 0.01) && t.moved_after(5.0 * DT) && t.at(time + 1000.0).origin.distance_to(truth.back().first.origin) < 1e-3f,
              "history.lying_costs_nothing");
        // Back to the middle of the fall, and on from there an hour later.
        const Vector3 then = t.at(1.0).origin;
        t.cut(1.0, 5000.0);
        check(t.at(5000.0).origin.distance_to(then) < 1e-3f && t.at(3000.0).origin.distance_to(then) < 1e-3f && t.at(0.0).origin.distance_to(Vector3(0, 12, 0)) < 1e-3f && !t.moved_after(1.0), "history.goes_on_from_a_moment");
    }
    { // something that never rests: the memory stays, the far past gets coarser
        Track t;
        Vector3 at;
        uint32_t dice = 1;
        const auto roll = [&] { dice = dice * 1664525u + 1013904223u; return (float)(dice >> 16) / 65536.0f - 0.5f; };
        for (int i = 0; i < 20000; i++) { const Vector3 v(20.0f * roll(), 20.0f * roll(), 20.0f * roll()); at += v * 0.05f; t.add(i * 0.05, Transform3D(Basis(), at), v, 1.0f); }
        std::snprintf(buf, sizeof(buf), "%d keys", t.key_count());
        check(t.key_count() <= Track::MAX_KEYS + Track::WINDOW && t.first() == 0.0 && t.at(1e9).origin.distance_to(at) < 1e-3f, "history.memory_is_bounded", buf);
    }
    { // a beam is one blow, not one a tick; two at once in different places are two
        Journal j;
        std::vector<uint32_t> ids;
        for (int i = 0; i < 300; i++) {
            ids.push_back(j.begin(i / 60.0, Vector2i(i / 10, 0), Vector2i(i / 10 + 3, 3)));
            ids.push_back(j.begin(i / 60.0, Vector2i(500, 0), Vector2i(503, 3)));
        }
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        check(ids.size() == 2 && j.begin(5.5, Vector2i(500, 0), Vector2i(503, 3)) > ids[1], "history.one_action_is_one_blow");
        for (int i = 0; i < 60 * 25; i++) j.begin(10.0 + i / 60.0, Vector2i(0, 0), Vector2i(3, 3));
        check(j.size() == 6, "history.held_for_long_is_several");
    }
    { // the journal: who cannot stay without whom, and a file that breaks off
        Journal j;
        const uint32_t a = j.begin(1.0), b = j.begin(2.0), c = j.begin(3.0), d = j.begin(4.0);
        j.touch(a, 9.0, Vector2i(0, 0), Vector2i(4, 4));
        j.touch(a, 5.0, Vector2i(-3, 1), Vector2i(1, 9));
        for (const uint32_t i : { b, d }) j.touch(i, 2.5, Vector2i(0, 0), Vector2i(1, 1)); // one that reached nothing is not written
        j.link(b, a);
        j.link(d, b);
        j.link(c, c);
        check(j.with_followers({ a }, 0.0) == std::vector<uint32_t>({ a, b, d }) && j.with_followers({ b }, 0.0) == std::vector<uint32_t>({ b, d }) &&
              j.with_followers({ c }, 0.0) == std::vector<uint32_t>({ c }) && j.with_followers({ a }, 3.5) == std::vector<uint32_t>({ a }), "history.followers");
        std::vector<uint8_t> file = j.take_changes();
        check(j.take_changes().empty(), "history.writes_only_what_changed");
        j.touch(c, 6.0, Vector2i(7, 7), Vector2i(8, 8));
        j.forget(d);
        const std::vector<uint8_t> more = j.take_changes();
        file.insert(file.end(), more.begin(), more.end());
        file.resize(file.size() + 7, 0xab); // the power went off
        Journal r;
        r.read(file.data(), file.size());
        check(r.size() == 3 && r.find(a) && r.find(a)->last == 9.0 && r.find(a)->lo == Vector2i(-3, 0) && r.find(a)->hi == Vector2i(4, 9) && r.find(c)->last == 6.0 && !r.find(d) &&
              r.with_followers({ a }, 0.0) == std::vector<uint32_t>({ a, b }) && r.begin(7.0) == d + 1, "history.file_roundtrip");
        r.meet(40, 2.5, Vector2i(1, 1), Vector2i(2, 2));
        check(r.find(40) && r.begin(8.0) == 41, "history.numbers_never_repeat");
    }
    { // an hour of nothing between two falls takes no time to watch
        const Pace p(4000.0, 100.0, { { 3990.0, 3992.0 }, { 110.0, 111.0 }, { 3991.0, 3993.0 } });
        bool back = true;
        double was = 4000.0;
        for (int i = 0; i <= 200; i++) { const double now = p.at(p.lasts() * i / 200.0); back = back && now <= was; was = now; }
        std::snprintf(buf, sizeof(buf), "%.2f s for %.0f s", p.lasts(), 3900.0);
        check(back && was == 100.0 && std::abs(p.lasts() - 4.0 / Pace::QUICKER) < 1e-6 && p.at(p.lasts() * 0.5) < 3993.0 && p.at(0.0) == 4000.0, "history.idle_hours_are_skipped", buf);
        const Pace day(90000.0, 0.0, { { 0.0, 40000.0 }, { 50000.0, 90000.0 } });
        std::snprintf(buf, sizeof(buf), "%.1f s", day.lasts());
        check(day.lasts() < 25.0 && day.lasts() > Pace::LONG, "history.a_day_is_not_a_long_show", buf);
        check(Pace(5.0, 1.0, {}).lasts() == 0.0 && Pace(5.0, 1.0, {}).at(0.0) == 1.0, "history.nothing_happened");
    }
}

void test_edits_basic() {
    VividVoxelEdits e;
    check(e.is_empty() && e.revision() == 0, "edits.empty_initial");

    const Vector3 c(0.5f, 5.5f, 0.5f);
    e.carve_sphere(c, 3.0f);
    check(!e.is_empty() && e.edit_count() > 0, "edits.carve_writes");
    check(e.revision() == 1, "edits.carve_bumps_revision");
    check(e.required_floor_y() <= c.y - 3.0f, "edits.floor_tracks_carve");

    const int count = e.edit_count();
    e.carve_sphere(c, 3.0f);
    check(e.edit_count() == count, "edits.repeat_carve_idempotent_count");

    // Grid 16^3 at origin (-8,0,-8), solid everywhere: the crater must be air at its centre and
    // leave far samples untouched.
    Grid g(16, 16, 1.0f);
    e.apply_to_grid(g.d.data(), 16, 16, Vector3(-8, 0, -8), 1.0f);
    check(g.at(8, 5, 8) < 0.0f, "edits.apply_centre_is_air");
    check(g.at(0, 15, 0) == 1.0f && g.at(15, 0, 15) == 1.0f, "edits.apply_far_untouched");

    // Hard subtract never ADDS material: applying to air keeps air.
    Grid air(16, 16, -5.0f);
    e.apply_to_grid(air.d.data(), 16, 16, Vector3(-8, 0, -8), 1.0f);
    bool all_air = true;
    for (float v : air.d) all_air = all_air && v <= -5.0f;
    check(all_air, "edits.apply_never_adds_material");
}

void test_edits_floor_revision() {
    VividVoxelEdits e;
    e.require_floor_y(10.0f);
    const uint32_t r0 = e.revision();
    e.require_floor_y(20.0f); // higher: no change
    check(e.revision() == r0, "edits.floor_raise_no_bump");
    e.require_floor_y(5.0f);
    check(e.revision() == r0 + 1 && e.required_floor_y() == 5.0f, "edits.floor_lower_bumps");
    e.clear();
    check(e.is_empty() && e.revision() == r0 + 2, "edits.clear_bumps");
}

// BLOCKS against the textbook: block on an incline (Goodman and Bray), ledge, bearing strength.
void test_blocks() {
    using namespace vivid_blocks;
    const auto box = [](const Vector3 &h, float grain) {
        Shape s;
        s.grain = grain;
        for (int axis = 0; axis < 3; axis++) {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            const int nu = MAX(1, (int)std::lround(2.0f * h[u] / grain)), nv = MAX(1, (int)std::lround(2.0f * h[v] / grain));
            for (int side = -1; side <= 1; side += 2)
                for (int i = 0; i <= nu; i++)
                    for (int j = 0; j <= nv; j++) {
                        Point p;
                        p.at[axis] = (float)side * h[axis];
                        p.at[u] = h[u] * (2.0f * (float)i / (float)nu - 1.0f);
                        p.at[v] = h[v] * (2.0f * (float)j / (float)nv - 1.0f);
                        p.normal[axis] = (float)side;
                        p.area = 4.0f * h[u] * h[v] / (float)((nu + 1) * (nv + 1));
                        s.points.push_back(p);
                    }
        }
        s.unturn = Basis(Vector3(3.0f / (h.y * h.y + h.z * h.z), 0, 0), Vector3(0, 3.0f / (h.x * h.x + h.z * h.z), 0), Vector3(0, 0, 3.0f / (h.x * h.x + h.y * h.y)));
        return s;
    };
    const float G = 14.7f;
    const auto block = [&](const Shape &s, const Vector3 &h, const Transform3D &at, float mu, float bears, uint64_t id) {
        Block b;
        b.id = id; b.shape = &s; b.at = at; b.pull = Vector3(0, -G, 0); b.mass = 8.0f * h.x * h.y * h.z * 2600.0f; b.radius = h.length();
        b.ground = { mu, bears };
        b.inside = [h](const Vector3 &p) { return MIN(MIN(h.x - std::abs(p.x), h.y - std::abs(p.y)), h.z - std::abs(p.z)); };
        return b;
    };
    char buf[160];
    // A block on a slope of `deg` that falls towards +x: how far it slid and how much it turned.
    struct Went { float slid, tilt, rise; };
    const auto slope = [&](const Vector3 &h, float deg, float mu, float seconds, float overlap) {
        const float a = Math::deg_to_rad(deg);
        const Vector3 n(std::sin(a), std::cos(a), 0), down(std::cos(a), -std::sin(a), 0);
        const Shape s = box(h, 5.0f);
        Block b = block(s, h, Transform3D(Basis(Vector3(0, 0, 1), -a), n * (h.y - overlap)), mu, 1e9f, 2);
        const Vector3 from = b.at.origin;
        const Basis turn = b.at.basis;
        std::vector<Block *> all{ &b };
        float rise = 0.0f;
        for (int i = 0; i < (int)(seconds * 60.0f); i++) {
            step(all, [&](const Vector3 &p) { return -n.dot(p) / n.y; }, [&](const Vector3 &) { return Ground{ mu, 1e9f }; }, 1.0f / 60.0f);
            rise = MAX(rise, (b.at.origin - from).dot(n));
        }
        return Went{ (b.at.origin - from).dot(down), Math::rad_to_deg((b.at.basis * turn.transposed()).get_quaternion().get_angle()), rise };
    };
    const Vector3 flat(20, 10, 20);
    Went w = slope(flat, 24.0f, 0.5f, 5.0f, 0.0f);
    std::snprintf(buf, sizeof(buf), "slid %.3f m, turned %.2f deg, rose %.3f m", w.slid, w.tilt, w.rise);
    check(std::abs(w.slid) < 0.05f && w.tilt < 0.2f && w.rise < 0.02f, "blocks.lies_below_friction_angle", buf);
    w = slope(flat, 24.0f, 0.5f, 5.0f, 1.2f);
    std::snprintf(buf, sizeof(buf), "slid %.3f m, turned %.2f deg, rose %.3f m", w.slid, w.tilt, w.rise);
    check(std::abs(w.slid) < 0.05f && w.tilt < 0.2f && w.rise < 0.02f, "blocks.born_overlapping_is_not_lifted", buf);
    w = slope(flat, 35.0f, 0.5f, 2.0f, 0.0f);
    const float a35 = Math::deg_to_rad(35.0f), should = 0.5f * G * (std::sin(a35) - 0.85f * 0.5f * std::cos(a35)) * 4.0f;
    std::snprintf(buf, sizeof(buf), "slid %.2f m, should %.2f m, turned %.2f deg", w.slid, should, w.tilt);
    check(std::abs(w.slid - should) < 0.06f * should && w.tilt < 1.0f, "blocks.slides_by_the_formula", buf);
    // Base 10, height 40: tips over from atan(10 / 40) = 14 degrees on, whatever the friction.
    const Went stands = slope(Vector3(5, 20, 5), 12.0f, 1.0f, 4.0f, 0.0f), tips = slope(Vector3(5, 20, 5), 17.0f, 1.0f, 4.0f, 0.0f);
    std::snprintf(buf, sizeof(buf), "at 12 deg turned %.2f, at 17 deg %.2f", stands.tilt, tips.tilt);
    check(stands.tilt < 0.3f && tips.tilt > 10.0f, "blocks.tips_by_the_formula", buf);

    // On the lip of a cliff at x = 0, the middle of the mass 7 m (more than a patch) inside or 3 m outside.
    const auto lip = [&](float x) {
        const Shape s = box(flat, 5.0f);
        Block b = block(s, flat, Transform3D(Basis(), Vector3(x, 10, 0)), 0.6f, 1e9f, 2);
        std::vector<Block *> all{ &b };
        for (int i = 0; i < 180; i++) step(all, [](const Vector3 &p) { return CLAMP((p.x < 0.0f ? 0.0f : -100.0f) - p.y, -3.0f, 3.0f); }, [](const Vector3 &) { return Ground{ 0.6f, 1e9f }; }, 1.0f / 60.0f);
        return Math::rad_to_deg(b.at.basis.get_quaternion().get_angle());
    };
    const float in = lip(-7.0f), out = lip(3.0f);
    std::snprintf(buf, sizeof(buf), "middle over the ground turned %.2f deg, over the drop %.2f", in, out);
    check(in < 0.3f && out > 10.0f, "blocks.ledge", buf);

    // A cube of 40 m on a ridge 3 m high and `wide` m across, off its middle: the ridge is crushed.
    const auto ridge = [&](float bears, float &r_low, float &r_sunk) {
        const Vector3 h(20, 20, 20);
        const Shape s = box(h, 4.0f);
        Block b = block(s, h, Transform3D(Basis(), Vector3(0, 23, 0)), 0.6f, bears, 2);
        std::vector<Block *> all{ &b };
        for (int i = 0; i < 480; i++) step(all, [](const Vector3 &p) { return CLAMP((std::abs(p.x - 1.0f) < 2.0f ? 3.0f : 0.0f) - p.y, -3.0f, 3.0f); }, [&](const Vector3 &) { return Ground{ 0.6f, bears }; }, 1.0f / 60.0f);
        r_low = 1e9f;
        for (const Point &p : s.points) r_low = MIN(r_low, b.at.xform(p.at).y);
        r_sunk = b.crushed;
        return b.v.length();
    };
    float low, sunk, low_hard, sunk_hard;
    const float still = ridge(1e7f, low, sunk);
    ridge(1e10f, low_hard, sunk_hard);
    std::snprintf(buf, sizeof(buf), "rock: lowest %.2f m, crushed %.2f m, %.3f m/s at the end; unbreakable: crushed %.2f m", low, sunk, still, sunk_hard);
    check(sunk > 0.3f && low < 0.3f && still < 0.05f && sunk_hard < 0.01f, "blocks.thin_support_is_crushed", buf);

    // A heavy block on a hundred times lighter one, and that on the land: nobody hops.
    const Vector3 small(5, 4, 5);
    const Shape big_s = box(flat, 5.0f), small_s = box(small, 3.0f);
    Block under = block(small_s, small, Transform3D(Basis(), Vector3(0, 4, 0)), 0.6f, 1e9f, 2), top = block(big_s, flat, Transform3D(Basis(), Vector3(0, 18, 0)), 0.6f, 1e9f, 3);
    std::vector<Block *> two{ &top, &under };
    float hop = 0.0f;
    for (int i = 0; i < 240; i++) {
        step(two, [](const Vector3 &p) { return -p.y; }, [](const Vector3 &) { return Ground{ 0.6f, 1e9f }; }, 1.0f / 60.0f);
        hop = MAX(hop, MAX(under.v.y, top.v.y));
    }
    std::snprintf(buf, sizeof(buf), "fastest upwards %.3f m/s, the big one at %.2f m, the small one at %.2f m", hop, top.at.origin.y, under.at.origin.y);
    check(hop < 0.15f && std::abs(top.at.origin.y - 18.0f) < 0.2f && std::abs(under.at.origin.y - 4.0f) < 0.2f, "blocks.heavy_on_light", buf);

    // Six towers of three, stepped alone and by threads: the same to the last bit.
    const auto towers = [&](const Spread &p_spread) {
        std::vector<Block> own;
        for (int t = 0; t < 6; t++)
            for (int k = 0; k < 3; k++) own.push_back(block(small_s, small, Transform3D(Basis(Vector3(0, 1, 0), 0.2f * (float)k), Vector3(60.0f * (float)t, 4.3f + 8.2f * (float)k, (float)k)), 0.6f, 1e9f, (uint64_t)(2 + t * 3 + k)));
        std::vector<Block *> all;
        for (Block &b : own) all.push_back(&b);
        for (int i = 0; i < 120; i++) step(all, [](const Vector3 &p) { return -p.y; }, [](const Vector3 &) { return Ground{ 0.6f, 1e9f }; }, 1.0f / 60.0f, p_spread);
        std::vector<Transform3D> at;
        for (const Block &b : own) at.push_back(b.at);
        return at;
    };
    const std::vector<Transform3D> alone = towers(nullptr), shared = towers([](int p_count, const std::function<void(int)> &p_do) {
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; t++) threads.emplace_back([&, t] { for (int i = t; i < p_count; i += 4) p_do(i); });
        for (std::thread &t : threads) t.join();
    });
    float lowest = 1e9f;
    for (size_t i = 2; i < alone.size(); i += 3) lowest = MIN(lowest, alone[i].origin.y);
    std::snprintf(buf, sizeof(buf), "top of the lowest tower at %.2f m", lowest);
    check(alone == shared && lowest > 19.5f, "blocks.threads_change_nothing", buf);

    // BEND: a sheet of rock pushed over a cliff breaks when 3 x density x g x L^2 / h passes its strength,
    // one that hangs from the sky never.
    {
        const auto snaps = [&](const Vector3 &h, float over, bool falls, float &r_load) {
            Shape s = box(h, 2.0f);
            for (Point &p : s.points) { // a point on the rim stands for half a patch, or the rim bears too much
                p.area = 4.0f;
                for (int k = 0; k < 3; k++) if (std::abs(p.normal[k]) < 0.5f && std::abs(p.at[k]) > h[k] - 0.01f) p.area *= 0.5f;
            }
            std::vector<Vector3> cubes;
            for (float x = -h.x + 0.5f; x < h.x; x += 1.0f) for (float y = -h.y + 0.5f; y < h.y; y += 1.0f) for (float z = -h.z + 0.5f; z < h.z; z += 1.0f) cubes.push_back(Vector3(x, y, z));
            cut_up(cubes, s);
            Block b = block(s, h, Transform3D(Basis(), Vector3(-h.x + over, h.y + (falls ? 50.0f : 0.0f), 0)), 0.6f, 1e9f, 2);
            b.strength = 1.5e6f; // rock, as in the game
            std::vector<Block *> all{ &b };
            bool gave = false;
            r_load = 0.0f;
            for (int i = 0; i < 90; i++) {
                step(all, [](const Vector3 &p) { return CLAMP((p.x < 0.0f ? 0.0f : -100.0f) - p.y, -3.0f, 3.0f); }, [](const Vector3 &) { return Ground{ 0.6f, 1e9f }; }, 1.0f / 60.0f);
                gave = gave || b.snapped >= 0;
                for (size_t k = 0; k < b.bend.size(); k++) r_load = MAX(r_load, std::abs(b.bend[k].dot(s.sections[k].axis[1])) / s.sections[k].bears[0]);
            }
            return gave;
        };
        const Vector3 sheet(20, 1, 8); // 2 m thick
        // Bears up to 5.1 m. Its points are 2 m apart: 1.9 out is 2 m from the last one that is borne, 7.9 is 8.
        const auto formula = [&](float l) { return 3.0f * 2600.0f * G * l * l / 2.0f; };
        float held = 0.0f, broke = 0.0f, fell = 0.0f, thick = 0.0f;
        const bool ok = !snaps(sheet, 1.9f, false, held) & snaps(sheet, 7.9f, false, broke) & !snaps(sheet, 0.0f, true, fell) & !snaps(Vector3(20, 10, 8), 7.9f, false, thick);
        const float should = formula(8.0f);
        std::snprintf(buf, sizeof(buf), "MPa: 2 m out %.2f (should %.2f), 8 m out %.2f (should %.2f), falling %.3f, thick %.2f", held / 1e6f, formula(2.0f) / 1e6f, broke / 1e6f, should / 1e6f, fell / 1e6f, thick / 1e6f);
        check(ok && std::abs(broke - should) < 0.15f * should, "blocks.sheet_snaps_over_a_cliff", buf);
    }
}

void test_edits_serialize() {
    VividVoxelEdits a;
    a.carve_sphere(Vector3(-100.5f, -3.0f, 200.25f), 2.5f); // negative coords exercise pack()
    a.carve_box(Vector3(4, 8, 4), Vector3(2, 1, 3), Basis(Vector3(0, 1, 0), 0.6f));
    const std::vector<uint8_t> blob = a.serialize();

    VividVoxelEdits b;
    const bool ok = b.deserialize(blob.data(), blob.size());
    check(ok && b.edit_count() == a.edit_count(), "edits.roundtrip_count");
    check(b.required_floor_y() == a.required_floor_y(), "edits.roundtrip_floor");
    check(b.revision() > 0, "edits.deserialize_bumps");

    // Same carve result through apply_to_grid, sample for sample.
    Grid ga(12, 12, 1.0f), gb(12, 12, 1.0f);
    const Vector3 origin(-106, -9, 194);
    a.apply_to_grid(ga.d.data(), 12, 12, origin, 1.0f);
    b.apply_to_grid(gb.d.data(), 12, 12, origin, 1.0f);
    check(ga.d == gb.d, "edits.roundtrip_grid_identical");
    bool carved = false;
    for (float v : ga.d) carved = carved || v < 0.0f;
    check(carved, "edits.negative_coords_land_in_grid");

    // Corrupt input must be rejected and leave the store as it was.
    std::vector<uint8_t> bad = blob;
    bad[0] ^= 0xFF;
    const int before = b.edit_count();
    check(!b.deserialize(bad.data(), bad.size()) && b.edit_count() == before, "edits.reject_bad_magic");
    check(!b.deserialize(blob.data(), blob.size() - 3) && b.edit_count() == before, "edits.reject_truncated");
    check(!b.deserialize(blob.data(), 4), "edits.reject_header_only");

    VividVoxelEdits empty;
    const std::vector<uint8_t> eb = empty.serialize();
    VividVoxelEdits c;
    check(c.deserialize(eb.data(), eb.size()) && c.is_empty(), "edits.roundtrip_empty");
}

void test_edits_primitives() {
    // One brush = one record, whatever its size.
    VividVoxelEdits big;
    big.carve_sphere(Vector3(0, 0, 0), 20.0f);
    check(big.edit_count() == 1 && big.primitive_count() == 1, "edits.prim_one_record_per_brush");
    const std::vector<uint8_t> blob = big.serialize();
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%d bytes", (int)blob.size());
    check(blob.size() < 200, "edits.prim_blob_small", buf);

    // Primitive and its baked lattice form give the same grid at scale 1.
    VividVoxelEdits a, b;
    a.carve_sphere(Vector3(2.3f, 6.1f, -1.7f), 3.4f);
    a.carve_box(Vector3(5, 7, 2), Vector3(2.5f, 1.2f, 0.8f), Basis(Vector3(0, 1, 0), 0.7f));
    b.carve_sphere(Vector3(2.3f, 6.1f, -1.7f), 3.4f);
    b.carve_box(Vector3(5, 7, 2), Vector3(2.5f, 1.2f, 0.8f), Basis(Vector3(0, 1, 0), 0.7f));
    b.bake_primitives();
    check(b.primitive_count() == 0 && b.edit_count() > 100, "edits.bake_produces_samples");
    Grid ga(20, 16, 1.0f), gb(20, 16, 1.0f);
    a.apply_to_grid(ga.d.data(), 20, 16, Vector3(-6, 0, -9), 1.0f);
    b.apply_to_grid(gb.d.data(), 20, 16, Vector3(-6, 0, -9), 1.0f);
    float maxd = 0.0f;
    for (size_t i = 0; i < ga.d.size(); i++) maxd = std::max(maxd, std::abs(ga.d[i] - gb.d[i]));
    std::snprintf(buf, sizeof(buf), "max diff %.6f", maxd);
    check(maxd < 1e-5f, "edits.bake_equivalent", buf);

    // Finer-than-lattice grid (scale 0.5): every sample inside the sphere is carved, including
    // the half-integer ones the old lattice-sample store could not reach.
    VividVoxelEdits f;
    f.carve_sphere(Vector3(0, 5, 0), 2.0f);
    Grid g(17, 12, 1.0f);
    f.apply_to_grid(g.d.data(), 17, 12, Vector3(-4, 0, -4), 0.5f);
    // sample (gx=9 -> x=0.5, gy=5, gz=8 -> z=0): distance 0.5 from centre -> sdf -1.5
    std::snprintf(buf, sizeof(buf), "v=%.3f", g.at(9, 5, 8));
    check(std::abs(g.at(9, 5, 8) - (-1.5f)) < 5e-3f, "edits.prim_exact_at_fine_grid", buf);

    // Legacy v1 blob (samples only) still loads: one sample at (3, 4, 5) = -2.
    std::vector<uint8_t> v1(16 + 12);
    uint8_t *p = v1.data();
    auto put32 = [&](uint32_t v) { std::memcpy(p, &v, 4); p += 4; };
    put32(0x31454656u); put32(1u);
    const float fl = 4.0f; std::memcpy(p, &fl, 4); p += 4;
    put32(1u);
    const int64_t key = ((int64_t)(3 + (1 << 20)) << 42) | ((int64_t)(4 + (1 << 20)) << 21) | (int64_t)(5 + (1 << 20));
    std::memcpy(p, &key, 8); p += 8;
    const float val = -2.0f; std::memcpy(p, &val, 4);
    VividVoxelEdits legacy;
    const bool ok = legacy.deserialize(v1.data(), v1.size());
    Grid gl(8, 8, 1.0f);
    legacy.apply_to_grid(gl.d.data(), 8, 8, Vector3(0, 0, 0), 1.0f);
    check(ok && legacy.edit_count() == 1 && gl.at(3, 4, 5) == -2.0f, "edits.legacy_v1_loads");

    // EDIT-TIME: stamps survive save/load (VFE3); latest_time survives baking.
    VividVoxelEdits tm;
    tm.carve_sphere(Vector3(0, 3, 0), 2.0f, VividEditBounds(), 12.5);
    tm.carve_box(Vector3(4, 3, 0), Vector3(1, 1, 1), Basis(), VividEditBounds(), 40.25);
    const std::vector<uint8_t> tblob = tm.serialize();
    VividVoxelEdits tl;
    const bool tok = tl.deserialize(tblob.data(), tblob.size());
    std::snprintf(buf, sizeof(buf), "%.2f %.2f latest %.2f", tl.primitive_time(0), tl.primitive_time(1), tl.latest_time());
    check(tok && tl.primitive_time(0) == 12.5 && tl.primitive_time(1) == 40.25 && tl.latest_time() == 40.25,
          "edits.time_roundtrip_vfe3", buf);
    tl.bake_primitives();
    const std::vector<uint8_t> bblob = tl.serialize();
    VividVoxelEdits tb;
    check(tb.deserialize(bblob.data(), bblob.size()) && tb.primitive_count() == 0 && tb.latest_time() == 40.25,
          "edits.latest_time_survives_bake");

    // VFE2 (primitives, no times) still loads; times read as 0. Hand-built: one sphere.
    {
        std::vector<uint8_t> v2(20 + 88);
        uint8_t *q = v2.data();
        auto w32 = [&](uint32_t v) { std::memcpy(q, &v, 4); q += 4; };
        auto wf = [&](float v) { std::memcpy(q, &v, 4); q += 4; };
        auto wi = [&](int32_t v) { std::memcpy(q, &v, 4); q += 4; };
        w32(0x32454656u); w32(2u); wf(1.0f); w32(1u); w32(0u);
        w32(0u);                                   // sphere
        wf(0); wf(5); wf(0);                       // centre
        wf(2); wf(2); wf(2);                       // half (radius in x)
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) wf(r == c ? 1.0f : 0.0f);
        wi(-3); wi(2); wi(-3); wi(3); wi(8); wi(3); // bounds
        VividVoxelEdits l2;
        const bool ok2 = l2.deserialize(v2.data(), v2.size());
        Grid g2(8, 10, 1.0f);
        l2.apply_to_grid(g2.d.data(), 8, 10, Vector3(-4, 0, -4), 1.0f);
        check(ok2 && l2.primitive_count() == 1 && l2.primitive_time(0) == 0.0 &&
              std::abs(g2.at(4, 5, 4) - (-2.0f)) < 5e-3f, "edits.legacy_v2_loads");
    }

    // Auto-bake past MAX_PRIMITIVES keeps the store bounded.
    VividVoxelEdits many;
    for (int i = 0; i <= VividVoxelEdits::MAX_PRIMITIVES; i++) many.carve_sphere(Vector3((float)i * 0.25f, 0, 0), 1.0f);
    check(many.primitive_count() == VividVoxelEdits::KEEP_PRIMITIVES && many.edit_count() > VividVoxelEdits::KEEP_PRIMITIVES, "edits.auto_bake_past_limit");

    // EDIT-HM: heightfield carve. Sphere r=3 at (0,5,0), surface at 6.
    VividVoxelEdits h;
    h.carve_sphere(Vector3(0, 5, 0), 3.0f);
    std::snprintf(buf, sizeof(buf), "centre %.3f edge %.3f out %.3f",
                  h.carve_height(0, 0, 6.0f), h.carve_height(2, 0, 6.0f), h.carve_height(4, 0, 6.0f));
    check(std::abs(h.carve_height(0, 0, 6.0f) - 2.0f) < 1e-4f &&
          std::abs(h.carve_height(2, 0, 6.0f) - (5.0f - std::sqrt(5.0f))) < 1e-4f &&
          h.carve_height(4, 0, 6.0f) == 6.0f, "edits.carve_height_sphere", buf);
    // A brush fully below the surface is a cave: height unchanged.
    check(h.carve_height(0, 0, 9.0f) == 9.0f, "edits.carve_height_cave_ignored");
    // Rotated box (45 deg about Y), surface inside its vertical span -> drops to its bottom.
    VividVoxelEdits hb;
    hb.carve_box(Vector3(0, 4, 0), Vector3(2, 1, 2), Basis(Vector3(0, 1, 0), 0.785398f));
    std::snprintf(buf, sizeof(buf), "%.3f / %.3f", hb.carve_height(0, 0, 4.5f), hb.carve_height(2.5f, 0, 4.5f));
    check(std::abs(hb.carve_height(0, 0, 4.5f) - 3.0f) < 1e-4f &&
          std::abs(hb.carve_height(2.5f, 0, 4.5f) - 3.0f) < 1e-4f, "edits.carve_height_box", buf);

    // ISLANDS: a slab cut leaves the column in two runs; removing the upper one leaves the ground.
    VividVoxelEdits slab;
    slab.carve_box(Vector3(0, 5, 0), Vector3(4, 1, 4), Basis(), VividEditBounds(), 7.0);
    std::vector<std::pair<int, int>> runs = { { INT_MIN, 10 } };
    slab.cut_column(1, 1, runs);
    check(runs.size() == 2 && runs[0].second == 3 && runs[1] == std::make_pair(7, 10), "edits.cut_column_splits");
    runs = { { INT_MIN, 10 } };
    slab.cut_column(20, 0, runs);
    check(runs.size() == 1 && runs[0].second == 10, "edits.cut_column_misses");
    slab.remove_runs({ { 1, 1, 7, 10 } }, 1.0);
    runs = { { INT_MIN, 10 } };
    slab.cut_column(1, 1, runs);
    check(runs.size() == 1 && runs[0].second == 3, "edits.remove_runs_column");
    check(std::abs(slab.carve_height(1, 1, 10.3f) - 4.0f) < 1e-3f && slab.carve_height(2, 1, 10.3f) == 10.3f,
          "edits.remove_runs_height");
    // EDIT-REWIND: the land of any moment comes back, sample by sample, also after a save.
    VividVoxelEdits past;
    past.carve_box(Vector3(0, 8, 0), Vector3(6, 1, 6), Basis(), VividEditBounds(), 1.0);
    past.remove_runs({ { 1, 1, 10, 14 }, { 2, 1, 10, 14 } }, 2.0);
    past.add_layers({ { 1, 1, 6.0f, 8.5f, true } }, 3.0);
    const auto column_at = [](const VividVoxelEdits &e, int x, int z) {
        std::vector<std::pair<int, int>> r(1, { -50, 14 });
        e.cut_column(x, z, r);
        return r;
    };
    const auto then = column_at(past, 1, 1);
    const std::vector<uint8_t> past_blob = past.serialize();
    past.carve_sphere(Vector3(1, 5, 1), 3.0f, VividEditBounds(), 4.0);
    past.remove_runs({ { 1, 1, -5, 1 } }, 5.0);
    past.add_layers({ { 1, 1, 0.0f, 12.0f, true } }, 6.0);
    check(column_at(past, 1, 1) != then, "edits.rewind_setup");
    check(past.rewind(3.0).valid && column_at(past, 1, 1) == then && past.latest_time() == 3.0, "edits.rewind_restores");
    uint32_t blob_version = 0;
    VividVoxelEdits past_loaded;
    check(past_loaded.deserialize(past_blob.data(), past_blob.size(), &blob_version) && blob_version == 7 && past_loaded.rewind(1.5).valid &&
          column_at(past_loaded, 1, 1).size() == 2, "edits.rewind_after_load");
    check(!past.rewind(3.0).valid, "edits.rewind_nothing");
    // CAUSE: one blow of several goes back, wherever in the store it is, and the others stay as they are.
    {
        const auto same = [](const VividVoxelEdits &p_a, const VividVoxelEdits &p_b) {
            VividVoxelEdits a, b; // a baked brush is known at the samples only: both as samples
            a.copy_from(p_a);
            b.copy_from(p_b);
            if (a.baked_count() + b.baked_count() > 0) { a.bake_primitives(); b.bake_primitives(); }
            Grid ga(16, 20, 1.0f), gb(16, 20, 1.0f);
            a.apply_to_grid(ga.d.data(), 16, 20, Vector3(-8, 0, -8), 1.0f);
            b.apply_to_grid(gb.d.data(), 16, 20, Vector3(-8, 0, -8), 1.0f);
            for (size_t i = 0; i < ga.d.size(); i++) if (std::abs(ga.d[i] - gb.d[i]) > 1e-5f) return false;
            for (int x = -7; x < 8; x++) if (a.carve_height((float)x, 1.0f, 14.2f) != b.carve_height((float)x, 1.0f, 14.2f)) return false;
            return true;
        };
        // 40 overlapping brushes, a third of them of blow 2, with a hole and a heap of each blow.
        const auto fill = [](VividVoxelEdits &e, bool p_second) {
            for (int i = 0; i < 40; i++)
                if (i % 3 != 1 || p_second) e.carve_sphere(Vector3((float)(i % 7) - 3.0f, 10.0f + (float)(i % 4), (float)(i % 5) - 2.0f), 1.5f + 0.1f * (float)(i % 6), VividEditBounds(), 1.0 + i, i % 3 == 1 ? 2 : 1);
            if (p_second) e.remove_runs({ { 6, 1, 9, 13, 2 }, { 7, 1, 9, 13, 2 } }, 50.0);
            e.remove_runs({ { 6, 2, 9, 13, 1 } }, 51.0);
            e.add_layers({ { -6, 1, 13.0f, 15.0f, true, 1 } }, 52.0);
            if (p_second) e.add_layers({ { -6, 1, 13.0f, 17.0f, true, 2 }, { -5, 1, 13.0f, 16.0f, true, 2 } }, 53.0);
        };
        bool all = true;
        for (const int keep : { 1000, 10, 0 }) { // brushes as they are, some baked, all of them
            VividVoxelEdits with, without;
            fill(with, true);
            fill(without, false);
            if (keep < 1000) { with.bake_primitives(keep); without.bake_primitives(keep); }
            all = all && !same(with, without);
            const std::vector<uint8_t> blob = with.serialize();
            VividVoxelEdits loaded;
            all = all && loaded.deserialize(blob.data(), blob.size()) && loaded.newest_cause() == 2 && same(loaded, with);
            all = all && with.undo({ 2 }, 0.0).valid && loaded.undo({ 2 }, 0.0).valid && same(with, without) && same(loaded, without) && !with.undo({ 2 }, 0.0).valid;
        }
        check(all, "edits.undo_one_blow");
        // A moment a hair before the blow, closer than a float can tell, in a world of an hour and of a week.
        bool hair = true;
        for (const double clock : { 909.45, 3600.7, 86400.3, 604800.9 }) {
            const double when = (double)(float)clock, before = when - 0.3 * (when - (double)std::nextafter((float)clock, 0.0f));
            VividVoxelEdits e;
            e.carve_box(Vector3(0, 10, 0), Vector3(2, 2, 2), Basis(), VividEditBounds(), clock, 7);
            hair = hair && (float)before == (float)clock && !e.undo({ 7 }, when).valid && e.done_after(before).size() == 1 && e.undo({ 7 }, before).valid && e.is_empty();
        }
        check(hair, "edits.undo_a_hair_before");
        VividVoxelEdits half;
        fill(half, true);
        const std::vector<VividVoxelEdits::Deed> late = half.done_after(49.5), here = half.done_after(0.0, Vector3(7.4f, 11, 1), 0.5f);
        check(late.size() == 4 && late.front().cause == 1 && late.front().time == 51.0f && late.back().cause == 2 && late.back().time == 53.0f, "edits.done_after_time");
        check(here.size() == 1 && here[0].cause == 2 && here[0].time == 50.0f, "edits.done_after_place");
        VividVoxelEdits dug; // many more than are read brush by brush: still every one can go back
        for (int i = 0; i < 1500; i++) dug.carve_sphere(Vector3((float)(i % 11) - 5.0f, 5.0f + (float)(i % 9), (float)(i % 7) - 3.0f + 0.0001f * (float)i), 1.2f, VividEditBounds(), 1.0 + i, 1 + (uint32_t)i);
        std::vector<uint32_t> most;
        for (uint32_t i = 101; i <= 1500; i++) most.push_back(i);
        VividVoxelEdits few;
        for (int i = 0; i < 100; i++) few.carve_sphere(Vector3((float)(i % 11) - 5.0f, 5.0f + (float)(i % 9), (float)(i % 7) - 3.0f + 0.0001f * (float)i), 1.2f, VividEditBounds(), 1.0 + i, 1 + (uint32_t)i);
        const uint64_t undo0 = vivid_prof::now_usec();
        const bool undone = dug.baked_count() > 1000 && dug.undo(most, 0.0).valid;
        std::snprintf(buf, sizeof(buf), "%.1f ms", (double)(vivid_prof::now_usec() - undo0) / 1000.0);
        check(undone && dug.baked_count() + dug.primitive_count() == 100 && same(dug, few), "edits.undo_past_the_bake", buf);
    }
    // BLADE: takes nothing; once one side is gone the face is the plane, at any step of the grid and
    // for the far ground alike.
    {
        VividVoxelEdits e;
        const Basis tilt(Vector3(0, 0, 1), 0.3f);
        const Vector3 at(8.0f, 5.3f, 8.0f), n = tilt.get_column(1);
        e.part(at, Vector2(20, 20), tilt, VividEditBounds(), 1.0);
        std::vector<std::pair<int, int>> whole(1, { -50, 12 });
        e.cut_column(8, 8, whole);
        check(whole.size() == 1 && whole[0].second == 12 && e.blades().size() == 1, "edits.blade_takes_nothing");
        std::vector<VividVoxelEdits::Run> gone;
        for (int z = -4; z < 24; z++)
            for (int x = -4; x < 24; x++) {
                int y = 12;
                while (e.blades()[0].side(Vector3((float)x, (float)(y - 1), (float)z)) >= 0.0f) y--;
                gone.push_back({ x, z, y, 12 });
            }
        e.remove_runs(gone, 1.0);
        for (const float step : { 1.0f, 2.0f }) {
            const int size = 17, tall = 28;
            const float origin = step == 1.0f ? 0.0f : -4.0f;
            std::vector<float> grid((size_t)size * size * tall);
            for (int z = 0; z < size; z++) for (int y = 0; y < tall; y++) for (int x = 0; x < size; x++) grid[(size_t)(z * tall + y) * size + x] = 12.4f - (float)(y - 10);
            e.apply_to_grid(grid.data(), size, tall, Vector3(origin, -10.0f, origin), step);
            float worst = 0.0f;
            for (int z = 4; z < 12; z++)
                for (int x = 4; x < 12; x++)
                    for (int y = 0; y + 1 < tall; y++) {
                        const float a = grid[(size_t)(z * tall + y) * size + x], b = grid[(size_t)(z * tall + y + 1) * size + x];
                        if (a < 0.0f || b >= 0.0f) continue;
                        const Vector3 p(origin + (float)x * step, -10.0f + (float)y + a / (a - b), origin + (float)z * step);
                        worst = std::max(worst, std::abs(n.dot(p - at)));
                        worst = std::max(worst, std::abs(e.carve_height(p.x, p.z, 12.4f) - p.y));
                    }
            std::snprintf(buf, sizeof(buf), "step %.0f: %.3f m off", step, worst);
            check(worst < 0.03f, "edits.blade_face_is_flat", buf);
        }
        VividVoxelEdits back;
        const std::vector<uint8_t> file = e.serialize();
        check(back.deserialize(file.data(), file.size()) && back.blades().size() == 1 && back.blades()[0].parts(Vector3(8, 5, 8), Vector3(8, 6, 8)) &&
              !back.blades()[0].parts(Vector3(8, 6, 8), Vector3(8, 7, 8)), "edits.blade_roundtrip");
        back.bake_primitives();
        check(back.blades().size() == 1, "edits.blade_survives_bake");
    }
    // FISSURE: the three readers agree on a crack that runs slanting to the lattice, and it closes with depth.
    {
        VividVoxelEdits crack;
        const Vector3 along = Vector3(1, 0, 0.6f).normalized();
        crack.carve_wedge(Vector3(0, 40, 0), Vector3(9, 1.4f, 12), Basis(along, Vector3(0, 1, 0).cross(along), Vector3(0, 1, 0)));
        constexpr int N = 41, H = 41;
        std::vector<float> d((size_t)N * N * H);
        const Vector3 from(-20, 10, -20);
        for (int z = 0; z < N; z++) for (int y = 0; y < H; y++) for (int x = 0; x < N; x++) d[(size_t)(z * H + y) * N + x] = 40.3f - (10.0f + (float)y);
        crack.apply_to_grid(d.data(), N, H, from, 1.0f);
        int wrong = 0, open_top = 0, open_low = 0;
        float off = 0.0f;
        for (int z = 1; z < N - 1; z++)
            for (int x = 1; x < N - 1; x++) {
                std::vector<std::pair<int, int>> runs(1, { 10, 40 });
                crack.cut_column(x - 20, z - 20, runs);
                int top = 9;
                for (int y = 0; y < H; y++) {
                    const bool solid = d[(size_t)(z * H + y) * N + x] >= 0.0f;
                    bool listed = false;
                    for (const auto &r : runs) listed = listed || (10 + y >= r.first && 10 + y <= r.second);
                    wrong += solid != listed && 10 + y <= 40;
                    if (solid) top = 10 + y;
                    open_top += !solid && 10 + y == 39;
                    open_low += !solid && 10 + y == 30;
                }
                off = std::max(off, std::abs(crack.carve_height((float)(x - 20), (float)(z - 20), 40.3f) - (float)top - 0.5f));
            }
        std::snprintf(buf, sizeof(buf), "wrong %d, open %d at the top, %d ten metres down, height off by %.2f", wrong, open_top, open_low, off);
        check(wrong == 0 && open_top > open_low && open_low > 12 && off <= 0.6f, "edits.fissure", buf);
    }
    // STATICS: a shelf `length` m out of a wall, `thick` m thick; a bridge is held at both ends.
    {
        using namespace vivid_statics;
        const auto falls = [](int length, int wide, float thick, float mpa, bool bridge, float block = 0.0f) {
            std::vector<Slab> s;
            std::vector<Joint> j;
            for (int x = 0; x < length; x++)
                for (int z = 0; z < wide; z++) {
                    const int i = (int)s.size();
                    s.push_back({ x, z, 0, (int)thick - 1, thick * 2600.0f * 9.8f + (x == length - 1 ? block : 0.0f), false });
                    if (x == 0 || (bridge && x == length - 1)) j.push_back({ i, -1, thick, mpa * 1e6f });
                    if (x > 0) j.push_back({ i, i - wide, thick, mpa * 1e6f });
                    if (z > 0) j.push_back({ i, i - 1, thick, mpa * 1e6f });
                }
            int n = 0;
            for (const int p : broken_parts(s, j, [] { return false; })) n += p >= 0;
            return n;
        };
        check(falls(8, 5, 2.0f, 1.0f, false) > 30 && falls(8, 5, 8.0f, 1.0f, false) == 0, "statics.thin_shelf_breaks_thick_holds");
        check(falls(3, 5, 2.0f, 0.03f, false) > 0 && falls(3, 5, 2.0f, 1.0f, false) == 0, "statics.soil_is_weaker");
        check(falls(9, 5, 3.0f, 1.0f, false) > 0 && falls(9, 5, 3.0f, 1.0f, true) == 0, "statics.bridge_outlasts_shelf");
        check(falls(4, 1, 3.0f, 1.0f, false) == 0 && falls(4, 1, 3.0f, 1.0f, false, 2.0e6f) > 0, "statics.weight_on_a_neck");

        // SLUMP: a wall of soil 6 m high runs down to its slope; rock under it stays, nothing is lost.
        const auto column = [](int x, int z) { Soil c; if (z < 0 || z > 23) { c.natural = c.top = c.hard = 9.0f; return c; } c.natural = 6.0f; c.top = x < 0 ? 6.0f : 0.0f; c.hard = x < 0 ? 2.0f : 0.0f; c.slope = 0.9f; return c; };
        SoilMap soil;
        std::vector<int64_t> open;
        for (int z = 0; z < 24; z++) open.push_back(soil_key(-1, z));
        const bool moving = slump(soil, open, 400, column);
        double sum = 0.0;
        float steep = 0.0f, low = 1e9f;
        for (const auto &c : soil) {
            sum += (double)c.second.top - c.second.was;
            const int x = (int)(c.first >> 32), z = (int)(int32_t)(uint32_t)c.first;
            if (x < 0) low = std::min(low, c.second.top);
            const auto next = soil.find(soil_key(x + 1, z));
            if (next != soil.end() && c.second.top > c.second.hard + 0.05f) steep = std::max(steep, c.second.top - next->second.top);
        }
        std::snprintf(buf, sizeof(buf), "lost %.3f, steepest %.2f, lowest %.2f", sum, steep, low);
        check(!moving && std::abs(sum) < 0.01 && steep < 1.1f && low >= 1.99f && low < 5.0f, "statics.slump", buf);
    }
    // COHESION: a vertical wall stands to 4c/g tan(45 + f/2) (Rankine), and any slope of friction alone.
    {
        using namespace vivid_statics;
        const float grip = 7.65f, slope = std::tan(Math::deg_to_rad(42.0f)), most = grip * std::tan(Math::deg_to_rad(45.0f + 21.0f));
        check(stands(grip, slope, 0.99f * most, 1e-3f) && !stands(grip, slope, 1.01f * most, 1e-3f) && stands(grip, slope, 100.0f, 100.0f / slope + 0.1f) &&
              !stands(0.0f, slope, 2.0f, 1.0f), "statics.culmann");
        const auto trench = [&](float p_deep, float &r_moved) { // 3 m wide, soil all the way down
            const auto column = [&](int x, int z) { (void)z; Soil c; c.natural = 0.0f; c.top = std::abs(x) <= 1 ? -p_deep : 0.0f; c.hard = -60.0f; c.slope = slope; c.grip = grip; c.whole = c.top; return c; };
            SoilMap soil;
            std::vector<int64_t> open;
            for (int z = 0; z < 6; z++) { open.push_back(soil_key(-2, z)); open.push_back(soil_key(2, z)); }
            slump(soil, open, 80, column);
            double sum = 0.0;
            r_moved = 0.0f;
            for (const auto &c : soil) { sum += (double)c.second.top - c.second.was; r_moved = std::max(r_moved, std::abs(c.second.top - c.second.was)); }
            return std::abs(sum) < 0.01;
        };
        float shallow = 0.0f, deep = 0.0f;
        const bool kept = trench(12.0f, shallow) & trench(30.0f, deep);
        std::snprintf(buf, sizeof(buf), "12 m moved %.2f, 30 m moved %.2f", shallow, deep);
        check(kept && shallow == 0.0f && deep > 2.0f, "statics.trench_stands", buf);
    }
    // SEAM-HEAL: a brush that only the neighbour has recorded.
    VividEditBounds left, right, left_own;
    left.min_voxel = Vector3i(-8, -1000, -8); left.max_voxel = Vector3i(40, 1000, 40); left.valid = true;
    right.min_voxel = Vector3i(24, -1000, -8); right.max_voxel = Vector3i(72, 1000, 40); right.valid = true;
    left_own.min_voxel = Vector3i(0, 0, 0); left_own.max_voxel = Vector3i(31, 0, 31); left_own.valid = true;
    VividVoxelEdits west, east;
    west.carve_sphere(Vector3(31, 10, 10), 5.0f, left, 1.0);
    west.remove_runs({ { 30, 10, 2, 3 } }, 1.0, left);
    east.adopt(west, left_own, right);
    check(column_at(east, 30, 10) == column_at(west, 30, 10) && column_at(east, 33, 10) == column_at(west, 33, 10), "edits.adopt_neighbour");

    // HM-SPIKES: a hill taken down in twenty slices, every one of them removed.
    VividVoxelEdits slices;
    for (int k = 0; k < 20; k++) {
        const float y = 95.0f - 4.0f * (float)k;
        slices.carve_box(Vector3(0, y, 0), Vector3(4, 1, 4), Basis(), VividEditBounds(), (double)k);
        slices.remove_runs({ { 1, 1, (int)y + 2, (int)y + 5 } }, 1.0);
    }
    check(std::abs(slices.carve_height(1, 1, 99.4f) - 18.0f) < 1e-3f, "edits.many_slices_height");
    slices.bake_primitives();
    check(slices.carve_height(1, 1, 99.4f) < 19.0f, "edits.many_slices_height_baked");
    // The top sample (99) was cave air: never recorded as gone, and a cut lies between it and the rest.
    VividVoxelEdits cave;
    cave.carve_box(Vector3(0, 97, 0), Vector3(4, 1, 4));
    cave.remove_runs({ { 1, 1, 60, 95 } }, 1.0);
    check(cave.carve_height(1, 1, 99.4f) < 61.0f, "edits.cave_air_is_no_needle");
    const std::vector<uint8_t> slab_file = slab.serialize();
    VividVoxelEdits back;
    runs = { { INT_MIN, 10 } };
    const bool loaded = back.deserialize(slab_file.data(), slab_file.size());
    back.cut_column(1, 1, runs);
    check(loaded && runs.size() == 1 && runs[0].second == 3, "edits.remove_runs_roundtrip");
    check(!back.deserialize(slab_file.data(), slab_file.size() - 1), "edits.truncated_slab_file_rejected");
    check(slab.cut_time_at(Vector3(0, 4, 0)) == 7.0f && slab.cut_time_at(Vector3(0, 10, 0)) < 0.0f, "edits.cut_time_at");
    Grid cutg = plane_grid(9, 14, 10.0f);
    slab.apply_to_grid(cutg.d.data(), 9, 14, Vector3(0, 0, 0), 1.0f);
    check(cutg.at(1, 8, 1) < 0.0f && cutg.at(2, 8, 1) > 0.0f && cutg.at(1, 5, 1) < 0.0f && cutg.at(1, 3, 1) > 0.0f, "edits.remove_runs_grid");
    // The run model and the density grid agree on every sample, for a tilted cut too.
    VividVoxelEdits tilt;
    tilt.carve_box(Vector3(0.3f, 9, 0.7f), Vector3(9, 1.1f, 9), Basis(Vector3(0.3f, 0.2f, 1).normalized(), 0.6f));
    tilt.carve_sphere(Vector3(3, 14, 2), 3.0f);
    tilt.carve_cone(Vector3(-4, 10, -4), 0.7f, 9.0f);
    Grid tg = plane_grid(21, 24, 18.4f);
    tilt.apply_to_grid(tg.d.data(), 21, 24, Vector3(-10, 0, -10), 1.0f);
    int differ = 0;
    for (int z = 0; z < 21; z++)
        for (int x = 0; x < 21; x++) {
            runs = { { INT_MIN, 18 } };
            tilt.cut_column(x - 10, z - 10, runs);
            for (int y = 0; y < 24; y++) {
                bool solid = false;
                for (const auto &r : runs) solid = solid || (y >= r.first && y <= r.second);
                differ += solid != (tg.at(x, y, z) >= 0.0f);
            }
        }
    std::snprintf(buf, sizeof(buf), "%d samples differ", differ);
    check(differ == 0, "edits.cut_column_matches_grid", buf);
    // Broken off, heaped over, broken off again: the second time counts too.
    VividVoxelEdits twice;
    twice.remove_runs({ { 0, 0, 14, 18 } }, 1.0);
    twice.add_layers({ { 0, 0, 12.0f, 17.3f, true } }, 2.0);
    const uint32_t heaped_over = twice.revision();
    twice.remove_runs({ { 0, 0, 14, 17 } }, 3.0);
    runs = { { INT_MIN, 18 } };
    twice.cut_column(0, 0, runs);
    check(twice.revision() != heaped_over && runs.back().second == 13, "edits.removed_again");
    const uint32_t clear = twice.revision();
    twice.remove_runs({ { 0, 0, 14, 17 } }, 4.0);
    check(twice.revision() == clear, "edits.removed_once_is_enough");
    // EDIT-LAYER: a heap put into an old crater, cut again, a print pressed in, a piece taken out.
    VividVoxelEdits heap;
    heap.carve_sphere(Vector3(0, 18, 0), 4.0f, VividEditBounds(), 1.0);
    std::vector<VividVoxelEdits::Layer> mound, print;
    for (int z = -7; z <= 7; z++)
        for (int x = -7; x <= 7; x++) mound.push_back({ x, z, 13.0f, 21.3f - 0.4f * (float)(std::abs(x) + std::abs(z)), true });
    for (int z = 2; z <= 5; z++)
        for (int x = 2; x <= 5; x++) print.push_back({ x, z, 16.6f, 30.0f, false });
    heap.add_layers(mound, 2.0);
    check(std::abs(heap.carve_height(0, 0, 18.4f) - 21.3f) < 1e-3f && heap.required_ceiling_y() == 21.3f, "edits.layer_fills_crater");
    heap.carve_box(Vector3(-4, 19, 0), Vector3(2.2f, 2.3f, 2.2f), Basis(Vector3(0, 0, 1), 0.3f), VividEditBounds(), 3.0);
    heap.add_layers(print, 4.0);
    heap.remove_runs({ { 0, -3, 17, 21 } }, 1.0);
    check(std::abs(heap.carve_height(3, 3, 18.4f) - 16.6f) < 1e-3f && heap.carve_height(-4, 0, 18.4f) < 17.5f, "edits.layer_order");
    const auto agree = [&](const VividVoxelEdits &p_e) {
        Grid hg = plane_grid(21, 30, 18.4f);
        p_e.apply_to_grid(hg.d.data(), 21, 30, Vector3(-10, 0, -10), 1.0f);
        int bad = 0;
        for (int z = 0; z < 21; z++)
            for (int x = 0; x < 21; x++) {
                runs = { { INT_MIN, 18 } };
                p_e.cut_column(x - 10, z - 10, runs);
                for (int y = 0; y < 30; y++) {
                    bool solid = false;
                    for (const auto &r : runs) solid = solid || (y >= r.first && y <= r.second);
                    bad += solid != (hg.at(x, y, z) >= 0.0f);
                }
            }
        return bad;
    };
    differ = agree(heap);
    std::snprintf(buf, sizeof(buf), "%d samples differ", differ);
    check(differ == 0, "edits.layer_column_matches_grid", buf);
    const std::vector<uint8_t> heap_file = heap.serialize();
    VividVoxelEdits heap_back;
    check(heap_back.deserialize(heap_file.data(), heap_file.size()) && heap_back.carve_height(1, 0, 18.4f) == heap.carve_height(1, 0, 18.4f) &&
          std::abs(heap_back.carve_height(3, 3, 18.4f) - 16.6f) < 1e-3f && heap_back.required_ceiling_y() == 21.3f && agree(heap_back) == 0,
          "edits.layer_roundtrip");
    heap.bake_primitives();
    check(std::abs(heap.carve_height(0, 0, 18.4f) - 21.3f) < 1e-3f && heap.carve_height(-4, 0, 18.4f) < 17.5f, "edits.layer_survives_bake");
    // A slumped pit: 45 degree cone, apex 4 below the surface.
    VividVoxelEdits pit;
    pit.carve_cone(Vector3(0, 6, 0), 1.0f, 6.0f);
    check(std::abs(pit.carve_height(0, 0, 10.0f) - 6.0f) < 1e-3f && std::abs(pit.carve_height(3, 0, 10.0f) - 9.0f) < 1e-3f &&
          pit.carve_height(5, 0, 10.0f) == 10.0f, "edits.cone");
}

// ---------------------------------------------------------------- meshers

template <typename M>
bool mesh_indices_valid(const M &p_mesh) {
    const int vc = p_mesh.vertices.size();
    const int ic = p_mesh.indices.size();
    if (ic == 0 || ic % 3 != 0) return false;
    const int32_t *idx = p_mesh.indices.ptr();
    for (int i = 0; i < ic; i++)
        if (idx[i] < 0 || idx[i] >= vc) return false;
    return true;
}

void test_surface_nets_plane() {
    // Production layout: chunk 16, step 1, halo 2 on both sides (see generate_voxel_mesh_data).
    const int chunk = 16, halo = 2, sx = chunk + 1 + 2 * halo, sy = 17;
    const float h = 5.3f;
    Grid g = plane_grid(sx, sy, h);
    VividSurfaceNetsMesher::MeshData m =
        VividSurfaceNetsMesher::generate_mesh(g.d.data(), sx, sx - 1, 1, 0.0f, sy, 0.0f, halo, halo);

    check(m.vertices.size() > 0, "sn.plane_not_empty");
    check(mesh_indices_valid(m), "sn.plane_indices_valid");
    check(m.normals.size() == m.vertices.size(), "sn.plane_normals_per_vertex");

    float max_dy = 0.0f, max_nerr = 0.0f, min_x = 1e9f, max_x = -1e9f;
    for (int i = 0; i < m.vertices.size(); i++) {
        const Vector3 v = m.vertices[i];
        const Vector3 n = m.normals[i];
        max_dy = std::max(max_dy, std::abs(v.y - h));
        max_nerr = std::max(max_nerr, (n - Vector3(0, 1, 0)).length());
        min_x = std::min(min_x, std::min(v.x, v.z));
        max_x = std::max(max_x, std::max(v.x, v.z));
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "max |y-h| = %.4f", max_dy);
    check(max_dy < 0.02f, "sn.plane_vertices_on_surface", buf);
    std::snprintf(buf, sizeof(buf), "max |n-up| = %.4f", max_nerr);
    check(max_nerr < 0.02f, "sn.plane_normals_up", buf);
    std::snprintf(buf, sizeof(buf), "xz range [%.2f, %.2f]", min_x, max_x);
    // Dual grid: vertices sit at cell centres, and the chunk owns the cell straddling its min
    // border, so a flat plane spans [-0.5, chunk - 0.5]. The neighbour places its last vertex at
    // the same world point (its local chunk - 0.5), which is what closes the seam.
    check(std::abs(min_x + 0.5f) < 0.01f && std::abs(max_x - ((float)chunk - 0.5f)) < 0.01f,
          "sn.plane_local_space", buf);

    // Winding faces outward: geometric normal of each triangle points up.
    int bad_wind = 0;
    for (int i = 0; i + 2 < m.indices.size(); i += 3) {
        const Vector3 a = m.vertices[m.indices[i]], b = m.vertices[m.indices[i + 1]],
                      c = m.vertices[m.indices[i + 2]];
        // Godot front faces are clockwise: (c-a) x (b-a) is the outward normal.
        if ((c - a).cross(b - a).y <= 0.0f) bad_wind++;
    }
    std::snprintf(buf, sizeof(buf), "%d wrong", bad_wind);
    check(bad_wind == 0, "sn.plane_winding_outward", buf);
}

void test_input_bindings() {
    // Parser: every token kind, round trip through describe().
    Vector<Ref<InputEvent>> ev;
    const bool ok = vivid_input::parse_bindings("key:Q, mouse:2, joy_button:1, joy_axis:3-", ev);
    String back;
    for (const Ref<InputEvent> &e : ev) back += (back.is_empty() ? "" : ", ") + vivid_input::describe(e);
    check(ok && ev.size() == 4 && back == "key:Q, mouse:2, joy_button:1, joy_axis:3-",
          "input.parse_roundtrip", back.utf8().get_data());
    check(!vivid_input::parse_bindings("key:NoSuchKey", ev) && ev.is_empty() &&
          !vivid_input::parse_bindings("joy_axis:2", ev) && !vivid_input::parse_bindings("mouse:0", ev) &&
          !vivid_input::parse_bindings("pedal:1", ev), "input.parse_rejects_malformed");

    // setup() against a scratch settings file: defaults registered for every action, the file
    // is written with them, and a user override replaces exactly that action's binding.
    const String saved_path = vivid_settings::get_path();
    const String path = "user://selftest_settings.cfg";
    DirAccess::remove_absolute(ProjectSettings::get_singleton()->globalize_path(path));
    vivid_settings::set_path(path);
    vivid_input::reset_for_tests();
    vivid_input::setup();
    int missing = 0;
    InputMap *map = InputMap::get_singleton();
    for (int i = 0; i < vivid_input::action_count(); i++) {
        if (!map->has_action(vivid_input::action_name(i)) || map->action_get_events(vivid_input::action_name(i)).is_empty()) missing++;
    }
    check(missing == 0, "input.defaults_registered");
    check(FileAccess::file_exists(path) && vivid_settings::get("input", "dash", String()) == String("key:Shift, joy_button:1"),
          "input.defaults_written_to_settings");

    vivid_settings::set("input", "dash", "key:K");
    vivid_settings::save();
    vivid_settings::reset();
    vivid_input::reset_for_tests();
    vivid_input::setup();
    const TypedArray<InputEvent> dash = map->action_get_events(vivid_input::DASH);
    check(dash.size() == 1 && vivid_input::describe(dash[0]) == "key:K", "input.user_override_applied");

    // MOVED-KEYS: a line that is still the default of an older version follows the new one, a chosen one stays.
    vivid_settings::set("input", "dash", "key:Q, joy_button:1");
    vivid_settings::set("input", "cast", "key:P");
    vivid_settings::save();
    vivid_settings::reset();
    vivid_input::reset_for_tests();
    for (const char *one : { "dash", "cast" }) map->erase_action(one);
    vivid_input::setup();
    check(vivid_settings::get("input", "dash", String()) == String("key:Shift, joy_button:1") && vivid_input::key_label("dash") == "Shift" &&
              vivid_input::key_label("cast") == "P", "input.old_default_follows_the_new_one");

    DirAccess::remove_absolute(ProjectSettings::get_singleton()->globalize_path(path));
    vivid_settings::set_path(saved_path);
    vivid_input::reset_for_tests();
}

void test_surface_nets_skirts() {
    // Plane at step 2 (chunk 16 -> 8 cells per side): skirts on the four borders only.
    // The grid is full resolution (halo in samples = world units); the mesher strides it.
    const int chunk = 16, step = 2, halo = 2 * step, sx = chunk + 1 + 2 * halo, sy = 17;
    Grid g = plane_grid(sx, sy, 5.3f);
    VividSurfaceNetsMesher::MeshData m =
        VividSurfaceNetsMesher::generate_mesh(g.d.data(), sx, sx - 1, step, 0.0f, sy, 0.0f, halo, halo);
    const int v0 = (int)m.vertices.size(), i0 = (int)m.indices.size();
    const float depth = 5.0f;
    const int quads = VividSurfaceNetsMesher::add_border_skirts(m, chunk, step, depth);
    char buf[128];
    // Border edges of an n x n quad grid: 4n.
    std::snprintf(buf, sizeof(buf), "quads %d, verts %d->%d, tris %d->%d", quads, v0, (int)m.vertices.size(), i0 / 3, (int)m.indices.size() / 3);
    check(quads > 0 && quads % 4 == 0 && (int)m.indices.size() > i0 + quads * 6, "sn.skirt_border_edges", buf);
    bool low_ok = true;
    for (int i = v0; i < (int)m.vertices.size(); i++) {
        const float y = m.vertices[i].y; // the lip row stays at the surface, the skirt row hangs
        if (std::abs(y - (5.3f - depth)) > 0.06f && std::abs(y - 5.3f) > 0.06f) low_ok = false;
    }
    check(low_ok && mesh_indices_valid(m), "sn.skirt_vertices_lowered");
    // LOD-LIP: seen from above the mesh must reach the +X/+Z border, or the neighbour leaves a gap.
    float reach_x = 0.0f, reach_z = 0.0f;
    for (int i = v0; i < m.vertices.size(); i++) {
        if (m.vertices[i].y < 5.3f - 0.5f) continue; // lowered row
        reach_x = std::max(reach_x, (float)m.vertices[i].x);
        reach_z = std::max(reach_z, (float)m.vertices[i].z);
    }
    check(reach_x >= (float)chunk && reach_z >= (float)chunk, "sn.lip_reaches_border");
    // SKIRT-SLIT: a slit 3 high across the whole chunk stays open at the borders.
    Grid cut = plane_grid(sx, sy, 13.3f);
    VividVoxelEdits slit;
    slit.carve_box(Vector3(8, 6.5f, 8), Vector3(40, 1.5f, 40));
    slit.apply_to_grid(cut.d.data(), sx, sy, Vector3((float)-halo, 0, (float)-halo), 1.0f);
    VividSurfaceNetsMesher::MeshData c =
        VividSurfaceNetsMesher::generate_mesh(cut.d.data(), sx, sx - 1, step, 0.0f, sy, 0.0f, halo, halo);
    VividSurfaceNetsMesher::add_border_skirts(c, chunk, step, depth);
    int inside = 0;
    for (int i = 0; i < c.vertices.size(); i++) inside += c.vertices[i].y > 5.4f && c.vertices[i].y < 7.6f;
    check(c.vertices.size() > 0 && inside == 0, "sn.skirt_keeps_slit_open");
}

void test_surface_nets_bricks_match_full() {
    // A carved plane, so bricks see a non-trivial surface. Union of 8^3 bricks == whole mesh.
    const int chunk = 16, halo = 2, sx = chunk + 1 + 2 * halo, sy = 17;
    Grid g = plane_grid(sx, sy, 8.4f);
    VividVoxelEdits e;
    e.carve_sphere(Vector3(8.5f, 8.0f, 8.5f), 4.0f);
    e.apply_to_grid(g.d.data(), sx, sy, Vector3(-halo, 0, -halo), 1.0f);

    VividSurfaceNetsMesher::MeshData full =
        VividSurfaceNetsMesher::generate_mesh(g.d.data(), sx, sx - 1, 1, 0.0f, sy, 0.6f, halo, halo);
    int brick_tris = 0;
    const int B = 8;
    for (int bz = 0; bz < sx; bz += B)
        for (int by = 0; by < sy; by += B)
            for (int bx = 0; bx < sx; bx += B) {
                const int lo[3] = {bx, by, bz};
                const int hi[3] = {bx + B, by + B, bz + B};
                VividSurfaceNetsMesher::MeshData m = VividSurfaceNetsMesher::generate_brick_mesh(
                    g.d.data(), sx, sx - 1, 1, 0.0f, sy, 0.6f, halo, halo, lo, hi);
                brick_tris += m.indices.size() / 3;
            }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "full %d bricks %d", (int)(full.indices.size() / 3), brick_tris);
    check(full.indices.size() > 0 && brick_tris == full.indices.size() / 3, "sn.bricks_union_equals_full", buf);
}

// ===== The ground as a mesher sees it =====

// The noises a real world has: caves and overhangs move the field below the surface.
Ref<VividBiomeData> test_biome(int p_seed, bool p_caves) {
    const auto noise = [](int p_s, float p_frequency) {
        Ref<FastNoiseLite> n;
        n.instantiate();
        n->set_seed(p_s);
        n->set_frequency(p_frequency);
        return n;
    };
    Ref<VividBiomeData> b;
    b.instantiate();
    b->set_base_noise(noise(3, 0.01f));
    b->set_hills_ratio(0.4f);
    b->set_mountains_ratio(0.4f);
    if (p_caves) {
        b->set_cave_noise(noise(5, 0.05f));
        b->set_overhang_noise(noise(7, 0.03f));
        b->set_overhang_intensity(0.09f);
    }
    b->set_master_seed(p_seed);
    return b;
}

// A chunk's density the way VividSparseVoxelChunk works it out, brushes included.
struct Sampled {
    VividVoxelGrid grid;
    float at(int x, int y, int z) const { // world coordinates; NaN outside
        const int i = x - (int)grid.world_origin.x, j = y - (int)grid.world_origin.y, k = z - (int)grid.world_origin.z;
        if (i < 0 || j < 0 || k < 0 || i >= grid.size_xz || j >= grid.size_y || k >= grid.size_xz) return NAN;
        return grid.density[((int64_t)k * grid.size_y + j) * grid.size_xz + i];
    }
};
Sampled sample_ground(const Ref<VividBiomeData> &p_biome, const Vector2i &p_chunk, int p_step, const VividVoxelEdits *p_edits) {
    constexpr int CS = 32, RES = CS + 1, DEEP = 8;
    PackedFloat32Array heights;
    heights.resize(RES * RES);
    double sum = 0.0;
    for (int z = 0; z < RES; z++) for (int x = 0; x < RES; x++)
        sum += heights[z * RES + x] = p_biome->calculate_height((float)(p_chunk.x * CS + x), (float)(p_chunk.y * CS + z));
    float y0 = 0.0f;
    int tall = 0;
    VividVoxelSampler::compute_grid_bounds(heights, DEEP, p_edits ? p_edits->required_floor_y() : FLT_MAX, p_edits ? p_edits->required_ceiling_y() : -FLT_MAX, p_step, y0, tall);
    Sampled out;
    out.grid = VividVoxelSampler::sample_chunk(p_biome.ptr(), heights, RES, CS, Vector3((float)(p_chunk.x * CS), y0, (float)(p_chunk.y * CS)),
                                               p_step, (float)(sum / (RES * RES)), DEEP, std::max(tall, RES), 2 * p_step);
    if (p_edits) p_edits->apply_to_grid(out.grid.density.ptrw(), out.grid.size_xz, out.grid.size_y, out.grid.world_origin, 1.0f);
    return out;
}

void test_ground_sampler() {
    char buf[200];
    // Bounds by hand: heights 10.2 .. 30.7, 8 m of rock below, 2 planes above; at step 4 from a multiple of 4.
    PackedFloat32Array some;
    some.push_back(10.2f); some.push_back(30.7f); some.push_back(17.0f); some.push_back(12.0f);
    float y0 = 0.0f, dug_y0 = 0.0f, heap_y0 = 0.0f;
    int tall = 0, dug_tall = 0, heap_tall = 0;
    VividVoxelSampler::compute_grid_bounds(some, 8, FLT_MAX, -FLT_MAX, 1, y0, tall);
    VividVoxelSampler::compute_grid_bounds(some, 8, -5.5f, -FLT_MAX, 4, dug_y0, dug_tall);
    VividVoxelSampler::compute_grid_bounds(some, 8, FLT_MAX, 40.5f, 1, heap_y0, heap_tall);
    std::snprintf(buf, sizeof(buf), "%.0f + %d, dug %.0f + %d, heaped %.0f + %d", y0, tall, dug_y0, dug_tall, heap_y0, heap_tall);
    check(y0 == 2.0f && tall == 32 && dug_y0 == -16.0f && dug_tall == 50 && heap_y0 == 2.0f && heap_tall == 42, "ground.grid_bounds", buf);

    // Without caves the field is the depth under the surface, in metres, at every step: at 1 to the
    // last bit, coarser only inside the rock and there within what a straight line leaves out.
    const Ref<VividBiomeData> plain = test_biome(11, false), caves = test_biome(11, true);
    for (const int step : { 1, 2, 4 }) {
        const Sampled s = sample_ground(plain, Vector2i(2, -3), step, nullptr);
        float worst = 0.0f, near_surface = 0.0f;
        int wrong_side = 0;
        for (int z = -96; z <= -64; z++) for (int x = 64; x <= 96; x++) {
            const float h = plain->calculate_height((float)x, (float)z);
            for (int y = (int)s.grid.world_origin.y; !std::isnan(s.at(x, y, z)); y++) {
                const float off = std::abs(s.at(x, y, z) - (h - (float)y));
                worst = std::max(worst, off);
                if (std::abs(h - (float)y) < 2.0f) near_surface = std::max(near_surface, off);
                wrong_side += (s.at(x, y, z) >= 0.0f) != ((float)y <= h);
            }
        }
        std::snprintf(buf, sizeof(buf), "step %d: off by %.4f at most, %.4f at the surface, %d on the wrong side", step, worst, near_surface, wrong_side);
        check(s.grid.is_valid() && wrong_side == 0 && near_surface < 1e-3f && worst < (step == 1 ? 1e-3f : 3.0f), "ground.density_is_depth", buf);
    }
    // Caves never move the surface: SURFACE AUTHORITY.
    {
        const Sampled s = sample_ground(caves, Vector2i(2, -3), 1, nullptr);
        int moved = 0, hollow = 0;
        for (int z = -96; z <= -64; z++) for (int x = 64; x <= 96; x++) {
            const float h = caves->calculate_height((float)x, (float)z);
            for (int y = (int)s.grid.world_origin.y; !std::isnan(s.at(x, y, z)); y++) {
                const float d = s.at(x, y, z), depth = h - (float)y;
                if (depth <= 0.0f) moved += std::abs(d - depth) > 1e-3f;
                else hollow += std::abs(d - depth) > 0.01f;
            }
        }
        std::snprintf(buf, sizeof(buf), "%d samples in the air moved, %d in the rock changed", moved, hollow);
        check(moved == 0 && hollow > 100, "ground.caves_leave_the_surface", buf);
    }
}

// Random cuts and heaps, always the same ones.
struct Rounds {
    uint32_t state;
    float next(float p_from, float p_to) {
        state = state * 1664525u + 1013904223u;
        return p_from + (p_to - p_from) * (float)(state >> 8) / 16777216.0f;
    }
};
// One random edit around p_at, the same for every store it is given to.
void random_edit(Rounds &r, const Vector3 &p_at, float p_far, double p_time, const std::vector<std::pair<VividVoxelEdits *, VividEditBounds>> &p_stores) {
    const Vector3 at = p_at + Vector3(r.next(-p_far, p_far), r.next(-6, 4), r.next(-p_far, p_far));
    const Basis turned(Vector3(r.next(-1, 1), r.next(-1, 1), r.next(-1, 1.01f)).normalized(), r.next(0, 6.28f));
    const Vector3 size(r.next(0.6f, 6), r.next(0.6f, 3), r.next(0.6f, 6));
    const float kind = r.next(0, 6), round = r.next(1, 5);
    std::vector<VividVoxelEdits::Layer> heap;
    if (kind >= 5.0f)
        for (int z = -4; z <= 4; z++) for (int x = -4; x <= 4; x++) {
            const float high = 3.0f - 0.7f * std::sqrt((float)(x * x + z * z));
            if (high > 0.1f) heap.push_back({ (int)std::lround(at.x) + x, (int)std::lround(at.z) + z, p_at.y - 4.0f, p_at.y + high, true, 0 });
        }
    for (const auto &[e, clip] : p_stores) {
        if (kind < 1.5f) e->carve_sphere(at, round, clip, p_time);
        else if (kind < 3.0f) e->carve_box(at, size, turned, clip, p_time);
        else if (kind < 4.0f) e->carve_cone(at - Vector3(0, 2, 0), r.state % 2 ? 0.7f : 1.2f, 9.0f, clip, p_time);
        else if (kind < 5.0f) e->carve_wedge(Vector3(at.x, p_at.y, at.z), Vector3(size.x + 2.0f, 0.5f * size.y, 3.0f + size.z), Basis(), clip, p_time);
        else e->add_layers(heap, p_time, clip);
    }
}

// The three ways to ask what a cut left: runs of a column, the density grid, the height of the far mesh.
void test_cut_models_agree() {
    char buf[200];
    int differ = 0, asked = 0, off = 0, cut = 0, heaped = 0, first = -1, missed = 0, untouched = 0;
    float worst = 0.0f;
    for (int round = 0; round < 60; round++) {
        Rounds r{ 7919u * (uint32_t)(round + 1) };
        const float h = 20.0f + r.next(0.05f, 0.95f);
        const int natural = (int)std::floor(h);
        VividVoxelEdits e;
        for (int k = 0; k < 1 + round % 7; k++) random_edit(r, Vector3(0, h, 0), 7.0f, 1.0 + k, { { &e, VividEditBounds() } });
        if (round % 3 == 1) { // a piece has left the ground: whole columns are gone, some of them outside every brush
            std::vector<VividVoxelEdits::Run> left;
            const int x0 = (int)std::floor(r.next(-12.0f, 9.0f)), z0 = (int)std::floor(r.next(-12.0f, 9.0f)), deep = natural - (int)r.next(1.0f, 6.0f);
            for (int z = z0; z < z0 + 4; z++) for (int x = x0; x < x0 + 4; x++) left.push_back({ x, z, deep, natural + 9 });
            e.remove_runs(left, 20.0);
        }
        if (round % 3 == 2) e.bake_primitives(1); // old brushes live on as samples
        constexpr int SIDE = 25, TALL = 40;
        Grid g = plane_grid(SIDE, TALL, h);
        e.apply_to_grid(g.d.data(), SIDE, TALL, Vector3(-12, 0, -12), 1.0f);
        std::vector<std::pair<int, int>> runs;
        const std::vector<uint8_t> touched = e.touched_columns(-12, -12, SIDE);
        for (int z = 0; z < SIDE; z++) for (int x = 0; x < SIDE; x++) {
            runs = { { INT_MIN, natural } };
            e.cut_column(x - 12, z - 12, runs);
            int top = INT_MIN;
            for (const auto &q : runs) top = std::max(top, q.second);
            for (int y = 0; y < TALL; y++) {
                bool solid = false;
                for (const auto &q : runs) solid = solid || (y >= q.first && y <= q.second);
                const bool wrong = solid != (g.at(x, y, z) >= 0.0f);
                if (wrong && first < 0) first = round;
                differ += wrong;
                asked++;
            }
            // The surface lies between the last solid sample and the next one.
            const float height = e.carve_height((float)(x - 12), (float)(z - 12), h);
            const bool same = height == h && runs.size() == 1 && top == natural;
            untouched += !touched[(size_t)(z * SIDE + x)];
            missed += !touched[(size_t)(z * SIDE + x)] && !same;
            const float miss = std::max((float)top - height, height - (float)(top + 1));
            worst = std::max(worst, miss);
            off += miss > 0.011f;
            cut += top < natural; heaped += top > natural;
        }
    }
    std::snprintf(buf, sizeof(buf), "%d of %d samples differ, first in round %d", differ, asked, first);
    check(differ == 0, "ground.column_is_the_grid", buf);
    std::snprintf(buf, sizeof(buf), "%d of %d columns off, by %.3f m at most; %d cut, %d heaped up", off, 60 * 25 * 25, worst, cut, heaped);
    check(off == 0 && cut > 2000 && heaped > 200, "ground.height_is_the_grid", buf);
    std::snprintf(buf, sizeof(buf), "%d of %d untouched columns are changed", missed, untouched);
    check(missed == 0 && untouched > 10000, "ground.touched_columns", buf);
}

// Pairs of neighbours whose lowest ground differs most: their grids begin at other depths.
std::vector<std::pair<Vector2i, Vector2i>> uneven_pairs(const Ref<VividBiomeData> &p_biome, size_t p_count) {
    std::map<std::pair<int, int>, float> low;
    for (int z = -9; z <= 9; z++) for (int x = -9; x <= 9; x++) {
        float &l = low[{ x, z }] = 1e9f;
        for (int k = 0; k < 25; k++) l = std::min(l, p_biome->calculate_height((float)(x * 32 + k % 5 * 8), (float)(z * 32 + k / 5 * 8)));
    }
    std::vector<std::pair<float, std::pair<Vector2i, Vector2i>>> all;
    for (int z = -9; z < 9; z++) for (int x = -9; x < 9; x++) for (int k = 0; k < 2; k++) {
        const Vector2i a(x, z), b(x + (k ? 0 : 1), z + (k ? 1 : 0));
        all.push_back({ -std::abs(low[{ a.x, a.y }] - low[{ b.x, b.y }]), { a, b } });
    }
    std::sort(all.begin(), all.end(), [](const auto &p, const auto &q) { return p.first < q.first; });
    std::vector<std::pair<Vector2i, Vector2i>> out;
    for (size_t i = 0; i < all.size() && out.size() < p_count; i += 5) out.push_back(all[i].second);
    return out;
}

// Two chunks side by side, each with heights, bounds and brushes of its own, meet in one surface.
void test_ground_seams() {
    char buf[240];
    const Ref<VividBiomeData> biome = test_biome(11, true);
    const auto pairs = uneven_pairs(biome, 10);
    for (const int step : { 1, 2, 4 }) {
        int samples = 0, differ = 0, between = 0, shared = 0, torn = 0, other_floor = 0, first = -1;
        float worst = 0.0f, apart = 0.0f;
        for (int round = 0; round < (int)pairs.size(); round++) {
            Rounds r{ 104729u * (uint32_t)(round + 1) };
            const auto [a, b] = pairs[(size_t)round];
            const bool along_x = b.x != a.x;
            const float bx = (float)(b.x * 32) + (along_x ? 0.0f : 16.0f), bz = (float)(b.y * 32) + (along_x ? 16.0f : 0.0f);
            VividVoxelEdits ea, eb;
            for (int k = 0; round > 0 && k < 6; k++)
                random_edit(r, Vector3(bx, biome->calculate_height(bx, bz), bz), 9.0f, 1.0 + k,
                            { { &ea, VividSparseVoxelChunk::sampled_region(a, 32) }, { &eb, VividSparseVoxelChunk::sampled_region(b, 32) } });
            const float deep = std::min(ea.required_floor_y(), eb.required_floor_y());
            if (deep < 1e8f) { ea.require_floor_y(deep); eb.require_floor_y(deep); } // as _apply_brush does
            const Sampled sa = sample_ground(biome, a, step, &ea), sb = sample_ground(biome, b, step, &eb);
            other_floor += sa.grid.world_origin.y != sb.grid.world_origin.y;
            const int y0 = (int)std::max(sa.grid.world_origin.y, sb.grid.world_origin.y);
            const Vector3 o = sb.grid.world_origin;
            for (int k = 0; k < sb.grid.size_xz; k++) for (int i = 0; i < sb.grid.size_xz; i++)
                for (int y = y0;; y++) {
                    const int x = (int)o.x + i, z = (int)o.z + k;
                    const float da = sa.at(x, y, z), db = sb.at(x, y, z);
                    if (std::isnan(da) || std::isnan(db)) break;
                    samples++;
                    const float d = std::abs(da - db);
                    if (d <= 1e-4f) continue;
                    // Between the corners of its cells a coarse chunk only interpolates under the band of the surface, and
                    // where that band ends depends on its own relief. A mesh stands on the corners: those are the same.
                    if (((x | y | z) & (step - 1)) != 0) { between++; continue; }
                    differ++;
                    if (first < 0) first = round;
                    worst = std::max(worst, d);
                }
            const auto mesh = [step](const Sampled &s) {
                return VividSurfaceNetsMesher::generate_mesh(s.grid.density.ptr(), s.grid.size_xz, s.grid.size_xz - 1, step, s.grid.world_origin.y, s.grid.size_y, 0.6f, 2 * step, 2 * step);
            };
            const VividSurfaceNetsMesher::MeshData ma = mesh(sa), mb = mesh(sb);
            // What b has outside its own ground is the last row of a.
            for (int64_t i = 0; i < mb.vertices.size(); i++) {
                const Vector3 v = mb.vertices[i];
                const float over = along_x ? v.x : v.z, side = along_x ? v.z : v.x;
                if (over >= 0.0f || side < 1.0f || side > 31.0f) continue;
                const Vector3 there = v + (along_x ? Vector3(32, 0, 0) : Vector3(0, 0, 32));
                float nearest = 1e9f;
                for (int64_t k = 0; k < ma.vertices.size(); k++) nearest = std::min(nearest, (ma.vertices[k] - there).length_squared());
                shared++;
                torn += nearest > 1e-6f;
                apart = std::max(apart, std::sqrt(nearest));
            }
        }
        std::snprintf(buf, sizeof(buf), "step %d: %d of %d samples differ, by %.4f at most, first in round %d, %d between the corners; %d of %d pairs start at other depths", step, differ, samples, worst, first, between, other_floor, (int)pairs.size());
        check(samples > 10000 && differ == 0 && (step > 1 || between == 0) && other_floor > 1, "ground.neighbours_sample_alike", buf);
        std::snprintf(buf, sizeof(buf), "step %d: %d of %d vertices on the seam have no partner, %.4f m at most", step, torn, shared, apart);
        check(shared > 160 / step && torn == 0, "ground.seam_is_closed", buf);
    }
}

// The same land at steps 1, 2 and 4. On a slope that is a plane a coarse mesh lies in the same plane; on
// real land it may cut corners, but no further than the land bends within a step.
void test_ground_steps() {
    char buf[200];
    const Ref<VividBiomeData> plain = test_biome(11, false);
    for (const int step : { 1, 2, 4 }) {
        const int halo = 2 * step, side = 33 + 2 * halo;
        PackedFloat32Array slope;
        slope.resize(side * side);
        const auto plane = [](float x, float z) { return 21.3f + 0.31f * x - 0.17f * z; };
        for (int z = 0; z < side; z++) for (int x = 0; x < side; x++) slope[z * side + x] = plane((float)(x - halo), (float)(z - halo));
        float y0 = 0.0f;
        int tall = 0;
        VividVoxelSampler::compute_grid_bounds(slope, 8, FLT_MAX, -FLT_MAX, step, y0, tall);
        tall = std::max(tall, side);
        const PackedFloat32Array d = VividVoxelSampler::build_density_grid(plain.ptr(), slope, side, side - 1, Vector3((float)-halo, y0, (float)-halo), step, plane(16, 16), 8, tall);
        const VividSurfaceNetsMesher::MeshData m = VividSurfaceNetsMesher::generate_mesh(d.ptr(), side, side - 1, step, y0, tall, 0.6f, halo, halo);
        float off = 0.0f;
        for (int64_t i = 0; i < m.vertices.size(); i++) off = std::max(off, std::abs(m.vertices[i].y - plane(m.vertices[i].x, m.vertices[i].z)));
        const int cells = 32 / step;
        std::snprintf(buf, sizeof(buf), "step %d: %d vertices, %.4f m off the slope", step, (int)m.vertices.size(), off);
        // The mesher keeps a vertex 0.02 of a cell away from its walls, and goes 0.6 of the way there.
        check(m.vertices.size() >= cells * cells && off < 0.02f * 0.6f * (1.0f + 0.31f + 0.17f) * (float)step + 1e-3f, "ground.a_slope_is_a_slope", buf);

        const Vector2i c(2, -3);
        const Sampled s = sample_ground(plain, c, step, nullptr);
        const VividSurfaceNetsMesher::MeshData land = VividSurfaceNetsMesher::generate_mesh(s.grid.density.ptr(), s.grid.size_xz, s.grid.size_xz - 1, step, s.grid.world_origin.y, s.grid.size_y, 0.6f, halo, halo);
        float worst = 0.0f, bends = 0.0f;
        const auto height = [&](float x, float z) { return plain->calculate_height(64.0f + x, -96.0f + z); };
        for (int z = 0; z <= 32; z += step) for (int x = 0; x <= 32; x += step) {
            const float w = (float)step;
            bends = std::max(bends, std::abs(height(x - w, z) + height(x + w, z) - 2.0f * height(x, z)));
            bends = std::max(bends, std::abs(height(x, z - w) + height(x, z + w) - 2.0f * height(x, z)));
        }
        for (int64_t i = 0; i < land.vertices.size(); i++) worst = std::max(worst, std::abs(land.vertices[i].y - height(land.vertices[i].x, land.vertices[i].z)));
        std::snprintf(buf, sizeof(buf), "step %d: %.3f m off the land, it bends by %.3f m", step, worst, bends);
        check(land.vertices.size() > 0 && worst < bends + 0.05f, "ground.steps_show_one_land", buf);
    }
}

void test_marching_cubes_plane() {
    const int chunk = 16, res = chunk + 1, sy = 17;
    const float h = 5.3f;
    Grid g = plane_grid(res, sy, h);
    VividMarchingCubesMesher::MeshData m =
        VividMarchingCubesMesher::generate_mesh(g.d.data(), res, chunk, 1, Vector3(), 1, sy);
    check(m.vertices.size() > 0, "mc.plane_not_empty");
    check(mesh_indices_valid(m), "mc.plane_indices_valid");
    float max_dy = 0.0f;
    for (int i = 0; i < m.vertices.size(); i++) max_dy = std::max(max_dy, std::abs(m.vertices[i].y - h));
    char buf[96];
    std::snprintf(buf, sizeof(buf), "max |y-h| = %.4f", max_dy);
    check(max_dy < 0.02f, "mc.plane_vertices_on_surface", buf);

    Grid empty(res, sy, -1.0f);
    VividMarchingCubesMesher::MeshData none =
        VividMarchingCubesMesher::generate_mesh(empty.d.data(), res, chunk, 1, Vector3(), 1, sy);
    check(none.indices.size() == 0, "mc.all_air_empty");
}

// ---------------------------------------------------------------- SPELL-OPTICS

void test_beam_optics() {
    const Vector3 fwd(0, 0, -1), back(0, 0, 1), up(0, 1, 0);
    const float a = Math::deg_to_rad(30.0f);
    Vector3 out[vivid_optics::MAX_OUT];

    check(vivid_optics::refract(VividElementData::OPTIC_BLOCK, fwd, back, up, 0, a, out) == 0, "optics.block_stops");

    const Vector3 in = Vector3(1, 0, -1).normalized();
    int n = vivid_optics::refract(VividElementData::OPTIC_REFLECT, in, back, up, 0, a, out);
    check(n == 1 && out[0].is_equal_approx(Vector3(1, 0, 1).normalized()), "optics.reflect_mirrors");

    n = vivid_optics::refract(VividElementData::OPTIC_SPLIT, fwd, back, up, 0, a, out);
    check(n == 3 && out[0].is_equal_approx(fwd) && std::abs(out[1].angle_to(fwd) - a) < 1e-3f &&
              std::abs(out[2].angle_to(fwd) - a) < 1e-3f && out[1].x * out[2].x < 0.0f,
          "optics.split_symmetric");

    vivid_optics::refract(VividElementData::OPTIC_BEND, fwd, back, up, 0, a, out);
    check(out[0].is_equal_approx(fwd), "optics.bend_centre_straight");
    vivid_optics::refract(VividElementData::OPTIC_BEND, fwd, back, up, 5.0f, a, out);
    check(out[0].x > 0.0f && std::abs(out[0].angle_to(fwd) - a) < 1e-3f, "optics.bend_right_edge_goes_right_clamped");

    n = vivid_optics::refract(VividElementData::OPTIC_IGNITE, fwd, back, up, 0, a, out);
    check(n == 1 && out[0].is_equal_approx(fwd), "optics.ignite_passes");

    check(vivid_optics::fan(fwd, up, 0, 1, a).is_equal_approx(fwd), "optics.fan_single_is_aim");
    const Vector3 l = vivid_optics::fan(fwd, up, 0, 3, a), r = vivid_optics::fan(fwd, up, 2, 3, a);
    check(vivid_optics::fan(fwd, up, 1, 3, a).is_equal_approx(fwd) && l.x < 0.0f && r.x > 0.0f &&
              std::abs(l.angle_to(fwd) - a) < 1e-3f && std::abs(r.angle_to(fwd) - a) < 1e-3f,
          "optics.fan_centred");
}

void test_filter_scheme() {
    TypedArray<VividSpellFilter> parts;
    Ref<VividSpellFilter> s = VividSpellFilter::combine(parts);
    check(s->get_beam_count() == 1 && s->get_damage_scale() == 1.0f && s->describe().is_empty(), "scheme.empty_is_plain");

    Ref<VividSpellFilter> a, b;
    a.instantiate();
    a->set_beam_count(3);
    a->set_beam_spread(9.0f);
    a->set_damage_scale(0.5f);
    b.instantiate();
    b->set_damage_scale(1.8f);
    b->set_burn_radius(2.5f);
    b->set_overload_scale(1.6f);
    parts.push_back(a);
    parts.push_back(Ref<VividSpellFilter>()); // an empty slot is skipped
    parts.push_back(b);
    s = VividSpellFilter::combine(parts);
    check(s->get_beam_count() == 3 && s->get_beam_spread() == 9.0f && std::abs(s->get_damage_scale() - 0.9f) < 1e-5f &&
              s->get_burn_radius() == 2.5f && s->get_overload_scale() == 1.6f && a->get_damage_scale() == 0.5f,
          "scheme.parts_combine");
}

// ENEMY-PATH on lands with known answers. The land is a height function plus one wall x = 4.5 that
// stands from z = p_wall_from upwards.
void test_enemy_path() {
    using namespace vivid_enemy_path;
    const Vector3 up(0, 1, 0);
    const auto build = [&up](PathField &f, float (*p_height)(float, float), float p_wall_from) {
        World w;
        w.floor = [p_height](const Vector3 &a, float depth, Vector3 &g) {
            const float h = p_height(a.x, a.z);
            g = Vector3(a.x, h, a.z);
            return a.y >= h && a.y - h <= depth;
        };
        w.open = [p_wall_from](const Vector3 &a, const Vector3 &b) {
            if ((a.x - 4.4f) * (b.x - 4.4f) > 0.0f) return true;
            const float z = Math::lerp(a.z, b.z, (4.4f - a.x) / (b.x - a.x));
            return z < p_wall_from;
        };
        f.begin(Vector3(0, p_height(0, 0), 0), up);
        int steps = 0;
        while (!f.step(w, 90) && steps < 1000) steps++;
        return steps;
    };
    const auto walk = [](const PathField &f, Vector3 p, float (*p_height)(float, float), float &r_length) {
        r_length = 0.0f;
        Vector3 way;
        for (int i = 0; i < 400 && f.direction_at(p, way); i++) {
            p += way * 0.25f;
            p.y = p_height(p.x, p.z);
            r_length += 0.25f;
        }
        return Vector2(p.x, p.z).length() < 2.0f;
    };
    constexpr float NO_WALL = 1e9f;
    char buf[96];
    float length = 0.0f;

    const auto flat = [](float, float) { return 0.0f; };
    PathField f;
    Vector3 way;
    check(!f.direction_at(Vector3(5, 0, 0), way), "enemy.path_empty_gives_nothing");
    const int steps = build(f, flat, NO_WALL);
    std::snprintf(buf, sizeof(buf), "%d steps of 90 rays", steps);
    check(steps > 10 && steps < 60, "enemy.path_is_spread_over_ticks", buf);
    check(f.direction_at(Vector3(12, 0, 0), way) && way.x < -0.99f, "enemy.path_flat_is_straight");
    check(walk(f, Vector3(12, 0, 9), flat, length) && length < 17.0f, "enemy.path_flat_arrives");
    check(!f.direction_at(Vector3(PathField::RADIUS + 3, 0, 0), way), "enemy.path_outside_says_so");

    // Wall from z = -6 up to the edge of the field: the way from (12, 0, 6) leads around its end.
    build(f, flat, -6.0f);
    const bool arrived = walk(f, Vector3(12, 0, 6), flat, length);
    std::snprintf(buf, sizeof(buf), "%.1f m", length);
    check(arrived && length > 20.0f && length < 30.0f, "enemy.path_goes_around_a_wall", buf);

    // A 45 degree ramp is a way, a 2.2 m ledge of the same height is not.
    const auto ramp = [](float x, float) { return CLAMP(x - 6.0f, 0.0f, 9.0f); };
    build(f, ramp, NO_WALL);
    check(walk(f, Vector3(18, 9, 0), ramp, length), "enemy.path_climbs_a_ramp");
    const auto ledge = [](float x, float) { return x > 6.7f ? 2.2f : 0.0f; };
    build(f, ledge, NO_WALL);
    check(!f.direction_at(Vector3(12, 2.2f, 0), way), "enemy.path_does_not_climb_a_ledge");

    // steer: straight when open, sideways when the front is shut, nowhere when all is.
    const Vector3 fwd(0, 0, -1);
    const auto front = [&fwd](const Vector3 &d) { return d.dot(fwd) > 0.7f; };
    check(steer(fwd, Vector3(), Vector3(), up, [](const Vector3 &) { return false; }).is_equal_approx(fwd), "enemy.steer_open");
    const Vector3 side = steer(fwd, Vector3(), Vector3(1, 0, 0), up, front);
    check(side.dot(fwd) > 0.4f && side.x > 0.5f, "enemy.steer_goes_around_and_keeps_its_side");
    check(steer(fwd, Vector3(), Vector3(), up, [](const Vector3 &) { return true; }) == Vector3(), "enemy.steer_shut_in");
    check(steer(fwd, Vector3(1.5f, 0, 0), Vector3(), up, [](const Vector3 &) { return false; }).x > 0.4f, "enemy.steer_leaves_room");
}

void test_landform_shares() {
    // REGION-SHARE: a configured share is the share of the world, for any seed.
    using namespace vivid_landform;
    for (int seed : { 3716, 77 }) {
        Params p;
        p.seed = seed;
        for (int k = 1; k < KIND_COUNT; k++) p.share[k] = 0.04f + 0.01f * (float)k;
        prepare_relief(p);
        prepare_regions(p);
        constexpr int N = 200;
        double region[KIND_COUNT] = {}, relief[3] = {};
        bool sums = true;
        for (int j = 0; j < N; j++) {
            for (int i = 0; i < N; i++) {
                const float x = ((float)i - N * 0.5f) * 97.0f, z = ((float)j - N * 0.5f) * 97.0f;
                const Regions g = regions_at(p, x, z);
                float sum = 0.0f;
                for (int k = 0; k < KIND_COUNT; k++) { region[k] += g.w[k]; sum += g.w[k]; }
                sums = sums && std::abs(sum - 1.0f) < 1e-3f;
                relief[relief_at(p, x, z).biome] += 1.0;
            }
        }
        double worst = 0.0;
        for (int k = 1; k < KIND_COUNT; k++) worst = std::max(worst, std::abs(region[k] / (N * N) - p.share[k]));
        const double want[3] = { 0.66, 0.24, 0.10 };
        double worst_relief = 0.0;
        for (int k = 0; k < 3; k++) worst_relief = std::max(worst_relief, std::abs(relief[k] / (N * N) - want[k]));
        char buf[96];
        std::snprintf(buf, sizeof(buf), "seed %d region err %.4f relief err %.4f", seed, worst, worst_relief);
        check(worst < 0.015 && worst_relief < 0.03, "landform.shares_match_config", buf);
        check(sums, "landform.weights_sum_to_one");
        // The gate area is calm ground: scene POIs and the spawn stand there at fixed heights.
        float lo = 1e9f, hi = -1e9f;
        for (int a = -50; a <= 50; a += 5) {
            for (float h : { height_at(p, (float)a, 0.0f, 0.0f), height_at(p, 0.0f, (float)a, 0.0f) }) {
                lo = std::min(lo, h);
                hi = std::max(hi, h);
            }
        }
        check(lo > 1.0f && hi < 4.0f, "landform.arrival_is_flat");
    }
}

void test_landform_walls() {
    // WALL-RAMP: a cliff must span several one-metre samples or it meshes with ribs. The old
    // profile rose up to ~7 m between neighbours.
    using namespace vivid_landform;
    Params p;
    p.seed = 3715;
    p.mountains = 0.0f;
    p.share[PLATEAU] = 0.34f;
    p.share[CANYON] = 0.33f;
    p.share[GLACIER] = 0.33f;
    prepare_relief(p);
    prepare_regions(p);
    float worst = 0.0f;
    for (int line = 0; line < 60; line++) {
        const float z = 200.0f + (float)line * 41.0f;
        float before = height_at(p, 200.0f, z, 0.0f);
        for (int x = 201; x < 1700; x++) {
            const float h = height_at(p, (float)x, z, 0.0f);
            worst = std::max(worst, std::abs(h - before));
            before = h;
        }
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "steepest %.2f m per metre", worst);
    check(worst < 5.0f, "landform.walls_span_samples", buf);
}

void test_weather_schedule() {
    int count[VividWeather::KIND_COUNT] = {};
    const int slots = 2000;
    for (int i = 1; i <= slots; i++) count[VividWeather::kind_at(3715, i * 180.0 + 5.0, 180.0f, 0.25f, 0.2f)]++;
    check(std::abs(count[VividWeather::RAIN] - 500) < 15 && std::abs(count[VividWeather::SNOW] - 400) < 15, "weather.shares");
    check(VividWeather::kind_at(3715, 10.0, 180.0f, 1.0f, 0.0f) == VividWeather::CLEAR, "weather.starts_clear");
}

// The beast of COMBAT.md 8 and the numbers of its tables; the table is rounded to 1 J.
constexpr float BEAST_MASS = 35.0f, EARTH = 9.8f, HIDE = 800.0f, STONE = 2500.0f;
const vivid_strike::Stance BEAST = { 0.55f, 0.30f, 0.5f };

void test_combat_strike() {
    using namespace vivid_strike;
    char buf[96];
    const auto near = [](float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; };

    // The worked example of COMBAT 7: a power straight.
    const Contact c = collide(5.0f, 9.5f, 0.014f, BEAST_MASS);
    std::snprintf(buf, sizeof(buf), "J %.2f E %.1f F %.0f", c.impulse, c.energy, c.force);
    check(near(c.impulse, 49.9f, 0.1f) && near(c.energy, 189.5f, 0.2f) && near(c.force, 3562.5f, 2.0f), "combat.example_of_the_design", buf);
    // Momentum and energy balance of the collision itself, with nothing taken from the formulas above.
    const float limb_after = 9.5f - c.impulse / 5.0f;
    check(near(c.speed - limb_after, BOUNCE * 9.5f, 1e-3f), "combat.they_part_with_the_restitution");
    const float before = 0.5f * 5.0f * 9.5f * 9.5f;
    const float after = 0.5f * 5.0f * limb_after * limb_after + 0.5f * BEAST_MASS * c.speed * c.speed;
    check(near(before - after, c.energy, 0.01f), "combat.cracks_take_only_the_lost_energy");

    // The target jumping at the fist at 3 m/s: force grows with the speed, energy with its square.
    const Contact met = collide(5.0f, closing_speed(9.5f, 0.0f, -3.0f), 0.014f, BEAST_MASS);
    check(near(met.force / c.force, 12.5f / 9.5f, 1e-3f) && near(met.energy / c.energy, 1.7313f, 1e-3f), "combat.meeting_blow_is_heavier");
    check(near(crack(met, HIDE), 272.1f, 0.5f), "combat.meeting_blow_cracks_more");
    const Contact away = collide(5.0f, closing_speed(9.5f, 0.0f, 10.0f), 0.014f, BEAST_MASS);
    check(away.impulse == 0.0f && crack(away, HIDE) == 0.0f && crack(away, 0.0f) == 0.0f, "combat.no_blow_if_the_target_outruns_it");
}

void test_combat_balance() {
    using namespace vivid_strike;
    const auto near = [](float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; };
    // A shove: 400 N for 0.3 s less what the feet hold.
    const float ready = shove(400.0f, 0.3f, 1.0f, BEAST_MASS, EARTH), stance = shove(400.0f, 0.3f, 0.5f, BEAST_MASS, EARTH),
                caught = shove(400.0f, 0.3f, 0.1f, BEAST_MASS, EARTH);
    check(near(ready, 37.7f, 0.1f) && near(stance, 78.8f, 0.1f) && near(caught, 111.8f, 0.1f), "combat.shove_against_the_brace");
    check(balance(ready / BEAST_MASS, BEAST, EARTH) == STANDS && balance(stance / BEAST_MASS, BEAST, EARTH) == STEPS,
          "combat.shove_moves_only_the_unready");
    check(shove(400.0f, 0.3f, 1.0f, 70.0f, EARTH) == 0.0f, "combat.ready_man_does_not_budge");

    // Capture point against the pendulum it stands for: x'' = x g/h, foot at d from the centre.
    const float d = capture_distance(2.0f, 1.0f, EARTH);
    // It is the edge itself: a foot 2% nearer is passed over, one 2% farther sends the body back.
    const auto ends_past_the_foot = [d](double share) {
        double x = -d * share, v = 2.0;
        for (int i = 0; i < 30000; i++) { v += x * EARTH * 1e-4; x += v * 1e-4; }
        return x > 0.0;
    };
    check(near(d, 0.639f, 0.001f) && ends_past_the_foot(0.98) && !ends_past_the_foot(1.02), "combat.capture_point_stops_the_body");

    // Edges, in m/s: beast 1.27 / 3.38, man 0.38 / 2.57, man on one leg 0.25 / 0.88.
    const struct { Stance stance; float steps, falls; } EDGES[] = {
        { BEAST, 1.266f, 3.377f }, { { 1.0f, 0.12f, 0.7f }, 0.376f, 2.567f }, { { 1.0f, 0.08f, 0.2f }, 0.250f, 0.877f } };
    bool ok = true;
    for (const auto &e : EDGES)
        ok = ok && balance(e.steps - 0.01f, e.stance, EARTH) == STANDS && balance(e.steps + 0.01f, e.stance, EARTH) == STEPS &&
             balance(e.falls - 0.01f, e.stance, EARTH) == STEPS && balance(e.falls + 0.01f, e.stance, EARTH) == FALLS;
    check(ok, "combat.balance_edges");
    check(balance(0.0f, BEAST, 0.0f) == STANDS && balance(0.5f, BEAST, 0.0f) == FALLS, "combat.balance_without_weight");
}

// The moves in the game against the table of COMBAT.md 4: change a number there and here together.
void test_combat_moves() {
    using namespace vivid_strike;
    const struct { const char *file; int hide, stone; Balance beast; } TABLE[] = {
        { "01_jab", 18, 0, STANDS }, { "02_power_straight", 147, 57, STEPS }, { "03_lunge", 74, 0, STANDS },
        { "04_uppercut", 85, 0, STANDS }, { "05_hook", 52, 0, STANDS }, { "06_elbow", 162, 60, STEPS },
        { "07_push_kick", 0, 0, STANDS }, { "08_axe_kick", 181, 28, STEPS }, { "09_knee", 62, 0, STEPS },
        { "10_sweep", 59, 0, STANDS }, // by its push alone; what it really does is take the support away
        { "11_roundhouse", 202, 104, STEPS }, { "12_spinning_kick", 245, 122, STEPS },
        { "19_backfist", 93, 4, STANDS }, { "20_back_kick", 172, 0, STEPS } };
    const String folder = "res://resources/moves/";
    char buf[128];
    for (const auto &row : TABLE) {
        const Ref<VividMove> move = ResourceLoader::get_singleton()->load(folder + String(row.file) + ".tres");
        if (move.is_null()) {
            check(false, "combat.move_is_missing", row.file);
            continue;
        }
        const Contact c = collide(move->get_mass(), move->get_speed(), move->get_contact_time(), BEAST_MASS);
        const float hide = crack(c, HIDE), stone = crack(c, STONE);
        std::snprintf(buf, sizeof(buf), "%s: hide %.1f stone %.1f", row.file, hide, stone);
        check(std::abs(hide - row.hide) < 0.6f && std::abs(stone - row.stone) < 0.6f && balance(c.speed, BEAST, EARTH) == row.beast,
              "combat.move_matches_the_table", buf);
    }
    // No two moves may answer to the same input from the same position.
    const PackedStringArray files = DirAccess::get_files_at(folder);
    std::vector<Ref<VividMove>> moves;
    bool distinct = true;
    for (int64_t i = 0; i < files.size(); i++) {
        const Ref<VividMove> m = ResourceLoader::get_singleton()->load(folder + files[i]);
        if (m.is_null()) continue;
        for (const Ref<VividMove> &o : moves)
            distinct = distinct && !(m->get_action() == o->get_action() && m->get_chord() == o->get_chord() && m->get_direction() == o->get_direction() &&
                                     m->get_hold() == o->get_hold() && m->get_from() == o->get_from());
        moves.push_back(m);
    }
    check(distinct && moves.size() == 15, "combat.every_move_has_its_own_input");
}

// The body that is pushed, walks and bends: pure formulas with answers known beforehand.
// COMBAT 2-4 as a table: button, direction, held or not, position of the body -> the move.
void test_combat_choice() {
    using M = VividMove;
    std::vector<Ref<VividMove>> moves;
    const String folder = "res://resources/moves/";
    const PackedStringArray files = DirAccess::get_files_at(folder);
    for (int64_t i = 0; i < files.size(); i++)
        if (const Ref<VividMove> m = ResourceLoader::get_singleton()->load(folder + files[i]); m.is_valid()) moves.push_back(m);
    const auto asks = [&](const char *p_action, int p_direction, bool p_hold, int p_position) {
        VividMelee::Press press;
        press.action = p_action;
        press.direction = p_direction;
        press.hold = p_hold;
        press.position = p_position;
        const Ref<VividMove> m = VividMelee::choose(moves, press);
        return m.is_valid() ? String(m->get_display_name()) : String("-");
    };
    const struct { const char *action; int direction; bool hold; int position; const char *move; } ROWS[] = {
        // section 4: what is pressed
        { "attack", M::ANY_WAY, false, 0, "Jab" }, { "attack", M::ANY_WAY, true, 0, "Power straight" }, { "attack", M::FORWARD, false, 0, "Lunge" },
        { "attack", M::BACK, false, 0, "Uppercut" }, { "attack", M::SIDE, false, 0, "Hook" }, { "attack", M::SIDE, true, 0, "Elbow" },
        { "kick", M::ANY_WAY, false, 0, "Push kick" }, { "kick", M::ANY_WAY, true, 0, "Axe kick" }, { "kick", M::FORWARD, false, 0, "Knee" },
        { "kick", M::BACK, false, 0, "Sweep" }, { "kick", M::SIDE, false, 0, "Roundhouse" }, { "kick", M::SIDE, true, 0, "Spinning kick" },
        { "shove", M::ANY_WAY, false, 0, "Shove" }, { "shove", M::FORWARD, false, 0, "Shove" },
        // forward and low have no heavy one: the light one goes on
        { "attack", M::FORWARD, true, 0, "-" }, { "kick", M::BACK, true, 0, "-" }, { "shove", M::ANY_WAY, true, 0, "-" },
        // section 3: the button alone, by the position
        { "attack", M::ANY_WAY, false, M::GUARD, "Jab" }, { "kick", M::ANY_WAY, false, M::GUARD, "Knee" },
        { "attack", M::ANY_WAY, false, M::TWIST, "Jab" }, { "kick", M::ANY_WAY, false, M::TWIST, "Roundhouse" },
        { "attack", M::ANY_WAY, false, M::TWIST | M::LEFT_WOUND, "Hook" }, { "kick", M::ANY_WAY, false, M::TWIST | M::LEFT_WOUND, "Roundhouse" },
        { "attack", M::ANY_WAY, false, M::SPRING, "Lunge" }, { "kick", M::ANY_WAY, false, M::SPRING, "Roundhouse" },
        { "attack", M::ANY_WAY, false, M::CROUCH, "Uppercut" }, { "kick", M::ANY_WAY, false, M::CROUCH, "Sweep" },
        { "attack", M::ANY_WAY, false, M::RUSH, "Jab" }, { "kick", M::ANY_WAY, false, M::RUSH, "Knee" },
        { "attack", M::ANY_WAY, false, M::TURNED, "Backfist" }, { "kick", M::ANY_WAY, false, M::TURNED, "Back kick" },
        // a direction and a held button do not ask the position
        { "attack", M::SIDE, false, M::CROUCH, "Hook" }, { "kick", M::FORWARD, false, M::TURNED, "Knee" },
        { "attack", M::ANY_WAY, true, M::CROUCH, "Power straight" }, { "kick", M::ANY_WAY, true, M::TURNED, "Axe kick" },
    };
    for (const auto &row : ROWS) {
        const String got = asks(row.action, row.direction, row.hold, row.position);
        const String what = String(row.move) + " asked, " + got + " given, position " + String::num_int64(row.position);
        check(got == row.move, "combat.press_gives_its_move", what.utf8().get_data());
    }
    // Several positions at once: what each move of section 4 names first decides.
    check(VividMelee::leading(M::SPRING | M::TWIST | M::TURNED | M::LEFT_WOUND) == M::TURNED && VividMelee::leading(M::CROUCH | M::TWIST) == M::CROUCH &&
              VividMelee::leading(M::RUSH | M::TWIST) == M::TWIST && VividMelee::leading(M::CLOSE | M::RUSH) == M::RUSH && VividMelee::leading(M::CLOSE) == 0,
          "combat.one_position_decides");
    // A chord is a key held with the press; without it the move is not there.
    Ref<VividMove> own;
    own.instantiate();
    own->set_display_name("Own");
    own->set_chord("block");
    moves.push_back(own);
    VividMelee::Press press;
    press.action = "attack";
    const bool without = VividMelee::choose(moves, press) != own;
    press.with.push_back("block");
    check(without && VividMelee::choose(moves, press) == own, "combat.chord_has_its_own_move");
}

void test_combat_guard() {
    using namespace vivid_strike;
    const auto near = [](float a, float b, float e) { return std::abs(a - b) < e; };
    // The inugami jumps 6 m in 0.28 s: 35 kg at 21.43 m/s, 750 N*s.
    const float leap = 6.0f / 0.28f, aside = turned_aside(35.0f, leap);
    check(near(aside, 89.78f, 0.05f) && balance(aside / BEAST_MASS, { BEAST.centre_height, 0.2f, BEAST.step }, EARTH) == STEPS, "combat.parried_beast_steps_aside");
    // 500 N*s in 0.25 s against feet that hold 549 N: 363 N*s are left. More than one step can catch; that she may fall is stage 4.
    const float back = caught(35.0f, leap, 70.0f, EARTH);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f m/s, %.2f m", back, capture_distance(back, 1.0f, EARTH));
    check(near(back, 5.18f, 0.01f), "combat.caught_blow_sets_her_back", buf);
    check(caught(2.0f, 7.0f, 70.0f, EARTH) == 0.0f && caught(35.0f, 0.0f, 70.0f, EARTH) == 0.0f, "combat.a_light_blow_does_not_move_a_guard");
}

void test_combat_body() {
    using namespace vivid_strike;
    char buf[128];
    const auto near = [](float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; };
    check(near(support_along(0.3f, 0.2f, 1.0f), 0.3f, 1e-4f) && near(support_along(0.3f, 0.2f, 0.0f), 0.2f, 1e-4f) &&
              near(support_along(0.3f, 0.2f, 0.70711f), 0.2353f, 1e-3f), "combat.feet_are_an_ellipse");
    // A body that stumbles goes the capture distance and no farther.
    float v = 2.25f, x = 0.0f;
    for (int i = 0; i < 6000; i++) { x += v * 1e-3f; v *= std::exp(-settle_rate(0.55f, EARTH) * 1e-3f); }
    std::snprintf(buf, sizeof(buf), "%.3f m, capture point %.3f", x, capture_distance(2.25f, 0.55f, EARTH));
    check(near(x, capture_distance(2.25f, 0.55f, EARTH), 0.005f), "combat.stumble_ends_over_the_foot", buf);
    float walked = 0.0f, most = 0.0f;
    for (int i = 0; i < 30; i++) { const float s = step_speed(0.34f, 0.5f, i / 60.0f); walked += s / 60.0f; most = std::max(most, s); }
    check(near(walked, 0.34f, 0.002f) && near(most, 1.5f * 0.34f / 0.5f, 1e-3f) && step_speed(0.34f, 0.5f, 0.6f) == 0.0f, "combat.step_goes_its_distance");
    // The end of a limb turned by the bend comes to the height that was asked for.
    const float reach = 0.71f, up = 0.31f, b = bend_to(reach, up, 0.1f), r = std::sqrt(reach * reach + up * up), a = std::atan2(up, reach) - b;
    check(near(std::atan2(0.1f, reach), a, 1e-4f) && r * std::sin(a) < 0.12f && bend_to(reach, up, 0.8f) == 0.0f && bend_to(reach, up, -5.0f) == MOST_BENT,
          "combat.bends_to_a_low_target");

    // The beast of the game is the beast of the tables; from the side a shove it did not expect throws it down.
    const Ref<VividEnemyData> beast = ResourceLoader::get_singleton()->load("res://resources/enemies/inugami.tres");
    const float caught = shove(400.0f, 0.3f, 0.1f, BEAST_MASS, EARTH) / BEAST_MASS;
    const Stance side = { beast->get_centre_height(), support_along(beast->get_support(), beast->get_support_side(), 0.0f), beast->get_step() };
    check(beast->get_mass() == BEAST_MASS && beast->get_centre_height() == BEAST.centre_height && beast->get_support() == BEAST.support && beast->get_step() == BEAST.step &&
              balance(caught, BEAST, EARTH) == STEPS && balance(caught, side, EARTH) == FALLS, "combat.shove_from_the_side_throws_down");

    // LIMB-PATH: the moves carry what the clips of today show. Else: python tools/moves_from_vela.py
    const Dictionary vela = JSON::parse_string(FileAccess::get_file_as_string("res://characters/vela/vela.json"));
    const Dictionary paths = vela["strike_path"], marks = vela["strike_s"], travels = vela["travel"];
    for (const char *file : { "01_jab", "02_power_straight", "04_uppercut", "05_hook", "06_elbow", "07_push_kick", "09_knee", "11_roundhouse", "12_spinning_kick", "13_shove", "19_backfist", "20_back_kick" }) {
        const Ref<VividMove> m = ResourceLoader::get_singleton()->load(String("res://resources/moves/") + file + ".tres");
        const Array path = paths.get(m->get_clip(), Array()), mark = marks.get(m->get_clip(), Array()), travel = travels.get(m->get_clip(), Array());
        bool same = m->get_limb_path().is_valid() && path.size() > 2 && path.size() == m->get_limb_path()->get_point_count() && mark.size() == 3;
        for (int i = 0; same && i < path.size(); i++) {
            const Array p = path[i];
            same = m->get_limb_path()->get_point_position(i).distance_to(Vector3(p[0], p[1], p[2])) < 1e-3f;
        }
        same = same && near(m->get_windup_time(), mark[0], 1e-3f) && near(m->get_windup_time() + m->get_strike_time(), mark[1], 1e-3f) &&
               near(m->get_windup_time() + m->get_strike_time() + m->get_recovery_time(), mark[2], 1e-3f) &&
               near(m->get_step_distance(), travel.size() == 2 ? (float)travel[0] : 0.0f, 1e-3f) && near(m->get_step_time(), travel.size() == 2 ? (float)travel[1] : 0.0f, 1e-3f);
        check(same, "combat.moves_agree_with_the_clips", file);
    }

    // A long soft contact is duller than a short one, and nothing begins or ends with a click.
    using namespace vivid_strike_sound;
    const std::vector<int16_t> blow = bake(BLOW), push = bake(PUSH), swing = bake(SWING);
    const float b_low = share_below(blow, 150.0f), p_low = share_below(push, 150.0f), s_low = share_below(swing, 150.0f);
    std::snprintf(buf, sizeof(buf), "below 150 Hz: blow %.2f push %.2f swing %.2f", b_low, p_low, s_low);
    bool clean = true;
    for (const auto *w : { &blow, &push, &swing }) clean = clean && std::abs(w->front()) < 3000 && std::abs(w->back()) < 300;
    check(p_low > b_low && b_low > s_low && s_low < 0.1f && clean, "combat.sound_of_a_blow", buf);
}

// ---- life: breath, blinks and lean of a character against measured people and Newton.

void test_life() {
    using namespace vivid_life;
    const float dt = 1.0f / 60.0f;
    // Standing: 14.6 breaths a minute, 42 % of each the way in, a quarter as deep as it goes
    Breath calm;
    int breaths = 0;
    float most = 0.0f, in = 0.0f, before = 0.0f;
    for (int i = 0; i < 60 * 600; i++) {
        const float phase = calm.phase;
        calm.advance(0.0f, -1.0f, 1.0f, dt);
        breaths += calm.phase < phase;
        in += calm.air() > before ? dt : 0.0f;
        before = calm.air();
        most = std::max(most, before);
    }
    check(std::abs(breaths / 10.0f - 14.6f) < 0.3f, "life.breath_at_rest_is_15_a_minute");
    check(std::abs(in / 600.0f - 0.42f) < 0.01f, "life.breath_in_is_shorter_than_out");
    check(most > REST_DEPTH && most < REST_DEPTH * 1.15f, "life.breath_at_rest_is_shallow");

    // A run with strides of 0.6 s: two of them for a breath, and each breath begins with the same foot
    Breath run;
    float stride = 0.3f, worst = 0.0f, jump = 0.0f;
    before = 0.0f;
    for (int i = 0; i < 60 * 90; i++) {
        stride = std::fmod(stride + dt / 0.6f, 1.0f);
        const float phase = run.phase;
        run.advance(1.0f, stride, 0.6f, dt);
        jump = std::max(jump, std::abs(run.air() - before));
        before = run.air();
        if (run.phase < phase && i > 60 * 60) worst = std::max(worst, std::min(stride, 1.0f - stride));
    }
    check(run.ratio == 2 && worst < 0.04f, "life.breath_keeps_time_with_the_legs");
    check(run.effort > 0.99f && jump < 0.06f, "life.breath_never_jumps");
    check(strides_for_breath(0.6f) == 2 && strides_for_breath(0.34f) == 3 && strides_for_breath(0.25f) == 4, "life.fast_legs_more_strides_a_breath");
    // It is still heavy when she stops, and calm a minute later
    for (int i = 0; i < 60 * 5; i++) run.advance(0.0f, -1.0f, 1.0f, dt);
    const float after = run.effort;
    for (int i = 0; i < 60 * 55; i++) run.advance(0.0f, -1.0f, 1.0f, dt);
    check(after > 0.6f && run.effort < 0.02f, "life.breath_stays_after_a_run");

    // Blinks: 17 a minute at uneven intervals, a third of a second, shut at once and open slowly
    Blink eyes;
    int blinks = 0;
    float shortest = 100.0f, longest = 0.0f, last = 0.0f;
    for (int i = 0; i < 60 * 3600; i++) {
        const float since = eyes.since;
        eyes.advance(1.0f, dt);
        if (eyes.since >= since) continue;
        if (blinks++) {
            shortest = std::min(shortest, i * dt - last);
            longest = std::max(longest, i * dt - last);
        }
        last = i * dt;
    }
    check(std::abs(blinks / 60.0f - 17.0f) < 1.5f, "life.blinks_17_a_minute");
    check(shortest > 0.6f && shortest < 1.2f && longest > 8.0f, "life.blinks_come_unevenly");
    check(Blink::shut_at(BLINK_CLOSE) > 0.99f && Blink::shut_at(BLINK_CLOSE * 0.5f) > 0.6f && Blink::shut_at(BLINK_CLOSE + BLINK_OPEN * 0.2f) > 0.6f && Blink::shut_at(0.34f) == 0.0f,
          "life.lid_falls_fast_and_rises_slowly");

    // Lean: atan(a / g). A steady circle of 3 m/s and radius 9 m pushes with 1 m/s2 to its middle: 5.8 degrees that way
    const Vector3 up(0, 1, 0);
    Lean lean;
    float angle = 0.0f;
    for (int i = 0; i < 60 * 6; i++) {
        angle += 3.0f / 9.0f * dt;
        lean.advance(Vector3(std::cos(angle), 0, std::sin(angle)) * 3.0f, up, 9.81f, dt);
    }
    const Vector3 to_middle(-std::sin(angle), 0, std::cos(angle));
    check(std::abs(lean.at.length() - std::atan(1.0f / 9.81f)) < 0.008f && lean.at.normalized().dot(to_middle) > 0.98f, "life.lean_into_a_turn");
    for (int i = 0; i < 60 * 3; i++) lean.advance(Vector3(3, 0, 0), up, 9.81f, dt);
    check(lean.at.length() < 0.002f, "life.no_lean_at_a_steady_run");
    check(lean_for(Vector3(200, 0, 0), 9.81f).length() <= MOST_LEAN && lean_for(Vector3(1, 0, 0), 0.0f) == Vector3(), "life.lean_has_a_limit");
    // The same at 30 and 240 frames a second
    Lean slow, fast;
    for (int i = 0; i < 9; i++) slow.advance(Vector3(i ? 2.0f : 0.0f, 0, 0), up, 9.81f, 1.0f / 30.0f);
    fast.advance(Vector3(), up, 9.81f, 1.0f / 30.0f);
    for (int i = 0; i < 64; i++) fast.advance(Vector3(2, 0, 0), up, 9.81f, 1.0f / 240.0f);
    check((slow.at - fast.at).length() < 0.03f, "life.lean_same_at_any_frame_rate");
}

// ---- inertia: the difference between two motions, a critically damped spring with a known solution
void test_inertia() {
    using namespace vivid_inertia;
    const float y = stiffness(0.2f);
    Rest one;
    one.x = Vector3(1, 0, 0);
    one.advance(y, 0.2f);
    check(std::abs(one.x.x - 0.02f) < 0.0005f, "inertia.two_percent_are_left_in_time");
    // It goes on with the speed it had ..
    Rest flies;
    flies.v = Vector3(0, 7, 0);
    flies.advance(y, 0.001f);
    check(std::abs(flies.x.y / 0.001f - 7.0f) < 0.3f, "inertia.goes_on_at_its_speed");
    // .. as far as v / (e y), at the time 1 / y, and never swings back through nothing.
    Rest coasts;
    coasts.v = Vector3(0, 7, 0);
    float most = 0.0f, least = 0.0f, when = 0.0f;
    for (int i = 1; i <= 2000; i++) {
        coasts.advance(y, 0.0005f);
        if (coasts.x.y > most) { most = coasts.x.y; when = i * 0.0005f; }
        least = MIN(least, coasts.x.y);
    }
    check(std::abs(most - 7.0f / (2.71828f * y)) < 0.001f && std::abs(when - 1.0f / y) < 0.001f && least >= 0.0f, "inertia.coasts_and_stops");
    Rest slow, fast;
    slow.x = fast.x = Vector3(1, -2, 0.5f);
    slow.v = fast.v = Vector3(-9, 4, 1);
    for (int i = 0; i < 3; i++) slow.advance(y, 1.0f / 30.0f);
    for (int i = 0; i < 24; i++) fast.advance(y, 1.0f / 240.0f);
    check((slow.x - fast.x).length() < 1e-4f && (slow.v - fast.v).length() < 1e-3f, "inertia.same_at_any_frame_rate");
    const Vector3 turn(0.3f, -1.1f, 0.7f);
    check((to_vector(to_turn(turn)) - turn).length() < 1e-5f && (to_vector(-to_turn(turn)) - turn).length() < 1e-5f && to_vector(Quaternion()) == Vector3(), "inertia.turns_and_back");
}

// ---- gaze: the eyes must meet the point, wherever it is within reach
void test_gaze() {
    using namespace vivid_gaze;
    const Vector2 there(33.0f, -14.0f);
    check((angles_of(way_of(there)) - there).length() < 1e-3f, "gaze.angles_and_way_agree");
    check(turn_of(there).xform(Vector3(0, 0, -1)).angle_to(way_of(there)) < 1e-4f, "gaze.turn_leads_along_the_way");
    // Her left is -X when she looks along -Z. An eye 40 mm to the right of the middle turns in by atan(.04 / d)
    const Vector2 in = eye_turn(Vector3(0, 0, -0.4f), Vector3(0.04f, 0, 0));
    check(std::abs(in.x - std::atan(0.1f * MEET) * 57.29578f) < 1e-3f && std::abs(in.y) < 1e-3f, "gaze.eyes_meet_at_a_near_point");
    float lost = 0.0f; // the nearest the camera comes, from every side: both eyes still have room
    for (float side = -60.0f; side <= 60.0f; side += 1.0f) {
        const float near = std::atan(0.04f * MEET / 0.24f) * 57.29578f;
        const Share s = share_of(Vector2(side, 0), near);
        for (float eye : { -near, near }) {
            const float left = side - s.chest.x - s.head.x + eye;
            lost = std::max(lost, std::abs(left - (float)within(Vector2(left, 0)).x));
        }
    }
    check(lost < 1e-3f, "gaze.both_eyes_have_room_when_near");
    // Chest, head and eyes together come to the target for everything within reach
    float worst = 0.0f, chest_early = 0.0f;
    for (float side = -REACH + 0.5f; side < REACH; side += 0.5f) {
        const Share s = share_of(Vector2(side, 0));
        worst = std::max(worst, std::abs(side - s.chest.x - s.head.x));
        if (std::abs(side) < NECK_EASY) chest_early = std::max(chest_early, std::abs(s.chest.x));
    }
    check(worst <= EYE_SIDE + 1e-3f && chest_early == 0.0f, "gaze.nothing_within_reach_is_missed");
    check(share_of(Vector2(4, 1)).head == Vector2(), "gaze.near_targets_are_for_the_eyes_alone");
    // The soft end: exact for small turns, never past the end, the same direction, no step where it begins
    float exact = 0.0f, over = 0.0f, bent = 0.0f, step = 0.0f;
    for (float a = 0.0f; a < 6.28f; a += 0.1f) {
        const Vector2 way(std::cos(a), std::sin(a));
        Vector2 was;
        for (float far = 0.1f; far < 60.0f; far += 0.1f) {
            const Vector2 now = eased(way * far);
            if (far < EYE_UP * EASY) exact = std::max(exact, (float)(now - way * far).length());
            over = std::max(over, (float)(now - within(now)).length());
            bent = std::max(bent, std::abs((float)now.cross(way)));
            step = std::max(step, (float)(now - was).length());
            was = now;
        }
    }
    check(exact < 1e-4f && over < 1e-3f && bent < 1e-3f && step < 0.101f, "gaze.eye_comes_softly_to_its_end");
    // A whole look, body standing: the eyes lead, are on the point before the head has come, stay on it while the
    // head goes on, and come back to the middle. Then the camera is led round her: no moment past the point.
    {
        struct Look { float on = 0.0f, stands = 0.0f, late = 0.0f, most = 0.0f, rest = 0.0f, off = 0.0f; };
        const auto play = [&](float dt, auto target) {
            Look l;
            Follow chest, head;
            Vector2 eye;
            float t = 0.0f;
            while (t < 2.0f) {
                t += dt;
                const Vector2 at(target(t), 0);
                const Share s = share_of(at);
                chest.advance(s.chest, 5.0f, dt);
                head.advance(s.head, 9.0f, dt);
                const Vector2 before = eye;
                eye = eye.move_toward(eased(at - chest.at - head.at), EYE_SPEED * dt);
                const float turning = std::abs(chest.speed.x + head.speed.x), moves = std::abs(eye.x - before.x) / dt;
                l.off = std::abs(at.x - chest.at.x - head.at.x - eye.x);
                if (l.off > 1.0f) l.on = t;
                if (turning > 12.0f && moves < 6.0f && l.off > 1.0f) l.stands += dt; // still, and not on the point: the puppet
                if (turning < 12.0f) l.late += moves * dt;
                l.most = std::max(l.most, std::abs((float)eye.x));
            }
            l.rest = eye.x;
            return l;
        };
        char buf[200];
        const Look look = play(1.0f / 60.0f, [](float) { return 40.0f; }), fine = play(1.0f / 240.0f, [](float) { return 40.0f; });
        std::snprintf(buf, sizeof(buf), "on the point after %.2f s, stood off it %.2f s, moved %.1f deg after the head, most %.1f, rests at %.1f", look.on, look.stands, look.late, look.most, look.rest);
        check(look.on < 0.42f && look.stands < 0.25f && look.late < 3.0f && look.most > 8.0f && look.rest < 2.5f && look.off < 0.01f, "gaze.eyes_lead_and_come_back", buf);
        std::snprintf(buf, sizeof(buf), "on the point after %.3f and %.3f s, rests at %.3f and %.3f", look.on, fine.on, look.rest, fine.rest);
        check(std::abs(look.on - fine.on) < 0.04f && std::abs(look.rest - fine.rest) < 0.05f, "gaze.look_same_at_any_frame_rate", buf);
        const Look led = play(1.0f / 60.0f, [](float t) { return 60.0f * std::min(t, 0.7f); });
        std::snprintf(buf, sizeof(buf), "off the point until %.2f s, moved %.1f deg after the head, most %.1f", led.on, led.late, led.most);
        check(led.on == 0.0f && led.late < 7.0f, "gaze.stays_on_a_moving_point", buf);
        Follow along; // behind a steady goal by the formula
        for (int i = 0; i < 960; i++) along.advance(Vector2(0.125f * (i + 1), 0), 9.0f, 1.0f / 240.0f);
        const float share = Follow::GO_ALONG * std::exp(-0.01f), behind = (1.0f - share) * 2.0f * 30.0f / 9.0f;
        std::snprintf(buf, sizeof(buf), "%.3f deg, by the formula %.3f", along.goal.x - along.at.x, behind);
        check(std::abs(along.goal.x - along.at.x - behind) < 0.02f, "gaze.head_behind_a_moving_goal_by_the_formula", buf);
    }
    Follow slow, fast;
    float past = 0.0f;
    for (int i = 0; i < 15; i++) slow.advance(Vector2(30, 0), 9.0f, 1.0f / 30.0f);
    for (int i = 0; i < 120; i++) {
        fast.advance(Vector2(30, 0), 9.0f, 1.0f / 240.0f);
        past = std::max(past, (float)fast.at.x - 30.0f);
    }
    check((slow.at - fast.at).length() < 1e-3f && past <= 0.0f, "gaze.head_same_at_any_frame_rate_never_past");
    // 1 - (1 + wt) e^-wt of the way
    check(std::abs(fast.at.x - 30.0f * (1.0f - 5.5f * std::exp(-4.5f))) < 1e-2f, "gaze.head_moves_by_the_formula");
}

// ---- springs: hair and soft parts of a character against the textbook (free and driven oscillator, hanging chain).

vivid_springs::Soft soft_part(float p_hertz, float p_damping, float p_limit = 10.0f) {
    vivid_springs::Soft s;
    s.hertz = p_hertz;
    s.damping = p_damping;
    s.limit = p_limit;
    s.sag = 0.0f;
    s.rest = Transform3D(Basis(Quaternion(Vector3(1, 0, 0), (float)Math_PI * 0.5f)), Vector3()); // points ahead
    s.level = s.rest.basis.get_rotation_quaternion();
    vivid_springs::settle(s, Transform3D());
    return s;
}

// Largest offset up while the base goes up and down, after it has settled.
float soft_driven(float p_hertz, float p_damping, float p_drive, float p_high, float p_rate) {
    vivid_springs::Soft s = soft_part(p_hertz, p_damping);
    float most = 0.0f;
    for (int i = 1; i < (int)(p_rate * 6.0f); i++) {
        const Transform3D base(Basis(), Vector3(0, p_high * std::sin((float)Math_TAU * p_drive * i / p_rate), 0));
        vivid_springs::step_soft(s, vivid_springs::Air(), base, Vector3(0, 1, 0), Vector3(), 1.0f / p_rate);
        if (i > p_rate * 3.0f) most = std::max(most, std::abs((float)s.off.y));
    }
    return most;
}

void test_springs_soft() {
    char buf[160];
    const vivid_springs::Air air;
    for (float rate : { 30.0f, 60.0f, 144.0f }) { // let go from aside: period and decrement by the formulas
        const float z = 0.2f;
        vivid_springs::Soft s = soft_part(4.0f, z);
        s.off = Vector3(0, 0.01f, 0);
        float last = 0.01f, first_cross = 0.0f, cross = 0.0f;
        int crossed = 0;
        for (int i = 1; i < (int)(rate * 1.5f); i++) {
            vivid_springs::step_soft(s, air, Transform3D(), Vector3(0, 1, 0), Vector3(), 1.0f / rate);
            const float y = s.off.y;
            if ((last > 0.0f) != (y > 0.0f)) {
                cross = (i - 1 + last / (last - y)) / rate;
                if (!crossed) first_cross = cross;
                crossed++;
            }
            last = y;
        }
        const float period = 2.0f * (cross - first_cross) / (crossed - 1), should = 1.0f / (4.0f * std::sqrt(1.0f - z * z));
        std::snprintf(buf, sizeof(buf), "at %d frames a second: %.4f s, by the formula %.4f", (int)rate, period, should);
        check(std::abs(period - should) < 0.03f * should, "springs.soft_period", buf);
    }
    { // one whole period: the offset falls by exp(-tau z / sqrt(1 - z2))
        const float z = 0.35f, hz = 4.0f, period = 1.0f / (hz * std::sqrt(1.0f - z * z));
        vivid_springs::Soft s = soft_part(hz, z);
        s.off = Vector3(0.01f, 0, 0);
        for (int i = 0; i < 20; i++) vivid_springs::step_soft(s, air, Transform3D(), Vector3(0, 1, 0), Vector3(), period / 20.0f);
        const float should = 0.01f * std::exp(-(float)Math_TAU * z / std::sqrt(1.0f - z * z));
        std::snprintf(buf, sizeof(buf), "%.5f, by the formula %.5f", s.off.x, should);
        check(std::abs(s.off.x - should) < 0.02f * 0.01f, "springs.soft_decrement", buf);
    }
    for (float rate : { 60.0f, 144.0f }) { // a run: r2 / sqrt((1 - r2)2 + (2 z r)2) of the way of the body
        const float r = 2.7f / 4.0f, z = 0.35f, should = 0.02f * r * r / std::sqrt((1 - r * r) * (1 - r * r) + 4 * z * z * r * r);
        const float got = soft_driven(4.0f, z, 2.7f, 0.02f, rate);
        std::snprintf(buf, sizeof(buf), "at %d frames a second: %.2f mm, by the formula %.2f", (int)rate, got * 1000, should * 1000);
        check(std::abs(got - should) < 0.05f * should, "springs.soft_in_a_run", buf);
    }
    { // lies on its back: the weight pulls it aside by share x g / w2 along each of the two axes, and it rests there
        vivid_springs::Soft s = soft_part(4.0f, 0.35f);
        s.sag = 0.5f;
        const Transform3D lies(Basis(Quaternion(Vector3(1, 0, 0), -(float)Math_PI * 0.5f)), Vector3());
        vivid_springs::settle(s, lies);
        for (int i = 0; i < 240; i++) vivid_springs::step_soft(s, air, lies, Vector3(0, 1, 0), Vector3(), 1.0f / 60.0f);
        const float w = (float)Math_TAU * 4.0f, should = std::sqrt(2.0f) * 0.5f * air.gravity / (w * w);
        std::snprintf(buf, sizeof(buf), "%.2f mm, by the formula %.2f", s.off.length() * 1000, should * 1000);
        check(std::abs(s.off.length() - should) < 0.02f * should, "springs.soft_leans", buf);
    }
    { // a blow of any strength, at any length of a frame: never past the limit, never without end
        float most = 0.0f, rest = 0.0f;
        for (float rate : { 5.0f, 24.0f, 240.0f }) {
            vivid_springs::Soft s = soft_part(4.0f, 0.35f, 0.2f);
            for (int i = 0; i < (int)(rate * 4.0f); i++) {
                vivid_springs::step_soft(s, air, Transform3D(), Vector3(0, 1, 0), i < rate * 2.0f ? Vector3(300, -900, 100) : Vector3(), 1.0f / rate);
                most = std::max(most, (float)s.turn.get_angle());
            }
            rest = std::max(rest, (float)s.turn.get_angle());
        }
        std::snprintf(buf, sizeof(buf), "largest turn %.3f of 0.2, two seconds later %.5f", most, rest);
        check(most <= 0.2001f && most > 0.15f && rest < 1e-3f, "springs.soft_limit", buf);
    }
}

vivid_springs::Lock hanging_lock(int p_pieces, float p_length, float p_bend) {
    vivid_springs::Lock k;
    const Quaternion down(Vector3(1, 0, 0), (float)Math_PI);
    for (int i = 0; i < p_pieces; i++) {
        k.rest.push_back(down);
        k.dirs.push_back(Vector3(0, -1, 0));
        k.length.push_back(p_length);
        k.bend.push_back(p_bend);
        k.limit.push_back(3.0f);
        k.least.push_back({});
    }
    vivid_springs::hang(k, Transform3D());
    return k;
}

// Seconds of a small swing without air.
float lock_period(int p_pieces, float p_length) {
    vivid_springs::Lock k = hanging_lock(p_pieces, p_length, 0.0f);
    vivid_springs::Air air;
    air.damp = 0.0f;
    air.terminal = 1e6f;
    for (Vector3 &p : k.at) p = Vector3(std::sin(0.02f) * -p.y, std::cos(0.02f) * p.y, 0);
    k.before = k.at;
    float last = 1.0f, first = -1.0f, cross = 0.0f;
    int crossed = 0;
    for (int i = 1; i < 1500; i++) {
        vivid_springs::step_lock(k, air, Transform3D(), Transform3D(), vivid_springs::Blow(), {});
        const float x = k.at.back().x;
        if (last < 0.0f && x >= 0.0f) {
            cross = i - 1 + last / (last - x);
            if (first < 0.0f) first = cross;
            else crossed++;
        }
        last = x;
    }
    return crossed ? (cross - first) / crossed * vivid_springs::STEP : 0.0f;
}

void test_springs_hair() {
    char buf[200];
    const vivid_springs::Air air;
    { // one piece: 2 pi sqrt(l / g). Two of the same: the slow swing of a double pendulum, w2 = (2 - sqrt 2) g / l
        const float one = lock_period(1, 0.25f), one_should = (float)Math_TAU * std::sqrt(0.25f / 9.81f);
        const float two = lock_period(2, 0.125f), two_should = (float)Math_TAU / std::sqrt((2.0f - std::sqrt(2.0f)) * 9.81f / 0.125f);
        std::snprintf(buf, sizeof(buf), "%.3f s and %.3f, by the formulas %.3f and %.3f", one, two, one_should, two_should);
        check(std::abs(one - one_should) < 0.02f * one_should && std::abs(two - two_should) < 0.02f * two_should, "springs.hair_period", buf);
    }
    for (float v : { 2.0f, 4.5f }) { // steady wind: tan of the lean = (wind / terminal)2. Gusts are part of the step, so the mean is taken
        vivid_springs::Lock k = hanging_lock(6, 0.05f, 0.0f);
        vivid_springs::Blow blow;
        blow.wind = Vector3(v, 0, 0);
        k.phase = 0.0f;
        blow.wave = 0.0f; // sin(0) = 0: 0.78 of the wind and no wave in the first piece
        for (int i = 0; i < 1200; i++) vivid_springs::step_lock(k, air, Transform3D(), Transform3D(), blow, {});
        const float got = std::atan2((float)k.at[0].x, -(float)k.at[0].y), should = std::atan(std::pow(0.78f * v / air.terminal, 2.0f));
        std::snprintf(buf, sizeof(buf), "wind %.1f: %.1f deg, by the formula %.1f", v, Math::rad_to_deg(got), Math::rad_to_deg(should));
        check(std::abs(got - should) < 0.12f, "springs.hair_in_the_wind", buf);
    }
    { // upright nothing moves, a tilted head leaves the end hanging
        vivid_springs::Lock k = hanging_lock(6, 0.05f, 0.1f);
        for (int i = 0; i < 600; i++) vivid_springs::step_lock(k, air, Transform3D(), Transform3D(), vivid_springs::Blow(), {});
        const float moved = (k.at.back() - Vector3(0, -0.3f, 0)).length();
        const Transform3D tilt(Basis(Quaternion(Vector3(0, 0, 1), 0.6f)), Vector3());
        for (int i = 0; i < 600; i++) vivid_springs::step_lock(k, air, tilt, Transform3D(), vivid_springs::Blow(), {});
        const float lean = (k.at[5] - k.at[4]).angle_to(Vector3(0, -1, 0));
        std::snprintf(buf, sizeof(buf), "moved %.3f mm, last piece under a head tilted by 34 deg leans %.1f deg", moved * 1000, Math::rad_to_deg(lean));
        check(moved < 1e-4f && lean < 0.1f, "springs.hair_hangs", buf);
    }
    { // a rod in its way: no joint inside, all lengths kept
        vivid_springs::Lock k = hanging_lock(6, 0.05f, 0.1f);
        k.near = { 0 };
        k.least.assign(6, { 0.04f });
        vivid_springs::Rod rod;
        rod.a = Vector3(0.03f, -0.2f, -1);
        rod.way = Vector3(0, 0, 2);
        rod.share = 0.25f;
        float in = 0.0f, stretch = 0.0f;
        vivid_springs::Blow blow;
        blow.wind = Vector3(4, 0, 0); // blows it onto the rod
        for (int i = 0; i < 600; i++) {
            vivid_springs::step_lock(k, air, Transform3D(), Transform3D(), blow, { rod });
            Vector3 p;
            for (const Vector3 &q : k.at) {
                if (i > 60) in = std::max(in, 0.04f - Vector2(q.x - 0.03f, q.y + 0.2f).length());
                stretch = std::max(stretch, std::abs((float)(q - p).length() - 0.05f));
                p = q;
            }
        }
        std::snprintf(buf, sizeof(buf), "deepest %.2f mm, longest change of length %.4f mm", in * 1000, stretch * 1000);
        check(in < 0.004f && stretch < 1e-5f, "springs.hair_on_a_body", buf);
    }
    { // the same swing of the head at 60, 144 and 37 frames a second
        float end[3];
        int n = 0;
        for (float rate : { 60.0f, 144.0f, 37.0f }) {
            vivid_springs::Figure f;
            f.number_of(0);
            f.locks.push_back(hanging_lock(6, 0.05f, 0.1f));
            f.softs.push_back(soft_part(4.0f, 0.35f));
            f.start({ Transform3D() });
            float most = 0.0f;
            for (int i = 1; i < (int)(rate * 3.0f); i++) {
                const float t = i / rate;
                f.advance({ Transform3D(Basis(Quaternion(Vector3(0, 0, 1), 0.4f * std::sin((float)Math_TAU * t))), Vector3()) }, Vector3(), Vector3(), Vector3(0, 1, 0), 1.0f / rate);
                if (t > 2.0f) most = std::max(most, (float)f.locks[0].at.back().x);
            }
            end[n++] = most;
        }
        std::snprintf(buf, sizeof(buf), "end of the lock goes %.1f, %.1f and %.1f mm aside", end[0] * 1000, end[1] * 1000, end[2] * 1000);
        check(std::abs(end[0] - end[1]) < 0.003f && std::abs(end[0] - end[2]) < 0.004f, "springs.any_frame_rate", buf);
    }
}

// WATER: what must hold for any world, on two seeds and two domains.
void test_hydrology() {
    using namespace vivid_hydrology;
    check(std::abs(river_width(4.0f * RIVER_FROM) / river_width(RIVER_FROM) - 2.0f) < 0.01f &&
          std::abs(river_depth(4.0f * RIVER_FROM) / river_depth(RIVER_FROM) - std::pow(4.0f, 0.4f)) < 0.01f, "water.hydraulic_geometry");
    check(std::abs(river_speed(1.0f, 0.0081f) - 2.0f) < 0.01f, "water.manning"); // 1 * 0.09 / 0.045
    for (const int seed : { 3715, 424242 }) {
        vivid_landform::Params p;
        p.seed = seed;
        const auto land = [p](float x, float z) { return vivid_landform::height_at(p, x, z, 0.0f); };
        const Map map(p, land), again(p, land);
        char buf[160];
        for (const int ix : { 0, 1 }) {
            const Domain &d = map.domain(ix, -ix), &e = again.domain(ix, -ix);
            std::snprintf(buf, sizeof(buf), "seed %d domain %d: rain %.0f, reached the lowest lake %.0f", seed, ix, d.rain, d.drained);
            check(d.rain > 1000.0f && std::abs(d.rain - d.drained) < 1e-3f * d.rain, "water.no_drop_lost", buf);
            float climb = 0.0f;
            for (const Segment &g : d.segments) climb = std::max(climb, d.nodes[(size_t)g.b].level - d.nodes[(size_t)g.a].level);
            std::snprintf(buf, sizeof(buf), "%d segments, worst climb %.3f m", (int)d.segments.size(), climb);
            check(climb < 1e-3f, "water.runs_down", buf);
            bool same = d.nodes.size() == e.nodes.size() && d.lakes.size() == e.lakes.size();
            for (size_t i = 0; same && i < d.nodes.size(); i++) same = d.nodes[i].level == e.nodes[i].level && d.nodes[i].x == e.nodes[i].x;
            check(same, "water.same_every_time");
            // At a border the land is untouched and dry, so two domains agree without asking each other.
            bool untouched = true;
            for (float along = 0.0f; along < SIZE; along += 7.0f)
                for (const float in : { 0.01f, 12.0f, SIZE - 12.0f }) {
                    for (const bool turned : { false, true }) {
                        const float x = d.x0 + (turned ? in : along), z = d.z0 + (turned ? along : in), h = land(x, z);
                        untouched = untouched && d.carve(x, z, h, 0.0f) == h && !d.water_at(x, z).here;
                    }
                }
            check(untouched, "water.border_untouched");
            // Water is held: beside a wet point the ground stands over the level or is wet as well.
            int wet = 0, open = 0;
            for (float z = d.z0; z < d.z0 + SIZE; z += 4.0f)
                for (float x = d.x0; x < d.x0 + SIZE; x += 4.0f) {
                    const Water w = d.water_at(x, z);
                    if (!w.here || w.fall || w.level <= d.carve(x, z, land(x, z), 0.0f)) continue;
                    wet++;
                    for (const auto &[ox, oz] : { std::pair<float, float>{ 2.0f, 0.0f }, { -2.0f, 0.0f }, { 0.0f, 2.0f }, { 0.0f, -2.0f } }) {
                        const Water n = d.water_at(x + ox, z + oz);
                        if (!n.here && d.carve(x + ox, z + oz, land(x + ox, z + oz), 0.0f) < w.level - 0.05f) { open++; break; }
                    }
                }
            std::snprintf(buf, sizeof(buf), "%d wet points of 4 m, %d stand open", wet, open);
            check(wet > 500 && open * 200 < wet, "water.held_by_banks", buf);
        }
        bool dry = true;
        for (float a = 0.0f; a < 6.28f; a += 0.2f)
            for (const float r : { 0.0f, 10.0f, 25.0f, 40.0f }) dry = dry && !map.domain(0, 0).water_at(r * std::cos(a), r * std::sin(a)).here;
        check(dry, "water.arrival_is_dry");
    }
}

// WATER-SETTLES: the land is cut, the answer is known.
void test_water_settles() {
    using namespace vivid_hydrology;
    using Field = std::function<float(float, float)>;
    vivid_landform::Params p;
    p.seed = 3715;
    const Map map(p, [p](float x, float z) { return vivid_landform::height_at(p, x, z, 0.0f); });
    const Domain &d = map.domain(0, 0);
    const Field land = [&](float x, float z) { return map.carve(x, z, vivid_landform::height_at(p, x, z, 0.0f)); };
    const auto settle = [&](const Field &p_cut) { return d.settled([&](float x, float z) { return land(x, z) - p_cut(x, z); }, p_cut); };
    char buf[128];
    check(!settle([](float, float) { return 0.0f; }), "water.settles_nothing_cut");

    // A stretch of river away from lakes, with the widest channel: its middle node.
    int from = 0, on = -1, chain_from = 0, chain_to = 0;
    for (const int end : d.chain_end) {
        for (int q = from + 8; q < end - 8; q++) {
            const vivid_hydrology::Node &n = d.nodes[(size_t)d.segments[(size_t)q].a];
            if (n.frozen || d.lake[(size_t)((int)((n.z - d.z0) / CELL) * NODES + (int)((n.x - d.x0) / CELL))]) continue;
            if (on < 0 || n.half > d.nodes[(size_t)on].half) { on = d.segments[(size_t)q].a; chain_from = from; chain_to = end; }
        }
        from = end;
    }
    check(on >= 0, "water.settles_found_a_river");
    if (on < 0) return;
    const vivid_hydrology::Node &n = d.nodes[(size_t)on];
    const auto within = [&](float x, float z, float r) { return std::hypot(x - n.x, z - n.z) < r; };

    const std::shared_ptr<Domain> slice = settle([&](float x, float z) { return within(x, z, 40.0f) ? 6.0f : 0.0f; });
    float climb = 0.0f, rise = 0.0f;
    if (slice) {
        for (int q = chain_from; q < chain_to; q++) climb = std::max(climb, slice->nodes[(size_t)slice->segments[(size_t)q].b].level - slice->nodes[(size_t)slice->segments[(size_t)q].a].level);
        for (size_t i = 0; i < d.nodes.size(); i++) rise = std::max(rise, slice->nodes[i].level - d.nodes[i].level);
    }
    // It cannot sink under the river below the cut, or it would be a pond that overflows.
    std::snprintf(buf, sizeof(buf), "%.2f m lower, climbs %.3f, falls %d -> %d", slice ? n.level - slice->nodes[(size_t)on].level : 0.0f, climb, (int)d.falls.size(), slice ? (int)slice->falls.size() : 0);
    check(slice && climb < 1e-3f && rise < 1e-3f, "water.settles_never_climbs", buf);
    const std::shared_ptr<Domain> all = settle([&](float, float) { return 6.0f; });
    check(all && std::abs(n.level - all->nodes[(size_t)on].level - 6.0f) < 0.6f, "water.settles_with_its_bed");
    const std::shared_ptr<Domain> pit = settle([&](float x, float z) { return within(x, z, 3.0f) ? 5.0f : 0.0f; });
    const float sunk = pit ? n.level - pit->nodes[(size_t)on].level : 0.0f;
    std::snprintf(buf, sizeof(buf), "%.2f m lower over a pit of 5 m", sunk);
    check(sunk < 1.5f, "water.settles_pit_stays_full", buf);

    std::snprintf(buf, sizeof(buf), "%d ponds, the first %.2f m deep, %.2f m from the river's level", pit ? (int)pit->pools.size() : 0,
                  pit && !pit->pools.empty() ? pit->pools[0].deep : 0.0f, pit && !pit->pools.empty() ? pit->pools[0].level - pit->nodes[(size_t)on].level : 0.0f);
    check(pit && pit->pools.size() == 1 && pit->pools[0].deep > 4.5f && std::abs(pit->pools[0].level - pit->nodes[(size_t)on].level) < 0.1f, "water.a_pit_in_a_river_is_full", buf);

    // Down the river from `on`, across it: for the two works below.
    const vivid_hydrology::Node &after = n;
    int q_on = chain_from;
    while (d.segments[(size_t)q_on].a != on) q_on++;
    const vivid_hydrology::Node &next = d.nodes[(size_t)d.segments[(size_t)q_on].b];
    const float ux = (next.x - after.x) / std::hypot(next.x - after.x, next.z - after.z), uz = (next.z - after.z) / std::hypot(next.x - after.x, next.z - after.z);
    const auto lowest_on = [&](const Domain &p_w, float x, float z) { const Water w = p_w.water_at(x, z); return w.here ? w.level : -1e6f; };
    const auto never_climbs = [](const Domain &p_w, size_t p_first) {
        float up = 0.0f;
        for (size_t q = p_first; q < p_w.segments.size(); q++) up = std::max(up, p_w.nodes[(size_t)p_w.segments[q].b].level - p_w.nodes[(size_t)p_w.segments[q].a].level);
        return up;
    };

    // A dam 3 m over the water, 60 m wide: the river stands behind it and finds a way round or over.
    const Field dam = [&](float x, float z) {
        const float along = (x - n.x) * ux + (z - n.z) * uz, side = std::abs((x - n.x) * uz - (z - n.z) * ux);
        return std::abs(along) < 4.0f && side < 60.0f ? -std::max(0.0f, n.level + 3.0f - land(x, z)) : 0.0f;
    };
    const std::shared_ptr<Domain> held = settle(dam);
    float stands = -1e6f;
    if (held) stands = lowest_on(*held, n.x - ux * 9.0f, n.z - uz * 9.0f);
    std::snprintf(buf, sizeof(buf), "%.2f m over the river behind a dam of 3 m, %d ponds, %d streams, climbs %.3f", stands - n.level, held ? (int)held->pools.size() : 0,
                  held ? (int)(held->chain_end.size() - d.chain_end.size()) : 0, held ? never_climbs(*held, d.segments.size()) : 9.0f);
    check(held && stands > n.level + 0.3f && stands < n.level + 3.9f && !held->pools.empty() && never_climbs(*held, d.segments.size()) < 1e-3f, "water.a_dam_makes_a_pond", buf);

    // Every river of the domain dammed at its outlet, its middle and its mouth: it ends, soon, and no water climbs.
    {
        float worst_ms = 0.0f, worst_climb = 0.0f;
        int dams = 0, dried = 0, first = 0;
        for (const int end : d.chain_end) {
            for (const int q : { first, (first + end) / 2, end - 1 }) {
                const vivid_hydrology::Node &a = d.nodes[(size_t)d.segments[(size_t)q].a], &b = d.nodes[(size_t)d.segments[(size_t)q].b];
                const float len = std::max(0.1f, std::hypot(b.x - a.x, b.z - a.z)), vx = (b.x - a.x) / len, vz = (b.z - a.z) / len;
                const Field wall = [&](float x, float z) {
                    const float along = (x - a.x) * vx + (z - a.z) * vz, side = std::abs((x - a.x) * vz - (z - a.z) * vx);
                    return std::abs(along) < 6.0f && side < 35.0f ? -std::max(0.0f, a.level + 2.5f - land(x, z)) : 0.0f;
                };
                const uint64_t t0 = vivid_prof::now_usec();
                const std::shared_ptr<Domain> dammed = d.settled([&](float x, float z) { return land(x, z) - wall(x, z); }, wall, &d, 0.0f);
                worst_ms = std::max(worst_ms, (float)(vivid_prof::now_usec() - t0) / 1000.0f);
                if (q == first && dammed && dammed->nodes[(size_t)d.segments[(size_t)q].b].frozen) dried++;
                if (dammed) worst_climb = std::max(worst_climb, never_climbs(*dammed, d.segments.size()));
                dams++;
            }
            first = end;
        }
        std::snprintf(buf, sizeof(buf), "%d dams, %d rivers dry from the outlet on, the slowest in %.0f ms, climbs %.3f", dams, dried, worst_ms, worst_climb);
        check(worst_ms < 400.0f && worst_climb < 0.05f && dried > (int)d.chain_end.size() / 2, "water.any_dam_settles", buf);
    }

    // The same seen happening: at first nothing has moved, at the end it is the same water.
    if (held) {
        const std::shared_ptr<Domain> live = d.settled([&](float x, float z) { return land(x, z) - dam(x, z); }, dam, &d, 1e9f);
        const float before = lowest_on(d, n.x - ux * 9.0f, n.z - uz * 9.0f);
        const float at_once = live->water_at(n.x - ux * 9.0f, n.z - uz * 9.0f, 0.0f).level, later = live->water_at(n.x - ux * 9.0f, n.z - uz * 9.0f, live->settles_in).level;
        std::snprintf(buf, sizeof(buf), "%.2f -> %.2f in %.0f s, was %.2f", at_once, later, live->settles_in, before);
        check(live->settles_in > 1.0f && std::abs(later - stands) < 0.05f && at_once < later - 0.2f && std::abs(at_once - before) < 1.0f, "water.a_pond_takes_time", buf);
    }
    const Move tank{ 4.0f, 10.0f, 20.0f }; // half of the time to empty: a quarter of the head is left (Torricelli)
    check(tank.at(0.0f) == 4.0f && std::abs(tank.at(20.0f) - 1.0f) < 1e-4f && tank.at(30.0f) == 0.0f, "water.drains_like_a_tank");

    // A blind trench beside the river, deeper than its bed: it fills to the level of the river, which runs on.
    const Field trench = [&](float x, float z) {
        const float along = (x - n.x) * ux + (z - n.z) * uz, side = (x - n.x) * uz - (z - n.z) * ux;
        return side > 0.0f && side < 70.0f && std::abs(along) < 4.0f ? std::max(0.0f, land(x, z) - (n.level - n.depth - 1.5f - 0.05f * side)) : 0.0f;
    };
    const std::shared_ptr<Domain> away = settle(trench);
    const vivid_hydrology::Water in_trench = away ? away->water_at(n.x + uz * 40.0f, n.z - ux * 40.0f) : vivid_hydrology::Water();
    std::snprintf(buf, sizeof(buf), "the trench holds water: %d, at %.2f m to the river", (int)in_trench.here, in_trench.level - n.level);
    check(in_trench.here && in_trench.level < n.level + 0.05f, "water.a_blind_trench_fills_from_the_river", buf);

    // A trench 3 m under the level, from a lake to the nearest ground that is lower.
    for (size_t k = 0; k < d.lakes.size(); k++) {
        const Lake &l = d.lakes[k];
        if (l.frozen || l.terminal || l.level - land(l.x, l.z) < 3.8f) continue;
        for (float a = 0.0f; a < 6.2f; a += 0.4f) {
            const float dx = std::cos(a), dz = std::sin(a);
            float out = 0.0f;
            for (float r = 20.0f; r < 160.0f && out == 0.0f; r += 4.0f) if (land(l.x + dx * r, l.z + dz * r) < l.level - 4.0f && !d.water_at(l.x + dx * r, l.z + dz * r).here) out = r;
            if (out == 0.0f || std::abs(l.x + dx * out - d.x0 - 0.5f * SIZE) > 0.45f * SIZE || std::abs(l.z + dz * out - d.z0 - 0.5f * SIZE) > 0.45f * SIZE) continue;
            const std::shared_ptr<Domain> open = settle([&](float x, float z) {
                const float r = (x - l.x) * dx + (z - l.z) * dz, side = std::abs((x - l.x) * dz - (z - l.z) * dx);
                return r > 0.0f && r < out + 8.0f && side < 9.0f ? std::max(0.0f, land(x, z) - (l.level - 3.0f)) : 0.0f;
            });
            const float drop = open ? l.level - open->lakes[k].level : 0.0f;
            std::snprintf(buf, sizeof(buf), "lake %d is %.2f m lower through a trench of 3 m", (int)k, drop);
            // It runs out to the floor of the trench, or the hollow behind that fills and stands as high as the lake.
            const vivid_hydrology::Water beyond = open ? open->water_at(l.x + dx * (out + 4.0f), l.z + dz * (out + 4.0f)) : vivid_hydrology::Water();
            check(std::abs(drop - 3.0f) < 0.3f || (drop > 0.3f && beyond.here && std::abs(beyond.level - open->lakes[k].level) < 0.1f), "water.settles_lake_runs_out", buf);
            const int streams = open ? (int)(open->chain_end.size() - d.chain_end.size()) : 0;
            const vivid_hydrology::Node *foot = streams > 0 ? &open->nodes[(size_t)open->segments.back().b] : nullptr;
            const bool ends_wet = foot && (d.water_at(foot->x, foot->z).here || (!open->pools.empty()));
            std::snprintf(buf, sizeof(buf), "%d streams of %d nodes, ends in water: %d, climbs %.3f", streams, open ? (int)(open->nodes.size() - d.nodes.size()) : 0, (int)ends_wet, open ? never_climbs(*open, d.segments.size()) : 9.0f);
            // What ran out lies in the ponds: not less than a half of it gone, not several times more made of nothing.
            float gone = 0.7f * l.cells * CELL * CELL * drop, lies = 0.0f;
            bool inside = true;
            for (const Pool &pool : open ? open->pools : std::vector<Pool>()) {
                lies += pool.volume;
                inside &= pool.x0 > d.x0 + 4.0f && pool.z0 > d.z0 + 4.0f && pool.x0 + pool.step * pool.w < d.x0 + SIZE - 4.0f && pool.z0 + pool.step * pool.h < d.z0 + SIZE - 4.0f;
            }
            char more[96];
            std::snprintf(more, sizeof(more), "%.0f m3 ran out, %.0f m3 in %d ponds", gone, lies, open ? (int)open->pools.size() : 0);
            check(inside && (lies < 3.0f * gone + 4000.0f), "water.a_breach_makes_no_water", more);
            check(streams > 0 && ends_wet && never_climbs(*open, d.segments.size()) < 1e-3f, "water.a_breach_sends_a_stream", buf);
            return;
        }
    }
    check(false, "water.settles_lake_runs_out", "no lake to try");
}

// OPEN-WAY: connected vessels beside a lake and a river. The answers are known before the water is asked.
void test_water_open_way() {
    using namespace vivid_hydrology;
    using Field = std::function<float(float, float)>;
    vivid_landform::Params p;
    p.seed = 3715;
    const Map map(p, [p](float x, float z) { return vivid_landform::height_at(p, x, z, 0.0f); });
    const Domain &d = map.domain(0, 0);
    const Field land = [&](float x, float z) { return map.carve(x, z, vivid_landform::height_at(p, x, z, 0.0f)); };
    struct Box { float from, to, side, floor; }; // along the way out of the water, metres; bottom over its level
    char buf[160];

    // A place on the shore of water where the bank holds for 20 m, and the way out of it.
    struct Bank { float x = 0, z = 0, dx = 1, dz = 0, level = 0; bool found = false; };
    const auto wet = [&](float x, float z) { const Water w = d.water_at(x, z); return w.here && w.level > land(x, z); };
    const auto bank_of = [&](float cx, float cz, float level, float reach) {
        Bank b;
        for (int a = 0; a < 16 && !b.found; a++) {
            const float dx = std::cos(a * 0.3927f), dz = std::sin(a * 0.3927f);
            float r = 0.0f;
            const auto same = [&](float x, float z) { return wet(x, z) && std::abs(d.water_at(x, z).level - level) < 0.15f; };
            while (r < reach && same(cx + dx * r, cz + dz * r)) r += 0.5f;
            if (r >= reach) continue;
            bool holds = true;
            for (float out = 1.0f; out < 26.0f && holds; out += 1.0f) for (const float side : { -6.0f, 0.0f, 6.0f }) {
                const float x = cx + dx * (r + out) - dz * side, z = cz + dz * (r + out) + dx * side;
                holds = holds && (land(x, z) > level + (out > 2.0f ? 0.1f : -0.2f)) && (out < 2.5f || !wet(x, z));
            }
            if (holds) b = { cx + dx * r, cz + dz * r, dx, dz, level, true };
        }
        return b;
    };
    const auto cut_by = [&](const Bank &b, std::vector<Box> p_boxes) {
        return Field([&land, b, p_boxes](float x, float z) {
            const float along = (x - b.x) * b.dx + (z - b.z) * b.dz, side = std::abs((x - b.x) * b.dz - (z - b.z) * b.dx);
            float off = 0.0f;
            for (const Box &o : p_boxes) if (along > o.from && along < o.to && side < o.side) off = std::max(off, land(x, z) - (b.level + o.floor));
            return off;
        });
    };
    const auto settle = [&](const Field &p_cut, const Domain *p_was = nullptr, float p_since = 1e9f, const std::vector<Held> &p_held = {}) {
        return d.settled([&land, p_cut](float x, float z) { return land(x, z) - p_cut(x, z); }, p_cut, p_was, p_since, p_held);
    };
    // Depth of the water in the middle of the pit, -1: dry.
    const auto in_pit = [&](const std::shared_ptr<Domain> &p_d, const Bank &b, const Field &p_cut, float p_along, float p_since = 1e9f) {
        const float x = std::round(b.x + b.dx * p_along), z = std::round(b.z + b.dz * p_along);
        const Water w = p_d ? p_d->water_at(x, z, p_since) : d.water_at(x, z);
        const float ground = land(x, z) - p_cut(x, z);
        return w.here && w.level > ground ? w.level - ground : -1.0f;
    };

    Bank lake, river;
    int of = -1;
    for (size_t k = 0; k < d.lakes.size() && !lake.found; k++)
        if (!d.lakes[k].frozen && d.lakes[k].cells > 60) { lake = bank_of(d.lakes[k].x, d.lakes[k].z, d.lakes[k].level, 200.0f); of = (int)k; }
    for (const Segment &s : d.segments) {
        if (river.found) break;
        const vivid_hydrology::Node &a = d.nodes[(size_t)s.a], &b = d.nodes[(size_t)s.b];
        if (a.frozen || a.half < 3.0f || a.level - b.level > 0.2f || s.fall) continue;
        river = bank_of(a.x, a.z, a.level, 12.0f);
    }
    check(lake.found && river.found, "water.open_way_finds_banks");
    if (!lake.found || !river.found) return;

    for (const Bank &b : { lake, river }) {
        const bool is_lake = b.level == lake.level;
        const char *what = is_lake ? "lake" : "river";
        // A closed pit is dry however deep it is and however near: 1.5 m of ground hold.
        bool dry = true;
        for (const float deep : { -0.5f, -2.0f, -6.0f, -15.0f }) for (const float wall : { 2.0f, 4.0f, 9.0f }) {
            const Field pit = cut_by(b, { { wall, wall + 6.0f, 3.0f, deep } });
            const std::shared_ptr<Domain> now = settle(pit);
            const float depth = in_pit(now, b, pit, wall + 3.0f);
            const float drop = !now ? 0.0f : is_lake ? d.lakes[(size_t)of].level - now->lakes[(size_t)of].level : 0.0f;
            if (depth > 0.0f || std::abs(drop) > 0.001f || (now && !now->pools.empty())) {
                dry = false;
                std::snprintf(buf, sizeof(buf), "%s: pit %.1f m deep behind %.0f m of ground has %.2f m of water, the lake fell %.2f", what, -deep, wall, depth, drop);
            }
        }
        check(dry, "water.a_closed_pit_is_dry", dry ? what : buf);

        // A channel lets it in up to the level of the water, a sill over the water does not.
        const Field open = cut_by(b, { { 4.0f, 10.0f, 3.0f, -3.0f }, { -4.0f, 5.0f, 1.6f, -1.0f } });
        const std::shared_ptr<Domain> full = settle(open);
        const float deep = in_pit(full, b, open, 7.0f);
        std::snprintf(buf, sizeof(buf), "%s: %.2f m of water in a pit of 3 m through a channel", what, deep);
        check(deep > 2.6f && deep < 3.15f, "water.a_channel_fills_the_pit", buf);
        const Field sill = cut_by(b, { { 4.0f, 10.0f, 3.0f, -3.0f }, { -4.0f, 5.0f, 1.6f, 0.15f } });
        check(in_pit(settle(sill), b, sill, 7.0f) < 0.0f, "water.a_sill_over_the_water_holds", what);

        // It takes time: at first the pit is dry, then it rises, and never over the water it comes from.
        const std::shared_ptr<Domain> live = settle(open, &d, 0.0f);
        float at_once = in_pit(live, b, open, 7.0f, 0.0f), last = 0.0f;
        bool rises = live != nullptr;
        for (float t = 0.0f; live && t <= live->settles_in; t += 0.25f) {
            const float h = std::max(0.0f, in_pit(live, b, open, 7.0f, t));
            rises = rises && h > last - 0.01f && h < deep + 0.05f;
            last = h;
        }
        std::snprintf(buf, sizeof(buf), "%s: %.2f m at once, %.2f m after %.1f s", what, at_once, last, live ? live->settles_in : 0.0f);
        check(rises && at_once < 0.25f && std::abs(last - deep) < 0.05f && live->settles_in > 1.4f, "water.a_pit_takes_time", buf);

        // Closed again half way: what came in stays, no more comes; the same out of a save and after more time.
        if (live) {
            const Field shut = cut_by(b, { { 4.0f, 10.0f, 3.0f, -3.0f } });
            const float half_way = 0.6f * live->settles_in;
            const std::vector<Held> held = live->held(half_way);
            const std::shared_ptr<Domain> after = settle(shut, live.get(), half_way, held), loaded = settle(shut, nullptr, 1e9f, held);
            const std::shared_ptr<Domain> later = after ? settle(shut, nullptr, 1e9f, after->held(60.0f)) : nullptr;
            const float stays = in_pit(after, b, shut, 7.0f), again = in_pit(loaded, b, shut, 7.0f), still = in_pit(later, b, shut, 7.0f);
            std::snprintf(buf, sizeof(buf), "%s: %.2f m closed off half way, %.2f from a save, %.2f later", what, stays, again, still);
            check(stays > 0.3f && stays < deep && std::abs(stays - again) < 0.02f && std::abs(stays - still) < 0.02f, "water.a_closed_pit_keeps_its_water", buf);
            check(in_pit(settle(shut), b, shut, 7.0f) < 0.0f, "water.and_was_dry_without_it", what);
            // A world just opened: the cut counts as fresh, yet the water of the save stands there at once. Soil that
            // slides while water is still on its way (here the pit gets deeper) takes none of it either.
            const std::shared_ptr<Domain> opened = settle(shut, &d, 0.0f, held);
            const Field slid = cut_by(b, { { 4.0f, 10.0f, 3.0f, -3.0f }, { 6.0f, 8.0f, 1.2f, -4.0f } });
            const std::shared_ptr<Domain> deeper = opened ? settle(slid, opened.get(), 0.0f, opened->held(0.0f)) : nullptr;
            const std::shared_ptr<Domain> back = deeper ? settle(shut, deeper.get(), 0.1f, deeper->held(0.1f)) : nullptr;
            const float there = in_pit(opened, b, shut, 7.0f, 0.0f), kept = in_pit(back, b, shut, 7.0f);
            std::snprintf(buf, sizeof(buf), "%s: %.2f m saved, %.2f at once after loading, %.2f after the soil slid twice", what, again, there, kept);
            check(std::abs(there - again) < 0.02f && std::abs(kept - again) < 0.05f, "water.a_loaded_pit_keeps_its_water", buf);
            const Field emptied = cut_by(b, { { 4.0f, 10.0f, 3.0f, -3.0f }, { 9.0f, 15.0f, 3.0f, -9.0f } }); // a deeper hole beside it
            const std::shared_ptr<Domain> moved = settle(emptied, nullptr, 1e9f, after ? after->held(60.0f) : held);
            float before = 0.0f, now = 0.0f;
            for (const Held &h : held) before += h.volume;
            if (moved) for (const Held &h : moved->held(1e9f)) now += h.volume;
            std::snprintf(buf, sizeof(buf), "%s: %.1f m3 -> %.1f m3", what, before, now);
            check(std::abs(before - now) < 0.03f * before + 0.5f, "water.a_pit_loses_nothing", buf);
        }
    }
    // The lake gives what the pit takes: levels meet, A (L - h) = V(h).
    const Field great = cut_by(lake, { { 5.0f, 23.0f, 6.0f, -8.0f }, { -4.0f, 6.0f, 1.6f, -2.0f } });
    const std::shared_ptr<Domain> shared = settle(great);
    float taken = 0.0f, drop = 0.0f;
    if (shared) { for (const Pool &o : shared->pools) taken += o.volume; drop = d.lakes[(size_t)of].level - shared->lakes[(size_t)of].level; }
    const float given = drop * (float)d.lakes[(size_t)of].cells * CELL * CELL;
    std::snprintf(buf, sizeof(buf), "the pit took %.0f m3, the lake gave %.0f m3 and fell %.3f m", taken, given, drop);
    check(taken > 1000.0f && std::abs(given - taken) < 0.12f * taken, "water.a_lake_gives_what_the_pit_takes", buf);
}

// Bodies in water against Archimedes and the terminal speed; what falls by the temperature.
void test_water_bodies() {
    using namespace vivid_fluid;
    const float g = 9.8f, dt = 1.0f / 60.0f;
    for (const float density : { 0.917f, 0.5f }) { // an ice cube shows a twelfth
        float y = 0.0f, v = 0.0f; // sole of a 2 m body, level at 0
        for (int i = 0; i < 3600; i++) {
            const float under = sunk(0.0f, y, 2.0f);
            v = drag(v + (lift(g, under, density) - g) * dt, 2.0f * under + 0.5f, dt);
            y += v * dt;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "density %.3f floats %.3f under", density, sunk(0.0f, y, 2.0f));
        check(std::abs(sunk(0.0f, y, 2.0f) - density) < 0.02f, "water.floats_by_density", buf);
    }
    const float density = 2.6f, k = ball_drag(0.5f, density);
    float v = 0.0f;
    for (int i = 0; i < 1200; i++) v = drag(v + (lift(g, 1.0f, density) - g) * dt, k, dt);
    const float terminal = std::sqrt(g * (1.0f - 1.0f / density) / k);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%.2f m/s, by formula %.2f", -v, terminal);
    check(std::abs(-v - terminal) < 0.05f * terminal, "water.stone_sinks_at_its_speed", buf);
    check(drag(100.0f, 50.0f, 1.0f) > 0.0f && drag(-100.0f, 50.0f, 1.0f) < 0.0f, "water.drag_never_turns_back");

    using W = VividWeather;
    check(W::fall_at(W::RAIN, 10.0f, 0.6f, 0.5f, W::CLEAR) == W::RAIN && W::fall_at(W::RAIN, -4.0f, 0.6f, 0.5f, W::CLEAR) == W::SNOW &&
          W::fall_at(W::SNOW, 8.0f, 0.6f, 0.5f, W::CLEAR) == W::RAIN && W::fall_at(W::CLEAR, -9.0f, 1.0f, 0.0f, W::CLEAR) == W::CLEAR, "weather.kind_by_temperature");
    check(W::fall_at(W::RAIN, 20.0f, 0.1f, 0.5f, W::CLEAR) == W::CLEAR, "weather.desert_stays_dry");
    check(W::fall_at(W::RAIN, 1.0f, 0.6f, 0.0f, W::SNOW) == W::SNOW && W::fall_at(W::RAIN, 0.0f, 0.6f, 0.0f, W::RAIN) == W::RAIN, "weather.border_does_not_flicker");
    vivid_landform::Params p;
    const float low = vivid_landform::climate_at(p, 90.0f, 40.0f, 5.0f).temperature, high = vivid_landform::climate_at(p, 90.0f, 40.0f, 45.0f).temperature;
    check(std::abs(low - high - 40.0f * vivid_landform::CLIMATE_LAPSE) < 0.01f, "weather.colder_with_height");

    const PackedByteArray hollows = bake_hollows(128)->get_data();
    int flooded = 0;
    for (int i = 0; i < 128 * 128; i++) flooded += hollows[i] < 77; // 0.3 of 255
    check(std::abs(flooded - 0.3f * 128 * 128) < 0.02f * 128 * 128, "water.puddles_take_their_share");

    // The sound of water is a texture: no louder at the seam, and no band of it falls apart into single
    // drops. The kurtosis of steady noise is 3, our first sound dripped with 17.
    for (const vivid_water_sound::Kind &kind : { vivid_water_sound::BROOK, vivid_water_sound::RIVER, vivid_water_sound::FALL }) {
        const std::vector<int16_t> wave = vivid_water_sound::bake(4.0f, kind);
        double sum = 0.0, step = 0.0;
        for (size_t i = 1; i < wave.size(); i++) {
            sum += (double)wave[i] * wave[i];
            step = std::max(step, std::abs((double)wave[i] - wave[i - 1]));
        }
        const float loud = (float)(std::sqrt(sum / (double)wave.size()) / 32768.0);
        const float drip = std::max(vivid_water_sound::spikes(wave, 500.0f), std::max(vivid_water_sound::spikes(wave, 1000.0f), vivid_water_sound::spikes(wave, 3000.0f)));
        std::snprintf(buf, sizeof(buf), "loudness %.3f, seam %d of %.0f, spikes %.1f", loud, std::abs(wave.front() - wave.back()), step, drip);
        check(std::abs(loud - vivid_water_sound::LOUDNESS) < 0.01f && std::abs(wave.front() - wave.back()) <= step && drip < 5.0f, "water.sound_is_a_texture", buf);
    }
}

void test_sound_mix() {
    check(std::abs(vivid_audio::gain_db(1.0f)) < 1e-4f && std::abs(vivid_audio::gain_db(0.5f) + 10.0f) < 1e-4f && vivid_audio::gain_db(0.0f) <= -80.0f, "sound.half_the_slider_is_half_as_loud");
    const String saved_path = vivid_settings::get_path(), path = "user://selftest_sound.cfg";
    vivid_settings::set_path(path);
    vivid_audio::setup();
    AudioServer *server = AudioServer::get_singleton();
    bool all = true;
    for (int i = 0; i < vivid_audio::CHANNEL_COUNT; i++) {
        const vivid_audio::Channel &c = vivid_audio::CHANNELS[i];
        const int bus = server->get_bus_index(c.bus);
        all &= bus >= 0 && (bus == 0 || (server->get_bus_send(bus) == StringName(c.send) && server->get_bus_index(c.send) < bus));
    }
    check(all, "sound.every_channel_has_a_bus_that_runs_to_master");
    vivid_audio::set_volume(vivid_audio::AMBIENCE, 0.25f);
    const int ambience = server->get_bus_index(vivid_audio::AMBIENCE), effects = server->get_bus_index(vivid_audio::EFFECTS);
    check(std::abs(server->get_bus_volume_db(ambience) + 20.0f) < 0.01f && server->get_bus_volume_db(effects) > -0.01f, "sound.a_slider_moves_its_own_bus");
    vivid_settings::save();
    vivid_settings::reset();
    check(std::abs(vivid_audio::get_volume(vivid_audio::AMBIENCE) - 0.25f) < 1e-4f, "sound.volume_survives_a_restart");
    vivid_audio::set_volume(vivid_audio::AMBIENCE, 0.0f);
    check(server->is_bus_mute(ambience), "sound.zero_is_silence");
    DirAccess::remove_absolute(ProjectSettings::get_singleton()->globalize_path(path));
    vivid_settings::set_path(saved_path);
    vivid_audio::setup();
}

} // namespace

int VividSelfTest::run() {
    g_failures = 0;
    g_checks = 0;
    test_history();
    test_edits_basic();
    test_edits_floor_revision();
    test_blocks();
    test_edits_serialize();
    test_edits_snapshot();
    test_edit_saving();
    test_edits_primitives();
    test_surface_nets_plane();
    test_surface_nets_bricks_match_full();
    test_surface_nets_skirts();
    test_ground_sampler();
    test_cut_models_agree();
    test_ground_seams();
    test_ground_steps();
    test_input_bindings();
    test_sound_mix();
    test_beam_optics();
    test_filter_scheme();
    test_enemy_path();
    test_marching_cubes_plane();
    test_landform_shares();
    test_landform_walls();
    test_weather_schedule();
    test_springs_soft();
    test_springs_hair();
    test_life();
    test_inertia();
    test_gaze();
    test_combat_strike();
    test_combat_balance();
    test_combat_moves();
    test_combat_body();
    test_combat_choice();
    test_combat_guard();
    test_hydrology();
    test_water_settles();
    test_water_open_way();
    test_water_bodies();
    vivid_log::write_fmt(g_failures ? vivid_log::LEVEL_ERROR : vivid_log::LEVEL_INFO,
                         "[TEST] done: %d checks, %d failed", g_checks, g_failures);
    return g_failures;
}

void VividSelfTest::_bind_methods() {
    ClassDB::bind_static_method("VividSelfTest", D_METHOD("run"), &VividSelfTest::run);
}

} // namespace godot

#endif // VIVID_VERBOSE
