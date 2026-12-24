#include "vivid_rewind.h"

#include "vivid_sparse_voxel_chunk.h"
#include "vivid_terrain_chunk.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <algorithm>
#include <cmath>
#include <set>

using namespace godot;

static bool has(const std::vector<uint32_t> &p_sorted, uint32_t p_id) { return std::binary_search(p_sorted.begin(), p_sorted.end(), p_id); }

std::vector<uint32_t> VividRewind::_blows_in(const Vector3 &p_centre, float p_radius, double p_after) const {
    std::vector<uint32_t> found;
    const float cs = (float)manager->chunk_size;
    for (int z = (int)std::floor((p_centre.z - p_radius) / cs); z <= (int)std::floor((p_centre.z + p_radius) / cs); z++)
        for (int x = (int)std::floor((p_centre.x - p_radius) / cs); x <= (int)std::floor((p_centre.x + p_radius) / cs); x++) {
            const std::shared_ptr<VividVoxelEdits> edits = manager->edits_of(Vector2i(x, z));
            if (!edits) continue;
            for (const VividVoxelEdits::Deed &d : edits->done_after(-1e30, p_centre, p_radius)) {
                const vivid_history::Blow *b = manager->blows.find(d.cause); // unknown: from before blows were counted, it stays
                if (b && ((double)d.time > p_after || b->start > p_after)) found.push_back(d.cause);
            }
        }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

std::vector<double> VividRewind::moments(const Vector3 &p_centre, float p_radius) const {
    if (stage != IDLE) return {};
    std::vector<uint32_t> ids = _blows_in(p_centre, p_radius, -1e30);
    manager->debris.involve(-1e30, p_centre, p_radius, ids);
    std::vector<double> out;
    for (const uint32_t id : ids) if (const vivid_history::Blow *b = manager->blows.find(id)) out.push_back(b->start - JUST_BEFORE);
    std::sort(out.begin(), out.end(), std::greater<double>());
    return out;
}

bool VividRewind::start(const Vector3 &p_centre, float p_radius, double p_time) {
    if (stage != IDLE || manager->is_editor_mode || manager->shutting_down.load() || manager->chunk_size <= 0) return false;
    p_time -= SAME_TICK;
    std::vector<uint32_t> any = _blows_in(p_centre, p_radius, p_time);
    if (!manager->debris.involve(p_time, p_centre, p_radius, any) && any.empty()) return false;
    centre = p_centre;
    radius = p_radius;
    to = p_time;
    stuck = 0.0;
    worst_ms = 0.0;
    stage = CALM;
    manager->debris.hold(true); // searches and shards already on their way arrive first
    return true;
}

void VividRewind::_plan() {
    from = manager->world_time;
    causes = _blows_in(centre, radius, to);
    manager->debris.involve(to, centre, radius, causes);
    whole.clear();
    std::set<std::pair<int, int>> chunks;
    const float cs = (float)manager->chunk_size, halo = VividSparseVoxelChunk::max_grid_halo_world(manager->chunk_size);
    for (const uint32_t id : causes) {
        const vivid_history::Blow *b = manager->blows.find(id);
        if (!b) continue;
        if (b->start > to) whole.push_back(id);
        if (b->lo.x > b->hi.x) continue;
        for (int z = (int)std::floor(((float)b->lo.y - halo) / cs); z <= (int)std::floor(((float)b->hi.y + halo) / cs); z++)
            for (int x = (int)std::floor(((float)b->lo.x - halo) / cs); x <= (int)std::floor(((float)b->hi.x + halo) / cs); x++)
                if (manager->persistence.has_voxel_edits(manager->seed, Vector2i(x, z))) chunks.insert({ x, z });
    }
    busy.clear();
    patches.clear();
    unread.clear();
    for (const auto &c : chunks) unread.push_back(Vector2i(c.first, c.second));
}

void VividRewind::_read() { // chunks far away may still be on the disk
    const uint64_t t0 = vivid_prof::now_usec();
    while (!unread.empty() && vivid_prof::now_usec() - t0 < READ_BUDGET_USEC) {
        Patch p;
        p.coords = unread.back();
        unread.pop_back();
        const std::shared_ptr<VividVoxelEdits> edits = manager->edits_of(p.coords);
        if (!edits) continue;
        for (const VividVoxelEdits::Deed &d : edits->done_after(-1e30))
            if (has(whole, d.cause) || ((double)d.time > to && has(causes, d.cause))) p.times.push_back(d.time);
        if (p.times.empty()) continue;
        std::sort(p.times.begin(), p.times.end(), std::greater<double>());
        p.times.erase(std::unique(p.times.begin(), p.times.end()), p.times.end());
        for (const double t : p.times) busy.push_back({ t - 0.1, t + 0.1 });
        patches.push_back(std::move(p));
    }
}

void VividRewind::_land(double p_head, bool p_last) {
    bool first = true;
    for (Patch &p : patches) {
        if (p.next >= p.times.size() || (!p_last && p.times[p.next] <= p_head)) continue;
        if (!first && !manager->share_left()) return;
        const VividTerrainChunk *chunk = manager->active_chunks.has(p.coords) ? manager->active_chunks[p.coords] : nullptr;
        const VividSparseVoxelChunk *sv = chunk ? chunk->sparse_voxel_chunk : nullptr;
        if (!p_last && sv && (int32_t)(sv->shown_edit_revision() - sv->asked_edit_revision) < 0) continue; // one mesh after another
        first = false;
        manager->_edit_chunk(p.coords, 1e9f, [&](VividVoxelEdits &r_edits, const VividEditBounds &) {
            VividEditBounds b = r_edits.undo(causes, p_head);
            if (p_last && !whole.empty()) {
                const VividEditBounds more = r_edits.undo(whole, -1e30);
                if (!b.valid) b = more;
                else if (more.valid) { b.min_voxel = b.min_voxel.min(more.min_voxel); b.max_voxel = b.max_voxel.max(more.max_voxel); }
            }
            if (b.valid) {
                p.lo = p.lo.min(Vector2i(b.min_voxel.x, b.min_voxel.z));
                p.hi = p.hi.max(Vector2i(b.max_voxel.x, b.max_voxel.z));
            }
            return b;
        });
        while (p.next < p.times.size() && (p_last || p.times[p.next] > p_head)) p.next++;
    }
}

void VividRewind::_finish() {
    manager->debris.end_back(to, causes);
    uint32_t left = 0; // the blow that goes on from here
    for (const uint32_t id : causes) {
        if (has(whole, id)) { manager->blows.forget(id); continue; }
        manager->blows.back_to(id, to);
        left = id;
    }
    if (left == 0) left = manager->blows.begin(manager->world_time);
    manager->debris.hold(false);
    if (manager->water) manager->water->end_back(to);
    // The land is as it was: what hung then hangs now, what was running down runs again.
    for (const Patch &p : patches) if (p.lo.x <= p.hi.x) manager->debris.request_check(p.lo, p.hi, VividBlow::of(left));
    VIVID_LOG("[REWIND] back by ", from - to, " s in ", elapsed, " s: ", (int)causes.size(), " blow(s), ", (int)patches.size(), " chunk(s); worst frame of it ", worst_ms, " ms");
    clear();
}

void VividRewind::clear() {
    if (stage != IDLE && manager) manager->debris.hold(false);
    stage = IDLE;
    patches.clear();
    unread.clear();
    busy.clear();
    causes.clear();
    whole.clear();
}

void VividRewind::process(double delta) {
    if (stage == IDLE || manager->shutting_down.load()) return;
    VIVID_PROF_SCOPE(DEBRIS);
    const uint64_t t0 = vivid_prof::now_usec();
    VividDebris &debris = manager->debris;
    switch (stage) {
        case CALM:
            stuck += delta;
            if (!debris.calm() && stuck < PATIENCE) return;
            _plan();
            stage = READ;
            [[fallthrough]];
        case READ: {
            _read();
            if (!unread.empty()) return;
            debris.begin_back(to, busy);
            pace = vivid_history::Pace(manager->world_time, to, busy);
            if (manager->water) {
                std::vector<Vector2i> chunks;
                for (const Patch &p : patches) chunks.push_back(p.coords);
                manager->water->begin_back(chunks);
            }
            elapsed = stuck = 0.0;
            stage = PLAY;
            break;
        }
        case PLAY:
        case LAND: {
            const bool last = stage == LAND;
            const double head = last ? to : pace.at(elapsed + delta);
            if (debris.show_back(head, to, stuck > PATIENCE)) { elapsed += delta; stuck = 0.0; }
            else stuck += delta;
            if (manager->water) manager->water->show_back(head);
            _land(head, last);
            debris.home_back([&](const Vector2i &p_lo, const Vector2i &p_hi) {
                const int cs = manager->chunk_size;
                return std::none_of(patches.begin(), patches.end(), [&](const Patch &p) {
                    return p.next < p.times.size() && p.times[p.next] > head - 1e-3 && p.coords.x * cs <= p_hi.x + 2 && (p.coords.x + 1) * cs >= p_lo.x - 2 && p.coords.y * cs <= p_hi.y + 2 && (p.coords.y + 1) * cs >= p_lo.y - 2;
                });
            });
            if (!last) { if (elapsed >= pace.lasts() && stuck == 0.0) stage = LAND; }
            else if (stuck == 0.0 && std::all_of(patches.begin(), patches.end(), [](const Patch &p) { return p.next >= p.times.size(); })) _finish();
            break;
        }
        default: break;
    }
    worst_ms = std::max(worst_ms, (double)(vivid_prof::now_usec() - t0) / 1000.0);
}
