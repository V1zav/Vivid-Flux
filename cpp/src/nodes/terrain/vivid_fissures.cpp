#include "vivid_fissures.h"

#include "vivid_debris.h"
#include "vivid_terrain_manager.h"

#include <algorithm>
#include <cmath>

using namespace godot;

void VividFissures::open(const VividBlow &p_blow) {
    const Vector3 normal = p_blow.basis.get_column(1);
    Vector3 down(0, -1, 0); // only for a blade that goes down: see the caller
    down -= normal * down.dot(normal);
    if (down.length_squared() < 1e-6f) return;
    down.normalize();
    const Vector3 along = normal.cross(down).normalized();
    const auto reach = [&](const Vector3 &d) {
        return std::abs(d.dot(p_blow.basis.get_column(0))) * p_blow.half.x + std::abs(d.dot(p_blow.basis.get_column(2))) * p_blow.half.y;
    };
    const float length = reach(along), deep = reach(down);
    const float from = p_blow.momentum.dot(along) >= 0.0f ? -1.0f : 1.0f; // the near end
    const float widest = std::clamp(0.05f * std::min(length, deep), 0.6f, 1.5f);
    const float deepest = std::clamp(0.45f * std::min(length, deep), 3.0f, MAX_DEPTH);
    // The crack wanders: its corners lie off the line by a metre or two.
    const int count = std::max(1, (int)std::lround(2.0f * length / STEP));
    std::vector<Vector3> corners;
    std::vector<bool> found;
    for (int i = 0; i <= count; i++) {
        const float s = 2.0f * (float)i / (float)count - 1.0f;
        const uint32_t n = ((uint32_t)i * 2654435761u) ^ (uint32_t)std::lround(p_blow.at.x * 7.0f + p_blow.at.z * 13.0f);
        const float off = ((float)((n >> 8) & 255) / 255.0f - 0.5f) * std::min(2.4f, 0.12f * length);
        const Vector3 p = p_blow.at + along * (length * s * -from * -1.0f) + normal * off;
        // Where the blade enters the ground, or nowhere.
        Vector3 hit = p;
        const auto above = [&](float far) { const Vector3 q = p + down * far; return q.y > manager->ground_height(q.x, q.z); };
        bool enters = false;
        if (above(-deep)) {
            const float step = std::max(2.0f, deep / 40.0f);
            float t = -deep;
            while (t < deep && above(t)) t += step;
            enters = t < deep;
            float lo = t - step, hi = t;
            for (int k = 0; k < 8; k++) { const float mid = 0.5f * (lo + hi); (above(mid) ? lo : hi) = mid; }
            hit = p + down * hi;
        }
        found.push_back(enters);
        corners.push_back(hit);
    }
    for (int i = 0; i < count; i++) {
        if (!found[(size_t)i] || !found[(size_t)i + 1]) continue;
        const Vector3 span = corners[(size_t)i + 1] - corners[(size_t)i];
        if (span.length() > 4.0f * STEP) continue; // over a cliff
        Stretch s;
        s.at = (corners[(size_t)i] + corners[(size_t)i + 1]) * 0.5f;
        // It follows the lie of the land; its walls stay in the blade.
        s.along = (span - down * span.dot(down)).normalized();
        if (s.along == Vector3()) continue;
        s.normal = down.cross(s.along).normalized();
        s.down = down;
        const float t = std::abs(2.0f * ((float)i + 0.5f) / (float)count - 1.0f), taper = 1.0f - 0.85f * t * t * t;
        s.half_length = 0.5f * (span - down * span.dot(down)).length() + 0.6f;
        s.half_width = widest * taper;
        s.depth = std::max(2.0f, deepest * taper) + 0.5f * std::abs(span.dot(down));
        s.wait = 2.0f * length * (float)i / (float)count / SPEED;
        s.cause = p_blow.cause;
        stretches.push_back(s);
    }
}

void VividFissures::forget(const std::vector<uint32_t> &p_causes) {
    stretches.erase(std::remove_if(stretches.begin(), stretches.end(), [&](const Stretch &s) { return std::binary_search(p_causes.begin(), p_causes.end(), s.cause); }), stretches.end());
}

void VividFissures::process(double delta) {
    if (stretches.empty()) return;
    beat += (float)delta;
    if (beat < BEAT) return;
    for (Stretch &s : stretches) s.wait -= beat;
    beat = 0.0f;
    for (size_t i = 0; i < stretches.size();) {
        const Stretch s = stretches[i];
        if (s.wait > 0.0f) { i++; continue; }
        stretches.erase(stretches.begin() + (ptrdiff_t)i);
        manager->deform_wedge(s.at, Vector3(s.half_length, s.half_width, s.depth), Basis(s.along, s.normal, -s.down), s.cause);
        manager->emit_signal("fissure_opened", s.at, s.along, s.normal, 2.0f * s.half_width, s.depth);
    }
}
