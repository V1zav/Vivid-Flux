#include "vivid_enemy_path.h"

#include <godot_cpp/core/math.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace godot {
namespace vivid_enemy_path {

namespace {

constexpr float HEADROOM = 1.6f;   // a neighbour cell may lie this much higher than the current one
constexpr float MAX_STEP = 2.6f;   // or this much lower: a 50 degree slope across the diagonal
constexpr float MAX_LEDGE = 1.2f;  // a vertical step enemies still hop over
constexpr float KNEE = 0.7f;       // height of the question "is the way between two cells open"
constexpr float SLOPE_COST = 0.5f; // extra metres of way per metre of height
constexpr float INF = std::numeric_limits<float>::infinity();

const auto CLOSER = [](const std::pair<float, int> &a, const std::pair<float, int> &b) { return a.first > b.first; };

} // namespace

Vector3 PathField::Grid::at(int p_cell, float p_height) const {
    const int c = SIZE / 2;
    return origin + x * ((p_cell % SIZE - c) * CELL) + z * ((p_cell / SIZE - c) * CELL) + y * p_height;
}

int PathField::Grid::cell_of(const Vector3 &p_at, float &r_height) const {
    const Vector3 d = p_at - origin;
    const int i = (int)std::lround(d.dot(x) / CELL) + SIZE / 2;
    const int j = (int)std::lround(d.dot(z) / CELL) + SIZE / 2;
    if (i < 0 || j < 0 || i >= SIZE || j >= SIZE) return -1;
    r_height = d.dot(y);
    return j * SIZE + i;
}

void PathField::begin(const Vector3 &p_feet, const Vector3 &p_up) {
    work.origin = p_feet;
    work.y = p_up;
    work.x = p_up.cross(std::abs(p_up.z) < 0.9f ? Vector3(0, 0, 1) : Vector3(1, 0, 0)).normalized();
    work.z = work.x.cross(p_up);
    const size_t n = (size_t)SIZE * SIZE;
    work.cost.assign(n, INF);
    work.height.assign(n, 0.0f);
    work.next.assign(n, -1);
    known.assign(n, 0);
    settled.assign(n, 0);
    const int centre = (int)n / 2;
    work.cost[centre] = 0.0f;
    work.next[centre] = centre;
    known[centre] = 1;
    heap.assign(1, { 0.0f, centre });
}

bool PathField::step(const World &p_world, int p_rays) {
    if (heap.empty()) return false;
    while (!heap.empty() && p_rays > 0) {
        std::pop_heap(heap.begin(), heap.end(), CLOSER);
        const int c = heap.back().second;
        heap.pop_back();
        if (settled[c]) continue;
        settled[c] = 1;
        const float hc = work.height[c];
        for (int k = 0; k < 9; k++) {
            const int dx = k % 3 - 1, dz = k / 3 - 1;
            const int i = c % SIZE + dx, j = c / SIZE + dz;
            if ((dx == 0 && dz == 0) || i < 0 || j < 0 || i >= SIZE || j >= SIZE) continue;
            const int n = j * SIZE + i;
            if (settled[n]) continue;
            if (!known[n]) {
                Vector3 ground;
                p_rays--;
                if (!p_world.floor(work.at(n, hc + HEADROOM), HEADROOM + MAX_STEP, ground)) continue;
                work.height[n] = (ground - work.origin).dot(work.y);
                known[n] = 1;
            }
            const float hn = work.height[n], rise = std::abs(hn - hc);
            const float cost = work.cost[c] + CELL * ((dx && dz) ? Math_SQRT2 : 1.0f) + rise * SLOPE_COST;
            if (rise > MAX_STEP || cost >= work.cost[n]) continue;
            // Same height difference, two cases: a slope is halfway up in the middle, a ledge is not.
            if (rise > MAX_LEDGE) {
                Vector3 mid;
                const float top = MAX(hn, hc);
                p_rays--;
                if (!p_world.floor((work.at(c, top) + work.at(n, top)) * 0.5f + work.y * 0.3f, rise + 0.6f, mid) ||
                    std::abs((mid - work.origin).dot(work.y) - 0.5f * (hn + hc)) > 0.35f * rise)
                    continue;
            }
            p_rays--;
            if (!p_world.open(work.at(c, hc + KNEE), work.at(n, hn + KNEE))) continue;
            work.cost[n] = cost;
            work.next[n] = c;
            heap.push_back({ cost, n });
            std::push_heap(heap.begin(), heap.end(), CLOSER);
        }
    }
    if (!heap.empty()) return false;
    std::swap(work, done);
    return true;
}

bool PathField::direction_at(const Vector3 &p_at, Vector3 &r_dir) const {
    if (done.next.empty()) return false;
    float h = 0.0f;
    const int c = done.cell_of(p_at, h);
    if (c < 0 || done.next[c] < 0 || std::abs(h - done.height[c]) > MAX_STEP) return false;
    const int to = done.next[c];
    if (to == c) return false; // in the player's own cell
    Vector3 d = done.at(to, 0.0f) - p_at;
    d -= done.y * d.dot(done.y);
    r_dir = d.normalized();
    return true;
}

Vector3 steer(const Vector3 &p_want, const Vector3 &p_apart, const Vector3 &p_last, const Vector3 &p_up,
              const std::function<bool(const Vector3 &p_dir)> &p_blocked) {
    constexpr int SLOTS = 12; // every 30 degrees, slot 0 is the wanted direction
    if (p_want.length_squared() < 1e-6f) return Vector3();
    const Vector3 want = p_want.normalized();
    struct Slot {
        float score;
        Vector3 dir;
    } slots[SLOTS];
    for (int i = 0; i < SLOTS; i++) {
        const Vector3 d = want.rotated(p_up, (float)Math_TAU * i / SLOTS);
        // The bonus for the last choice stops it from swinging between two equal ways round.
        slots[i] = { d.dot(want) + d.dot(p_apart) + 0.35f * d.dot(p_last), d };
    }
    std::sort(slots, slots + SLOTS, [](const Slot &a, const Slot &b) { return a.score > b.score; });
    for (const Slot &s : slots) {
        if (!p_blocked(s.dir)) return s.dir;
    }
    return Vector3();
}

} // namespace vivid_enemy_path
} // namespace godot
