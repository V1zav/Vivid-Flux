#include "vivid_debris.h"

#include "vivid_fissures.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/core/object.hpp>

#include <algorithm>
#include <cmath>

using namespace godot;

// HISTORY: the past of the pieces (vivid_debris.h, docs/tech/REWIND.md).

// ===== REMEMBERING =====

Transform3D VividDebris::_place_of(const Piece &p_piece, const RigidBody3D *p_body) { return p_piece.shape ? p_piece.block.at : p_body->get_global_transform(); }

void VividDebris::_born(Piece &p_piece, const Transform3D &p_at) {
    p_piece.life = next_life++;
    Life &l = lives[p_piece.life];
    l.cause = p_piece.cause;
    l.born = l.let_go = manager->world_time;
    l.solid = p_piece.solid;
    l.marks = p_piece.marks;
    l.spec = p_piece.spec;
    l.centre = p_piece.centre;
    l.unit_mass = p_piece.unit_mass;
    l.radius = p_piece.radius;
    l.track.stop(l.born, p_at);
}

void VividDebris::_stands(const Piece &p_piece, const RigidBody3D *p_body) {
    const auto l = lives.find(p_piece.life);
    if (l != lives.end() && !p_piece.returning) l->second.track.stop(manager->world_time, _place_of(p_piece, p_body));
}

void VividDebris::_over(const Piece &p_piece, const RigidBody3D *p_body) {
    const auto l = lives.find(p_piece.life);
    if (l == lives.end()) return;
    l->second.track.stop(manager->world_time, _place_of(p_piece, p_body));
    l->second.ended = manager->world_time;
}

VividDebris::Past VividDebris::past() const {
    Past p;
    p.lives = (int)lives.size();
    for (const auto &e : lives) {
        p.keys += e.second.track.key_count();
        p.track_bytes += e.second.track.bytes();
        if (e.second.ended < FOR_EVER && e.second.solid) p.solid_bytes += e.second.solid->d.size() * sizeof(float);
    }
    return p;
}

// Details go first, never the moments: a piece whose shape is forgotten is skipped, and its shards fly
// straight to where they were in it when it broke off. What left no shards is only a mark in the land.
void VividDebris::_forget_oldest() {
    Past now = past();
    while (now.solid_bytes + now.track_bytes > PAST_BYTES && !held) {
        auto oldest = lives.end();
        for (auto it = lives.begin(); it != lives.end(); ++it)
            if (it->second.ended < FOR_EVER && (oldest == lives.end() || it->second.ended < oldest->second.ended)) oldest = it;
        if (oldest == lives.end()) return; // the rest is in the world
        const Life gone = std::move(oldest->second);
        const uint32_t id = oldest->first;
        lives.erase(oldest);
        const size_t size = gone.solid ? gone.solid->d.size() * sizeof(float) : 0;
        now.solid_bytes -= std::min(now.solid_bytes, size);
        now.track_bytes -= std::min(now.track_bytes, gone.track.bytes());
        for (auto &e : lives) {
            Life &shard = e.second;
            if (shard.parent != id) continue;
            shard.parent = gone.parent;
            shard.born = gone.born;
            shard.track.before(gone.born, gone.track.at(gone.born) * Transform3D(Basis(), shard.centre - gone.centre));
        }
    }
}

// ===== GOING BACK =====

bool VividDebris::calm() {
    if (in_flight || !spawning.empty() || breaking.body_id != 0 || !shards.empty()) return false;
    for (const Piece &p : pieces) if (p.striking || p.stamping) return false;
    std::lock_guard<std::mutex> lock(result_mutex);
    return struck.empty() && stamped.empty();
}

bool VividDebris::involve(double p_time, const Vector3 &p_centre, float p_radius, std::vector<uint32_t> &r_causes) {
    struct Way { Life *life; Vector3 lo, hi; };
    std::vector<Way> open, taken;
    for (auto &e : lives) {
        Life &l = e.second;
        l.involved = false;
        if (l.ended <= p_time || (l.born <= p_time && l.ended >= FOR_EVER && !l.track.moved_after(p_time))) continue;
        Way w{ &l, Vector3(), Vector3() };
        l.track.reach(p_time, w.lo, w.hi);
        const Vector3 r(l.radius, l.radius, l.radius);
        w.lo -= r;
        w.hi += r;
        open.push_back(w);
    }
    std::sort(r_causes.begin(), r_causes.end());
    for (bool more = true; more;) {
        more = false;
        r_causes = manager->blows.with_followers(std::move(r_causes), p_time);
        for (size_t i = 0; i < open.size();) {
            const Way w = open[i];
            bool in = std::binary_search(r_causes.begin(), r_causes.end(), w.life->cause) || p_centre.clamp(w.lo, w.hi).distance_to(p_centre) <= p_radius;
            for (size_t k = 0; k < taken.size() && !in; k++) in = w.lo.x < taken[k].hi.x && w.hi.x > taken[k].lo.x && w.lo.y < taken[k].hi.y && w.hi.y > taken[k].lo.y && w.lo.z < taken[k].hi.z && w.hi.z > taken[k].lo.z;
            for (size_t k = 0; k < r_causes.size() && !in; k++) { // the ground may have gone from under it
                const vivid_history::Blow *b = manager->blows.find(r_causes[k]);
                in = b && b->last > p_time && (float)b->lo.x <= w.hi.x && (float)b->hi.x >= w.lo.x && (float)b->lo.y <= w.hi.z && (float)b->hi.y >= w.lo.z;
            }
            if (!in) { i++; continue; }
            if (w.life->cause && !std::binary_search(r_causes.begin(), r_causes.end(), w.life->cause))
                r_causes.insert(std::upper_bound(r_causes.begin(), r_causes.end(), w.life->cause), w.life->cause);
            w.life->involved = true;
            taken.push_back(w);
            open[i] = open.back();
            open.pop_back();
            more = true;
        }
    }
    return !taken.empty();
}

// Out of the hands of physics: from here on only show_back moves it.
void VividDebris::_start_back(Piece &p, RigidBody3D *p_body) {
    p.returning = p.merging = true;
    p.home = p.released = p.settled = p.striking = p.stamping = p.unsure = p.lay = false;
    p.handled = true;
    p.stir = 0.0f;
    p.slack = Vector3();
    p.hits.clear();
    p.blows.clear();
    p.props.clear();
    p.block.v = p.block.w = Vector3();
    if (p.shape) p_body->set_freeze_mode(RigidBody3D::FREEZE_MODE_STATIC);
    else p_body->set_freeze_enabled(true);
    p_body->set_constant_force(Vector3());
    p_body->set_collision_layer(vivid_layers::NONE);
    p_body->set_collision_mask(vivid_layers::NONE);
    if (MeshInstance3D *look = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(p.look_id))) look->set_transform(Transform3D());
}

void VividDebris::begin_back(double p_time, std::vector<std::pair<double, double>> &r_busy) {
    for (Piece &p : pieces) {
        const auto l = lives.find(p.life);
        RigidBody3D *body = Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (l == lives.end() || !l->second.involved || !body || body->is_queued_for_deletion()) continue;
        if (l->second.ended >= FOR_EVER) l->second.track.stop(manager->world_time, _place_of(p, body));
        _start_back(p, body);
    }
    for (auto &e : lives) {
        Life &l = e.second;
        if (!l.involved) continue;
        l.asked = false;
        l.track.moving(p_time, r_busy);
        for (const double t : { l.born, l.ended }) if (t > p_time && t < FOR_EVER) r_busy.push_back({ t - 0.05, t + 0.05 });
    }
}

struct VividDebris::RebuildTask {
    uint64_t manager_id = 0;
    Ref<VividBiomeData> biome;
    float sharpness = 0.6f;
    uint32_t life = 0;
    bool look_only = false; // it breaks off later than the moment we go to: nothing will ever touch it
    Built piece;
};

void VividDebris::_rebuild(void *p_userdata) {
    std::unique_ptr<RebuildTask, void (*)(RebuildTask *)> t(static_cast<RebuildTask *>(p_userdata), [](RebuildTask *p) { memdelete(p); });
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (!mgr) return; // only after the barrier drained; see _voxelize_chunk_task
    if (!mgr->shutting_down.load()) _finish_piece(t->biome.ptr(), t->sharpness, t->piece, t->look_only);
    {
        std::lock_guard<std::mutex> lock(mgr->debris.result_mutex);
        mgr->debris.result_rebuilt.push_back({ t->life, std::move(t->piece) });
    }
    t.reset(); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

bool VividDebris::show_back(double p_head, double p_time, bool p_hurry) {
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        for (auto &r : result_rebuilt) {
            rebuilding--;
            if (lives.count(r.first)) rebuilt[r.first] = std::move(r.second);
        }
        result_rebuilt.clear();
    }
    // Pieces that are no more, in the order they are needed again.
    std::vector<std::pair<double, uint32_t>> wanted;
    std::unordered_map<uint32_t, Piece *> bodies;
    for (Piece &p : pieces) if (p.returning) bodies[p.life] = &p;
    for (const auto &e : lives) if (e.second.involved && e.second.ended > p_time && e.second.ended < FOR_EVER && !bodies.count(e.first)) wanted.push_back({ e.second.ended, e.first });
    std::sort(wanted.begin(), wanted.end(), std::greater<std::pair<double, uint32_t>>());
    bool ready = true;
    for (const auto &w : wanted) {
        Life &l = lives[w.second];
        if (!l.asked && rebuilding < 6 && rebuilt.size() < 24) {
            l.asked = true;
            RebuildTask *t = memnew(RebuildTask);
            t->manager_id = manager->get_instance_id();
            t->biome = manager->biome_data;
            t->sharpness = manager->surface_nets_sharpness;
            t->life = w.second;
            t->look_only = l.born > p_time;
            t->piece.solid = l.solid;
            t->piece.marks = l.marks;
            t->piece.spec = l.spec;
            t->piece.unit_mass = l.unit_mass;
            t->piece.cause = l.cause;
            rebuilding++;
            manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
            WorkerThreadPool::get_singleton()->add_native_task(&VividDebris::_rebuild, t);
        }
        if (w.first > p_head && !rebuilt.count(w.second)) {
            if (p_hurry) l.involved = false; // go on without it
            else ready = false;
        }
    }
    if (!ready) return false;
    const uint64_t t0 = vivid_prof::now_usec();
    for (const auto &w : wanted) {
        if (w.first <= p_head || !lives[w.second].involved) continue;
        if (vivid_prof::now_usec() - t0 > SPAWN_BUDGET_USEC) return false; // the rest in the next frame
        Built &made = rebuilt[w.second];
        Life &l = lives[w.second];
        if (made.vertices.size() == 0) l.involved = false;
        else {
            Piece *p = _place(_make(made), l.track.at(p_head), w.second);
            p->radius = l.radius;
            p->cut = true;
            _start_back(*p, Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p->body_id)));
            l.ended = FOR_EVER;
        }
        rebuilt.erase(w.second);
    }
    for (size_t i = 0; i < pieces.size();) {
        Piece &p = pieces[i];
        const auto e = p.returning ? lives.find(p.life) : lives.end();
        RigidBody3D *body = e == lives.end() ? nullptr : Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body) { i++; continue; }
        Life &l = e->second;
        if (l.ended > p_head) l.ended = FOR_EVER; // it had merged and its body was still there
        if (l.born > p_head && l.parent != 0 && lives.count(l.parent)) { // whole again
            body->hide();
            body->queue_free();
            lives.erase(e);
            pieces.erase(pieces.begin() + (ptrdiff_t)i);
            continue;
        }
        p.home = l.born > p_head;
        const Transform3D at = l.track.at(MAX(p_head, l.born));
        p.block.at = p.before = p.now = at;
        body->set_global_transform(at);
        i++;
    }
    return true;
}

void VividDebris::home_back(const std::function<bool(const Vector2i &, const Vector2i &)> &p_whole) {
    for (Piece &p : pieces) {
        if (!p.returning || !p.home) continue;
        const Vector2i lo(p.solid->ox, p.solid->oz), hi(p.solid->ox + p.solid->sx - 1, p.solid->oz + p.solid->sx - 1);
        if (!p_whole(lo, hi)) continue;
        std::vector<Vector2i> columns;
        for (int z = lo.y; z <= hi.y; z += 4) for (int x = lo.x; x <= hi.x; x += 4) columns.push_back(Vector2i(x, z));
        columns.push_back(hi);
        columns.push_back(Vector2i(lo.x, hi.y));
        columns.push_back(Vector2i(hi.x, lo.y));
        _wait_for_chunks(p, columns);
        p.cut = p.grounded = true;
        p.returning = false; // still `merging`: process() takes the body away once the land shows it
        lives.erase(p.life);
        p.life = 0;
    }
}

void VividDebris::end_back(double p_time, const std::vector<uint32_t> &p_causes) {
    const auto undone = [&](uint32_t p_cause) { return std::binary_search(p_causes.begin(), p_causes.end(), p_cause); };
    for (Piece &p : pieces) {
        const auto e = p.returning ? lives.find(p.life) : lives.end();
        RigidBody3D *body = e == lives.end() ? nullptr : Object::cast_to<RigidBody3D>(ObjectDB::get_instance(p.body_id));
        if (!body) continue;
        Life &l = e->second;
        // From that moment on physics decides again: the same start, not the same flight.
        const Transform3D at = l.track.at(p_time);
        const double when = MAX(p_time, l.let_go + 0.05);
        p.drive = l.track.speed(when);
        p.spin = l.track.spin(when);
        p.lay = p_time >= l.let_go && p.drive.length() < 0.05f && p.spin.length() < 0.05f;
        l.track.cut(p_time, manager->world_time);
        p.returning = p.merging = p.home = p.grounded = p.buried = p.fell = p.no_merge = p.lost = false;
        p.merge_tries = 0;
        p.cut = true;
        p.age = p.still = p.restless = p.anchored = 0.0f;
        p.speed = p.peak = p.drive.length();
        p.anchor = p.before = p.now = p.block.at = at;
        p.block.crushed = 0.0f;
        p.block.land.clear();
        p.block.other.clear();
        body->set_global_transform(at);
        body->force_update_transform();
        body->set_collision_layer(vivid_layers::DEBRIS);
        body->set_collision_mask(p.mask);
        const int cs = manager->chunk_size;
        std::vector<Vector2i> under;
        for (int z = (int)std::floor((at.origin.z - p.radius) / cs); z <= (int)std::floor((at.origin.z + p.radius) / cs); z++)
            for (int x = (int)std::floor((at.origin.x - p.radius) / cs); x <= (int)std::floor((at.origin.x + p.radius) / cs); x++) under.push_back(Vector2i(x * cs, z * cs));
        _wait_for_chunks(p, under);
    }
    ground_timer = 0.0f;
    // What was still to come of these blows is worked out anew.
    for (auto &step : slides) step.erase(std::remove_if(step.begin(), step.end(), [&](const VividVoxelEdits::Layer &s) { return undone(s.cause); }), step.end());
    slides.erase(std::remove_if(slides.begin(), slides.end(), [](const auto &s) { return s.empty(); }), slides.end());
    pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const Region &r) { return undone(r.blow.cause); }), pending.end());
    manager->fissures.forget(p_causes);
    for (auto e = lives.begin(); e != lives.end();) { // broke off later and are gone since: they never were
        Life &l = e->second;
        if (l.involved && l.born > p_time) e = lives.erase(e);
        else { l.involved = false; ++e; }
    }
    rebuilt.clear();
}
