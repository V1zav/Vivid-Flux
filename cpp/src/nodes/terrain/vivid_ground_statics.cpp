#include "vivid_ground_statics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace vivid_statics {

namespace {
constexpr float ARM = 0.85f;     // metres per step from slab to slab: ways are counted along the lattice
constexpr float RIND = 0.4f;     // of a joint's thickness that does not count: the edge is cracked
constexpr int MAX_ROUNDS = 40;   // of a collapse
} // namespace

std::vector<int> broken_parts(const std::vector<Slab> &p_slabs, std::vector<Joint> &r_joints, const std::function<bool()> &p_stop) {
    const size_t count = p_slabs.size();
    std::vector<int> part(count, -1);
    if (count == 0) return part;

    std::vector<std::vector<int>> at(count); // joints of a slab
    for (size_t j = 0; j < r_joints.size(); j++) {
        at[(size_t)r_joints[j].a].push_back((int)j);
        if (r_joints[j].b >= 0) at[(size_t)r_joints[j].b].push_back((int)j);
    }
    const auto other = [&](const Joint &j, int from) { return j.a == from ? j.b : j.a; };

    // Slabs that hang together: each such cluster collapses on its own.
    std::vector<int> cluster(count, -1);
    int clusters = 0;
    std::vector<int> open;
    for (size_t i = 0; i < count; i++) {
        if (cluster[i] >= 0) continue;
        cluster[i] = clusters;
        open.assign(1, (int)i);
        while (!open.empty()) {
            const int s = open.back();
            open.pop_back();
            for (const int j : at[(size_t)s]) {
                const int o = other(r_joints[(size_t)j], s);
                if (o < 0 || cluster[(size_t)o] >= 0) continue;
                cluster[(size_t)o] = clusters;
                open.push_back(o);
            }
        }
        clusters++;
    }

    std::vector<int> far(count), order;
    std::vector<float> force(count), moment(count), load(r_joints.size()), worst((size_t)clusters);
    const auto measure = [&]() { // steps to the nearest support
        std::fill(far.begin(), far.end(), -1);
        order.clear();
        for (size_t i = 0; i < count; i++) if (p_slabs[i].rests) { far[i] = 0; order.push_back((int)i); }
        const size_t resting = order.size();
        for (size_t i = 0; i < count; i++) {
            if (far[i] >= 0) continue;
            if (std::any_of(at[i].begin(), at[i].end(), [&](int j) { return r_joints[(size_t)j].b < 0 && !r_joints[(size_t)j].cut; })) { far[i] = 1; order.push_back((int)i); }
        }
        // Those that rest come first, then the ones held by a side: already in order of distance.
        (void)resting;
        for (size_t k = 0; k < order.size(); k++) {
            const int s = order[k];
            for (const int j : at[(size_t)s]) {
                const Joint &q = r_joints[(size_t)j];
                const int o = other(q, s);
                if (q.cut || o < 0 || far[(size_t)o] >= 0) continue;
                far[(size_t)o] = far[(size_t)s] + 1;
                order.push_back(o);
            }
        }
    };
    for (int round = 0; round < MAX_ROUNDS && !p_stop(); round++) {
        measure();
        for (size_t i = 0; i < count; i++) { force[i] = p_slabs[i].weight; moment[i] = 0.0f; }
        std::fill(load.begin(), load.end(), 0.0f);
        std::fill(worst.begin(), worst.end(), 0.0f);
        for (size_t k = order.size(); k-- > 0;) { // from the far end inwards
            const int s = order[k];
            if (p_slabs[(size_t)s].rests) continue;
            const auto closer = [&](const Joint &q) {
                const int o = other(q, s);
                return !q.cut && (o < 0 || far[(size_t)o] < far[(size_t)s]);
            };
            float all = 0.0f; // joints share by stiffness
            for (const int j : at[(size_t)s]) if (closer(r_joints[(size_t)j])) all += r_joints[(size_t)j].thick * r_joints[(size_t)j].thick;
            if (all <= 0.0f) continue;
            for (const int j : at[(size_t)s]) {
                const Joint &q = r_joints[(size_t)j];
                if (!closer(q)) continue;
                const float share = q.thick * q.thick / all, thick = std::max(0.3f, q.thick - RIND);
                const float f = force[(size_t)s] * share, m = (moment[(size_t)s] + force[(size_t)s] * ARM) * share;
                load[(size_t)j] = (6.0f * m / (thick * thick) + f / thick) / std::max(q.strength, 1.0f);
                float &most = worst[(size_t)cluster[(size_t)s]];
                most = std::max(most, load[(size_t)j]);
                const int o = other(q, s);
                if (o >= 0) { force[(size_t)o] += f; moment[(size_t)o] += m; }
            }
        }
        bool gave = false;
        for (size_t j = 0; j < r_joints.size(); j++) {
            const float limit = std::max(1.0f, 0.75f * worst[(size_t)cluster[(size_t)r_joints[j].a]]);
            if (r_joints[j].cut || load[j] <= limit) continue;
            r_joints[j].cut = gave = true;
        }
        if (!gave) break;
    }
    measure();
    int parts = 0;
    for (size_t i = 0; i < count; i++) {
        if (far[i] >= 0 || part[i] >= 0) continue;
        part[i] = parts;
        open.assign(1, (int)i);
        while (!open.empty()) {
            const int s = open.back();
            open.pop_back();
            for (const int j : at[(size_t)s]) {
                const int o = other(r_joints[(size_t)j], s);
                if (r_joints[(size_t)j].cut || o < 0 || part[(size_t)o] >= 0) continue;
                part[(size_t)o] = parts;
                open.push_back(o);
            }
        }
        parts++;
    }
    return part;
}

bool slump(SoilMap &r_soil, std::vector<int64_t> &r_open, int p_passes, const std::function<Soil(int, int)> &p_column) {
    static const int STEP[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    const auto cell = [&](int x, int z) -> Soil & {
        const auto at = r_soil.find(soil_key(x, z));
        if (at != r_soil.end()) return at->second;
        Soil s = p_column(x, z);
        s.was = s.top;
        return r_soil.emplace(soil_key(x, z), s).first->second;
    };
    std::vector<int64_t> next;
    std::unordered_map<int64_t, char> queued;
    for (int pass = 0; pass < p_passes && !r_open.empty(); pass++) {
        next.clear();
        queued.clear();
        const auto wake = [&](int x, int z) { if (queued.emplace(soil_key(x, z), 1).second) next.push_back(soil_key(x, z)); };
        for (const int64_t key : r_open) {
            const int x = (int)(key >> 32), z = (int)(int32_t)(uint32_t)key;
            cell(x, z);
            for (const auto &s : STEP) cell(x + s[0], z + s[1]); // all there before a reference is held
            Soil &from = r_soil.at(key);
            bool moved = false;
            for (const auto &s : STEP) {
                Soil &to = r_soil.at(soil_key(x + s[0], z + s[1]));
                const float holds = std::max(from.slope, std::abs(from.natural - to.natural) + 0.05f);
                const float move = std::min(from.top - from.hard, 0.25f * (from.top - to.top - holds));
                if (move <= 0.02f) continue;
                from.top -= move;
                to.top += move;
                moved = true;
                wake(x + s[0], z + s[1]);
            }
            if (!moved) continue;
            wake(x, z);
            for (const auto &s : STEP) wake(x + s[0], z + s[1]); // what stood above it
        }
        r_open.swap(next);
    }
    return !r_open.empty();
}

} // namespace vivid_statics
