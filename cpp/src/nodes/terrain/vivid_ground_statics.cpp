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

bool stands(float p_grip, float p_slope, float p_drop, float p_dist) {
    if (p_drop <= p_slope * p_dist) return true;
    // Culmann: H = 4c/g sin(b) cos(f) / (1 - cos(b - f)), b the slope of the face, f the angle of friction.
    const float face = std::sqrt(p_drop * p_drop + p_dist * p_dist), sin_b = p_drop / face, cos_b = p_dist / face;
    const float cos_f = 1.0f / std::sqrt(1.0f + p_slope * p_slope), sin_f = p_slope * cos_f;
    return p_drop * (1.0f - cos_b * cos_f - sin_b * sin_f) <= p_grip * sin_b * cos_f;
}

bool slump(SoilMap &r_soil, std::vector<int64_t> &r_open, int p_passes, const std::function<Soil(int, int)> &p_column) {
    // Eight ways and all columns at once: one after another, or four ways only, it runs down in ribs.
    static const int STEP[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
    struct Move { int64_t from, to; float amount; };
    std::vector<Move> moves;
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
        moves.clear();
        for (const int64_t key : r_open) {
            const int x = (int)(key >> 32), z = (int)(int32_t)(uint32_t)key;
            const Soil &from = cell(x, z);
            if (from.grip > 0.0f && from.top > from.hard + 0.02f)
                for (int k = 0; k < 8; k++)
                    for (const int far : { 1, 2, 4, 8, 16 }) {
                        const Soil toe = cell(x + STEP[k][0] * far, z + STEP[k][1] * far);
                        const float unit = k < 4 ? 1.0f : 1.41421356f, dist = unit * (float)far, drop = from.top - toe.top;
                        if (drop <= std::abs(from.natural - toe.natural) + 0.05f || stands(from.grip, from.slope, drop, dist)) continue;
                        // The wedge above the plane halfway between the face and the angle of friction.
                        const float steep = std::tan(0.5f * (std::atan2(drop, dist) + std::atan(from.slope)));
                        for (int i = 1; i <= 48; i++) {
                            const int wx = x + STEP[k][0] * (far - i), wz = z + STEP[k][1] * (far - i);
                            Soil &c = cell(wx, wz);
                            const float plane = std::max(c.hard, toe.top + unit * (float)i * steep);
                            if (plane >= c.top) { if (i > far) break; continue; }
                            if (plane >= c.whole - 0.02f) continue;
                            c.whole = plane;
                            wake(wx, wz);
                        }
                    }
            float over[8], all = 0.0f, most = 0.0f;
            for (int k = 0; k < 8; k++) {
                const Soil &to = cell(x + STEP[k][0], z + STEP[k][1]);
                const float far = k < 4 ? 1.0f : 1.41421356f;
                const float holds = std::max(from.slope * far, std::abs(from.natural - to.natural) + 0.05f);
                over[k] = std::max(0.0f, from.top - to.top - holds) / far;
                all += over[k];
                most = std::max(most, over[k]);
            }
            const float run = std::min(from.top - (from.grip > 0.0f ? std::max(from.hard, from.whole) : from.hard), 0.4f * most);
            if (run <= 0.02f) continue;
            for (int k = 0; k < 8; k++)
                if (over[k] > 0.0f) moves.push_back({ key, soil_key(x + STEP[k][0], z + STEP[k][1]), run * over[k] / all });
        }
        for (const Move &m : moves) {
            r_soil.at(m.from).top -= m.amount;
            r_soil.at(m.to).top += m.amount;
            for (const int64_t key : { m.from, m.to }) { // and what stood above it
                const int x = (int)(key >> 32), z = (int)(int32_t)(uint32_t)key;
                if (key == m.to) { wake(x, z); continue; }
                for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) wake(x + dx, z + dz);
            }
        }
        r_open.swap(next);
    }
    return !r_open.empty();
}

} // namespace vivid_statics
