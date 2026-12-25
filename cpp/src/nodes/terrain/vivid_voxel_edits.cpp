#include "vivid_voxel_edits.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <set>

using namespace godot;

namespace {

// Signed distance to a sphere: negative inside. Carving with min() therefore drives density
// negative (air) inside and leaves it untouched well outside.
inline float sdf_sphere(const Vector3 &p, const Vector3 &centre, float radius) {
    return (p - centre).length() - radius;
}

// Signed distance to an axis-aligned box. The max() of the per-axis distances is what produces
// flat faces and a hard edge where two faces meet — the geometric feature the QEF snap needs in
// order to render a cut as a chiselled facet instead of a rounded gouge.
// p_local is the sample already expressed in the box's own frame (centre at origin).
inline float sdf_box_local(const Vector3 &p_local, const Vector3 &half) {
    const Vector3 d(std::abs(p_local.x) - half.x,
                    std::abs(p_local.y) - half.y,
                    std::abs(p_local.z) - half.z);
    const Vector3 outside(std::max(d.x, 0.0f), std::max(d.y, 0.0f), std::max(d.z, 0.0f));
    const float inside = std::min(std::max(d.x, std::max(d.y, d.z)), 0.0f);
    return outside.length() + inside;
}

// One lattice cell of padding so the brush's own gradient is representable at the rim: the
// mesher differences neighbouring samples, and a cut that stops exactly at the last written
// sample has no outside value to difference against.
constexpr int EDIT_PADDING = 1;

// Narrows a brush's footprint to the region a caller can actually use. Returns false when the
// intersection is empty, in which case there is nothing to write and nothing to dirty.
inline bool clip_to(VividEditBounds &b, const VividEditBounds &clip) {
    if (!b.valid) return false;
    if (!clip.valid) return true;
    if (clip.min_voxel.x > b.min_voxel.x) b.min_voxel.x = clip.min_voxel.x;
    if (clip.min_voxel.y > b.min_voxel.y) b.min_voxel.y = clip.min_voxel.y;
    if (clip.min_voxel.z > b.min_voxel.z) b.min_voxel.z = clip.min_voxel.z;
    if (clip.max_voxel.x < b.max_voxel.x) b.max_voxel.x = clip.max_voxel.x;
    if (clip.max_voxel.y < b.max_voxel.y) b.max_voxel.y = clip.max_voxel.y;
    if (clip.max_voxel.z < b.max_voxel.z) b.max_voxel.z = clip.max_voxel.z;
    b.valid = b.min_voxel.x <= b.max_voxel.x &&
              b.min_voxel.y <= b.max_voxel.y &&
              b.min_voxel.z <= b.max_voxel.z;
    return b.valid;
}

} // namespace

namespace {
// Vertical line (x, *, z) against a primitive: the [lo, hi] range of y inside it. false if the
// line misses. Box: slab test in the box's local frame.
bool column_span(const Vector3 &c, const Vector3 &half, uint32_t shape, const Basis &inv,
                 float x, float z, float &lo, float &hi) {
    if (shape == 0) { // sphere
        const float dx = x - c.x, dz = z - c.z;
        const float r2 = half.x * half.x - dx * dx - dz * dz;
        if (r2 < 0.0f) return false;
        const float s = std::sqrt(r2);
        lo = c.y - s;
        hi = c.y + s;
        return true;
    }
    if (shape == 2) { // cone: half.x = slope, half.y = height, c = apex
        const float dx = x - c.x, dz = z - c.z;
        lo = c.y + std::sqrt(dx * dx + dz * dz) * half.x;
        hi = c.y + half.y;
        return lo < hi;
    }
    // local(t) = a + t*d for world point (x, t, z)
    const Vector3 a = inv.xform(Vector3(x - c.x, -c.y, z - c.z));
    const Vector3 d = inv.xform(Vector3(0.0f, 1.0f, 0.0f));
    float t0 = -1e30f, t1 = 1e30f;
    for (int i = 0; i < 3; i++) {
        if (std::abs(d[i]) < 1e-8f) {
            if (std::abs(a[i]) > half[i]) return false;
            continue;
        }
        float ta = (-half[i] - a[i]) / d[i];
        float tb = (half[i] - a[i]) / d[i];
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1) return false;
    }
    lo = t0;
    hi = t1;
    return true;
}
} // namespace

VividVoxelEdits::Overrides &VividVoxelEdits::for_write(std::shared_ptr<Overrides> &r_samples) {
    if (r_samples.use_count() > 1) r_samples = std::make_shared<Overrides>(*r_samples);
    return *r_samples;
}

void VividVoxelEdits::carve_into(Overrides &r_samples, const Primitive &p_brush, const std::unordered_set<int64_t> *p_only) {
    const VividEditBounds &b = p_brush.bounds;
    for (int z = b.min_voxel.z; z <= b.max_voxel.z; z++)
        for (int y = b.min_voxel.y; y <= b.max_voxel.y; y++)
            for (int x = b.min_voxel.x; x <= b.max_voxel.x; x++) {
                const int64_t key = pack(x, y, z);
                if (p_only && !p_only->count(key)) continue;
                const float v = p_brush.cut(Vector3((float)x, (float)y, (float)z));
                const auto at = r_samples.emplace(key, v);
                if (!at.second && v < at.first->second) at.first->second = v; // the deeper cut wins
            }
}

VividEditBounds VividVoxelEdits::sphere_bounds(const Vector3 &p_center, float p_radius) {
    VividEditBounds b;
    if (p_radius <= 0.0f) return b;

    b.min_voxel = Vector3i((int)std::floor(p_center.x - p_radius) - EDIT_PADDING,
                           (int)std::floor(p_center.y - p_radius) - EDIT_PADDING,
                           (int)std::floor(p_center.z - p_radius) - EDIT_PADDING);
    b.max_voxel = Vector3i((int)std::ceil(p_center.x + p_radius) + EDIT_PADDING,
                           (int)std::ceil(p_center.y + p_radius) + EDIT_PADDING,
                           (int)std::ceil(p_center.z + p_radius) + EDIT_PADDING);
    b.valid = true;
    return b;
}

VividEditBounds VividVoxelEdits::carve_sphere(const Vector3 &p_center, float p_radius,
                                             const VividEditBounds &p_clip, double p_time, uint32_t p_cause) {
    VividEditBounds b = sphere_bounds(p_center, p_radius);
    if (!clip_to(b, p_clip)) return b;

    Primitive prim;
    prim.shape = PRIM_SPHERE;
    prim.center = p_center;
    prim.half = Vector3(p_radius, p_radius, p_radius);
    prim.bounds = b;
    prim.time = p_time;
    prim.cause = p_cause;
    std::lock_guard<std::mutex> lock(mutex);
    add_primitive(prim);
    return b;
}

VividEditBounds VividVoxelEdits::box_bounds(const Vector3 &p_center, const Vector3 &p_half_extents,
                                           const Basis &p_basis) {
    VividEditBounds b;
    if (p_half_extents.x <= 0.0f || p_half_extents.y <= 0.0f || p_half_extents.z <= 0.0f) return b;

    // World AABB of an ORIENTED box: the extent along each world axis is the sum of the
    // absolute projections of the three half-extent vectors onto that axis. Standard result;
    // using the un-rotated extents here would under-cover a rotated slab and leave its corners
    // unwritten.
    const Vector3 e(
        std::abs(p_basis[0][0]) * p_half_extents.x + std::abs(p_basis[0][1]) * p_half_extents.y + std::abs(p_basis[0][2]) * p_half_extents.z,
        std::abs(p_basis[1][0]) * p_half_extents.x + std::abs(p_basis[1][1]) * p_half_extents.y + std::abs(p_basis[1][2]) * p_half_extents.z,
        std::abs(p_basis[2][0]) * p_half_extents.x + std::abs(p_basis[2][1]) * p_half_extents.y + std::abs(p_basis[2][2]) * p_half_extents.z);

    b.min_voxel = Vector3i((int)std::floor(p_center.x - e.x) - EDIT_PADDING,
                           (int)std::floor(p_center.y - e.y) - EDIT_PADDING,
                           (int)std::floor(p_center.z - e.z) - EDIT_PADDING);
    b.max_voxel = Vector3i((int)std::ceil(p_center.x + e.x) + EDIT_PADDING,
                           (int)std::ceil(p_center.y + e.y) + EDIT_PADDING,
                           (int)std::ceil(p_center.z + e.z) + EDIT_PADDING);
    b.valid = true;
    return b;
}

VividEditBounds VividVoxelEdits::carve_box(const Vector3 &p_center, const Vector3 &p_half_extents,
                                          const Basis &p_basis, const VividEditBounds &p_clip,
                                          double p_time, uint32_t p_cause) {
    VividEditBounds b = box_bounds(p_center, p_half_extents, p_basis);
    if (!clip_to(b, p_clip)) return b;

    Primitive prim;
    prim.shape = PRIM_BOX;
    prim.center = p_center;
    prim.half = p_half_extents;
    prim.basis = p_basis;
    prim.inv_basis = p_basis.inverse();
    prim.bounds = b;
    prim.time = p_time;
    prim.cause = p_cause;
    std::lock_guard<std::mutex> lock(mutex);
    add_primitive(prim);
    return b;
}

// ===== FISSURE =====

VividEditBounds VividVoxelEdits::wedge_bounds(const Vector3 &p_center, const Vector3 &p_half, const Basis &p_basis) {
    return box_bounds(p_center, Vector3(p_half.x, std::max(p_half.y, WEDGE_TIP), p_half.z), p_basis);
}

VividEditBounds VividVoxelEdits::carve_wedge(const Vector3 &p_center, const Vector3 &p_half, const Basis &p_basis,
                                            const VividEditBounds &p_clip, double p_time, uint32_t p_cause) {
    VividEditBounds b = wedge_bounds(p_center, p_half, p_basis);
    if (!clip_to(b, p_clip)) return b;
    Primitive prim;
    prim.shape = PRIM_WEDGE;
    prim.center = p_center;
    prim.half = Vector3(p_half.x, std::max(p_half.y, WEDGE_TIP), p_half.z);
    prim.basis = p_basis;
    prim.inv_basis = p_basis.inverse();
    prim.bounds = b;
    prim.time = p_time;
    prim.cause = p_cause;
    std::lock_guard<std::mutex> lock(mutex);
    add_primitive(prim);
    return b;
}

bool VividVoxelEdits::Primitive::span(float x, float z, float &lo, float &hi) const {
    if (!column_span(center, half, shape, inv_basis, x, z, lo, hi)) return false;
    if (shape != PRIM_WEDGE) return true;
    // The box round it, narrowed to where it really is: one unbroken stretch in any column.
    const auto in = [&](float y) { return sdf(Vector3(x, y, z)) <= 0.0f; };
    const float a0 = lo, b0 = hi, step = 0.25f;
    float a = lo, b = hi;
    while (a <= b && !in(a)) a += step;
    if (a > b) return false;
    while (b > a && !in(b)) b -= step;
    for (int k = 0; k < 2; k++) { // the ends to a centimetre
        float out = k == 0 ? std::max(a0, a - step) : std::min(b0, b + step), inside = k == 0 ? a : b;
        if (in(out)) inside = out;
        for (int i = 0; i < 5 && out != inside; i++) { const float m = 0.5f * (out + inside); (in(m) ? inside : out) = m; }
        (k == 0 ? lo : hi) = inside;
    }
    return true;
}

// ===== BLADE =====

VividEditBounds VividVoxelEdits::blade_bounds(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis) {
    return box_bounds(p_center, Vector3(p_half.x, 1.0f, p_half.y), p_basis);
}

VividEditBounds VividVoxelEdits::part(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis,
                                      const VividEditBounds &p_clip, double p_time, uint32_t p_cause) {
    VividEditBounds b = blade_bounds(p_center, p_half, p_basis);
    if (!clip_to(b, p_clip)) return b;
    Primitive prim;
    prim.shape = PRIM_BLADE;
    prim.center = p_center;
    prim.half = Vector3(p_half.x, 0.0f, p_half.y);
    prim.basis = p_basis;
    prim.inv_basis = p_basis.inverse();
    prim.bounds = b;
    prim.time = p_time;
    prim.cause = p_cause;
    std::lock_guard<std::mutex> lock(mutex);
    add_primitive(prim);
    return b;
}

std::vector<VividVoxelEdits::Blade> VividVoxelEdits::blades() const {
    std::vector<Blade> out;
    std::lock_guard<std::mutex> lock(mutex);
    for (const Primitive &q : prims) if (q.shape == PRIM_BLADE) out.push_back(q.blade());
    return out;
}

void VividVoxelEdits::Blade::flatten(float *p_density, int p_size_xz, int p_size_y, const Vector3 &p_origin, float p_scale) const {
    const float near = 2.5f * p_scale; // as far as a normal looks
    const Vector3 e = along.abs() * reach_along + across.abs() * reach_across + Vector3(near, near, near);
    const auto index = [&](float w, float o) { return (w - o) / p_scale; };
    const int x0 = std::max(0, (int)std::ceil(index(center.x - e.x, p_origin.x))), x1 = std::min(p_size_xz - 1, (int)std::floor(index(center.x + e.x, p_origin.x)));
    const int z0 = std::max(0, (int)std::ceil(index(center.z - e.z, p_origin.z))), z1 = std::min(p_size_xz - 1, (int)std::floor(index(center.z + e.z, p_origin.z)));
    const float low = std::max(p_origin.y, center.y - e.y), high = std::min(p_origin.y + (float)(p_size_y - 1), center.y + e.y);
    for (int gz = z0; gz <= z1; gz++) {
        for (int gx = x0; gx <= x1; gx++) {
            Vector3 p(p_origin.x + (float)gx * p_scale, center.y, p_origin.z + (float)gz * p_scale);
            const float level = side(p); // at the height of the centre
            float lo = low, hi = high;
            if (std::abs(normal.y) > 1e-4f) {
                const float a = center.y + (-near - level) / normal.y, b = center.y + (near - level) / normal.y;
                lo = std::max(lo, std::min(a, b));
                hi = std::min(hi, std::max(a, b));
            } else if (std::abs(level) > near) continue;
            for (int gy = (int)std::ceil(lo - p_origin.y); gy <= (int)std::floor(hi - p_origin.y); gy++) {
                p.y = p_origin.y + (float)gy;
                const float far = side(p);
                const Vector3 foot = p - normal * far;
                if (!covers(foot)) continue;
                // A step beyond the plane: far enough that rounding cannot bring it back.
                const Vector3 over = foot - normal * ((far >= 0.0f ? 1.0f : -1.0f) * p_scale);
                const int ox = (int)std::lround(index(over.x, p_origin.x)), oz = (int)std::lround(index(over.z, p_origin.z)), oy = (int)std::lround(over.y - p_origin.y);
                if (ox < 0 || oy < 0 || oz < 0 || ox >= p_size_xz || oy >= p_size_y || oz >= p_size_xz) continue;
                float &d = p_density[(size_t)(gz * p_size_y + gy) * p_size_xz + gx];
                const auto solid = [&](int x, int y, int z) { return p_density[(size_t)(z * p_size_y + y) * p_size_xz + x] >= 0.0f; };
                const float deep = std::max(std::abs(far), 0.01f);
                if (d >= 0.0f) {
                    if (!solid(ox, oy, oz)) d = std::min(d, deep);
                } else if (d == GONE) { // anything left across the plane, the rim of the face included
                    bool other = false;
                    for (int k = 0; k < 27 && !other; k++) {
                        const int nx = ox + k % 3 - 1, ny = oy + (k / 3) % 3 - 1, nz = oz + k / 9 - 1;
                        other = nx >= 0 && ny >= 0 && nz >= 0 && nx < p_size_xz && ny < p_size_y && nz < p_size_xz && solid(nx, ny, nz) &&
                                (side(p_origin + Vector3((float)nx * p_scale, (float)ny, (float)nz * p_scale)) >= 0.0f) != (far >= 0.0f);
                    }
                    if (other) d = -deep;
                }
            }
        }
    }
}

VividEditBounds VividVoxelEdits::cone_bounds(const Vector3 &p_apex, float p_slope, float p_height) {
    VividEditBounds b;
    if (p_slope <= 0.0f || p_height <= 0.0f) return b;
    const float r = p_height / p_slope;
    b.min_voxel = Vector3i((int)std::floor(p_apex.x - r) - EDIT_PADDING, (int)std::floor(p_apex.y) - EDIT_PADDING,
                           (int)std::floor(p_apex.z - r) - EDIT_PADDING);
    b.max_voxel = Vector3i((int)std::ceil(p_apex.x + r) + EDIT_PADDING, (int)std::ceil(p_apex.y + p_height) + EDIT_PADDING,
                           (int)std::ceil(p_apex.z + r) + EDIT_PADDING);
    b.valid = true;
    return b;
}

VividEditBounds VividVoxelEdits::carve_cone(const Vector3 &p_apex, float p_slope, float p_height,
                                           const VividEditBounds &p_clip, double p_time) {
    VividEditBounds b = cone_bounds(p_apex, p_slope, p_height);
    if (!clip_to(b, p_clip)) return b;
    Primitive prim;
    prim.shape = PRIM_CONE;
    prim.center = p_apex;
    prim.half = Vector3(p_slope, p_height, 0.0f);
    prim.bounds = b;
    prim.time = p_time;
    std::lock_guard<std::mutex> lock(mutex);
    add_primitive(prim);
    return b;
}

// ===== DETACHED PIECES (ISLANDS) =====

bool VividVoxelEdits::add_run(const Run &p_run, float p_time) {
    auto &column = removed_.for_write(column_key(p_run.x, p_run.z));
    const auto put_down = layers_.find(column_key(p_run.x, p_run.z));
    if (std::any_of(column.begin(), column.end(), [&](const auto &r) { return r.y0 <= p_run.y0 && r.y1 >= p_run.y1; })) {
        // Gone before. Ground heaped here since then goes too, or it breaks off again for ever.
        bool heaped = false;
        if (put_down != layers_.end())
            for (const Span &s : put_down->second) {
                if (s.solid) heaped = heaped || (s.y0 <= (float)p_run.y1 && s.y1 >= (float)p_run.y0);
                else if (s.y0 <= (float)p_run.y0 - 0.5f && s.y1 >= (float)p_run.y1 + 0.5f) heaped = false;
            }
        if (!heaped) return false;
    } else {
        column.push_back({ p_run.y0, p_run.y1, p_time, p_run.cause });
        removed_count++;
    }
    if (put_down != layers_.end()) {
        push_span(put_down->first, { (float)p_run.y0 - 0.5f, (float)p_run.y1 + 0.5f, p_time, false, p_run.cause });
    }
    if ((float)(p_run.y0 - 1) < floor_y) floor_y = (float)(p_run.y0 - 1);
    return true;
}

VividEditBounds VividVoxelEdits::remove_runs(const std::vector<Run> &p_runs, double p_time, const VividEditBounds &p_clip) {
    VividEditBounds b;
    std::lock_guard<std::mutex> lock(mutex);
    for (const Run &r : p_runs) {
        if (p_clip.valid && (r.x < p_clip.min_voxel.x || r.x > p_clip.max_voxel.x ||
                             r.z < p_clip.min_voxel.z || r.z > p_clip.max_voxel.z)) continue;
        if (!add_run(r, (float)p_time)) continue;
        newest_cause_ = std::max(newest_cause_, r.cause);
        const Vector3i lo(r.x - 1, r.y0 - 1, r.z - 1), hi(r.x + 1, r.y1 + 1, r.z + 1);
        if (!b.valid) { b.min_voxel = lo; b.max_voxel = hi; b.valid = true; continue; }
        b.min_voxel = Vector3i(std::min(b.min_voxel.x, lo.x), std::min(b.min_voxel.y, lo.y), std::min(b.min_voxel.z, lo.z));
        b.max_voxel = Vector3i(std::max(b.max_voxel.x, hi.x), std::max(b.max_voxel.y, hi.y), std::max(b.max_voxel.z, hi.z));
    }
    if (b.valid) {
        latest_time_ = std::max(latest_time_, p_time);
        revision_counter++;
    }
    return b;
}

// ===== REWIND (EDIT-REWIND) =====

template <class Gone_>
VividEditBounds VividVoxelEdits::forget(const Gone_ &p_gone) {
    VividEditBounds b;
    const auto grow = [&](const Vector3i &lo, const Vector3i &hi) {
        if (!b.valid) { b.min_voxel = lo; b.max_voxel = hi; b.valid = true; return; }
        b.min_voxel = Vector3i(std::min(b.min_voxel.x, lo.x), std::min(b.min_voxel.y, lo.y), std::min(b.min_voxel.z, lo.z));
        b.max_voxel = Vector3i(std::max(b.max_voxel.x, hi.x), std::max(b.max_voxel.y, hi.y), std::max(b.max_voxel.z, hi.z));
    };
    const auto x_of = [](int64_t key) { return (int)(key >> 32); };
    const auto z_of = [](int64_t key) { return (int)(int32_t)(uint32_t)key; };
    const auto gone = [&](const Primitive &q) {
        if (!p_gone(q.cause, (float)q.time)) return false;
        grow(q.bounds.min_voxel, q.bounds.max_voxel);
        return true;
    };
    prims.erase(std::remove_if(prims.begin(), prims.end(), gone), prims.end());

    if (std::any_of(baked_->begin(), baked_->end(), [&](const Primitive &q) { return p_gone(q.cause, (float)q.time); })) {
        // Its samples are cleared, and whatever else reached them writes them again.
        std::vector<Primitive> left;
        std::unordered_set<int64_t> cleared;
        for (const Primitive &q : *baked_) {
            if (!gone(q)) { left.push_back(q); continue; }
            for (int z = q.bounds.min_voxel.z; z <= q.bounds.max_voxel.z; z++)
                for (int y = q.bounds.min_voxel.y; y <= q.bounds.max_voxel.y; y++)
                    for (int x = q.bounds.min_voxel.x; x <= q.bounds.max_voxel.x; x++) cleared.insert(pack(x, y, z));
        }
        Overrides &samples = for_write(overrides_);
        for (const int64_t key : cleared) {
            const auto root = rooted_->find(key);
            if (root == rooted_->end()) samples.erase(key);
            else samples[key] = root->second;
        }
        for (const Primitive &q : left)
            if (q.bounds.min_voxel.x <= b.max_voxel.x && q.bounds.max_voxel.x >= b.min_voxel.x && q.bounds.min_voxel.y <= b.max_voxel.y &&
                q.bounds.max_voxel.y >= b.min_voxel.y && q.bounds.min_voxel.z <= b.max_voxel.z && q.bounds.max_voxel.z >= b.min_voxel.z) carve_into(samples, q, &cleared);
        baked_ = std::make_shared<std::vector<Primitive>>(std::move(left));
    }

    // Only the columns that lose something are written: the rest stays shared with the workers.
    const auto thin = [&](auto &r_table, size_t &r_count, auto &&p_lo, auto &&p_hi) {
        std::vector<int64_t> hit;
        for (const auto &kv : r_table)
            for (const auto &e : kv.second) if (p_gone(e.cause, e.time)) { hit.push_back(kv.first); break; }
        for (const int64_t key : hit) {
            auto &column = r_table.for_write(key);
            column.erase(std::remove_if(column.begin(), column.end(), [&](const auto &e) {
                if (!p_gone(e.cause, e.time)) return false;
                grow(Vector3i(x_of(key) - 1, p_lo(e) - 1, z_of(key) - 1), Vector3i(x_of(key) + 1, p_hi(e) + 1, z_of(key) + 1));
                r_count--;
                return true;
            }), column.end());
            if (column.empty()) r_table.erase(key);
        }
    };
    thin(removed_, removed_count, [](const Gone &g) { return g.y0; }, [](const Gone &g) { return g.y1; });
    thin(layers_, layer_count, [](const Span &s) { return (int)std::floor(s.y0); }, [](const Span &s) { return (int)std::ceil(s.y1); });
    if (b.valid) revision_counter++;
    return b;
}

VividEditBounds VividVoxelEdits::rewind(double p_time) {
    std::lock_guard<std::mutex> lock(mutex);
    const VividEditBounds b = forget([p_time](uint32_t, float p_when) { return (double)p_when > p_time; }); // see undo
    if (b.valid) latest_time_ = std::min(latest_time_, p_time);
    return b;
}

VividEditBounds VividVoxelEdits::undo(const std::vector<uint32_t> &p_causes, double p_time) {
    std::lock_guard<std::mutex> lock(mutex);
    // As doubles, like whoever asks: rounded to a float, a moment just before a blow becomes the blow's own (after
    // an hour of play floats are 0.2 ms apart, after a day 8 ms), and the blow stayed in the ground.
    return forget([&](uint32_t p_cause, float p_when) {
        return (double)p_when > p_time && std::binary_search(p_causes.begin(), p_causes.end(), p_cause);
    });
}

std::vector<VividVoxelEdits::Deed> VividVoxelEdits::done_after(double p_time, const Vector3 &p_centre, float p_radius) const {
    const double t = p_time; // see undo
    const auto near = [&](const Vector3 &lo, const Vector3 &hi) {
        return p_radius < 0.0f || p_centre.clamp(lo, hi).distance_squared_to(p_centre) <= p_radius * p_radius;
    };
    std::set<Deed> found;
    std::lock_guard<std::mutex> lock(mutex);
    for (const std::vector<Primitive> *list : { &prims, (const std::vector<Primitive> *)baked_.get() })
        for (const Primitive &q : *list)
            if ((float)q.time > t && near(Vector3(q.bounds.min_voxel), Vector3(q.bounds.max_voxel))) found.insert({ q.cause, (float)q.time });
    for (const auto &kv : removed_) {
        const float x = (float)(int32_t)(kv.first >> 32), z = (float)(int32_t)(uint32_t)kv.first;
        for (const Gone &g : kv.second) if (g.time > t && near(Vector3(x, (float)g.y0, z), Vector3(x, (float)g.y1, z))) found.insert({ g.cause, g.time });
    }
    for (const auto &kv : layers_) {
        const float x = (float)(int32_t)(kv.first >> 32), z = (float)(int32_t)(uint32_t)kv.first;
        for (const Span &s : kv.second) if (s.time > t && near(Vector3(x, s.y0, z), Vector3(x, s.y1, z))) found.insert({ s.cause, s.time });
    }
    return std::vector<Deed>(found.begin(), found.end());
}

uint32_t VividVoxelEdits::newest_cause() const {
    std::lock_guard<std::mutex> lock(mutex);
    return newest_cause_;
}

int VividVoxelEdits::baked_count() const {
    std::lock_guard<std::mutex> lock(mutex);
    return (int)baked_->size();
}

void VividVoxelEdits::adopt(const VividVoxelEdits &p_owner, const VividEditBounds &p_owned, const VividEditBounds &p_clip) {
    add_brushes_from(p_owner, p_clip);
    std::scoped_lock lock(mutex, p_owner.mutex);
    for (Primitive &q : prims) clip_to(q.bounds, p_clip);
    const auto owned = [&](int64_t key) {
        const int x = (int)(key >> 32), z = (int)(int32_t)(uint32_t)key;
        return x >= p_owned.min_voxel.x && x <= p_owned.max_voxel.x && z >= p_owned.min_voxel.z && z <= p_owned.max_voxel.z &&
               x >= p_clip.min_voxel.x && x <= p_clip.max_voxel.x && z >= p_clip.min_voxel.z && z <= p_clip.max_voxel.z;
    };
    Removed runs;
    for (const auto &kv : removed_) if (!owned(kv.first)) runs.for_write(kv.first) = kv.second;
    for (const auto &kv : p_owner.removed_) if (owned(kv.first)) runs.for_write(kv.first) = kv.second;
    Layers spans;
    for (const auto &kv : layers_) if (!owned(kv.first)) spans.for_write(kv.first) = kv.second;
    for (const auto &kv : p_owner.layers_) if (owned(kv.first)) spans.for_write(kv.first) = kv.second;
    removed_ = runs;
    layers_ = spans;
    removed_count = layer_count = 0;
    for (const auto &kv : runs) removed_count += kv.second.size();
    for (const auto &kv : spans) layer_count += kv.second.size();
    for (const auto &kv : p_owner.overrides()) {
        const int x = (int)((kv.first >> 42) & 0x1FFFFF) - (1 << 20), z = (int)(kv.first & 0x1FFFFF) - (1 << 20);
        if (x < p_clip.min_voxel.x || x > p_clip.max_voxel.x || z < p_clip.min_voxel.z || z > p_clip.max_voxel.z) continue;
        for (std::shared_ptr<Overrides> *samples : { &overrides_, &rooted_ }) { // of an old save: nobody can take them back
            const auto at = for_write(*samples).emplace(kv.first, kv.second);
            if (!at.second) at.first->second = std::min(at.first->second, kv.second);
        }
    }
    floor_y = std::min(floor_y, p_owner.floor_y);
    ceiling_y = std::max(ceiling_y, p_owner.ceiling_y);
    latest_time_ = std::max(latest_time_, p_owner.latest_time_);
    revision_counter++;
}

// ===== LAYERS (EDIT-LAYER) =====

void VividVoxelEdits::push_span(int64_t p_key, const Span &p_span) {
    std::vector<Span> &column = layers_.for_write(p_key);
    auto at = column.end();
    while (at != column.begin() && (at - 1)->time > p_span.time) --at;
    column.insert(at, p_span);
    layer_count++;
    if (column.size() > MAX_SPANS) { column.erase(column.begin()); layer_count--; }
}

VividEditBounds VividVoxelEdits::add_layers(const std::vector<Layer> &p_layers, double p_time, const VividEditBounds &p_clip) {
    VividEditBounds b;
    std::lock_guard<std::mutex> lock(mutex);
    for (const Layer &l : p_layers) {
        if (!(l.y0 < l.y1)) continue;
        if (p_clip.valid && (l.x < p_clip.min_voxel.x || l.x > p_clip.max_voxel.x ||
                             l.z < p_clip.min_voxel.z || l.z > p_clip.max_voxel.z)) continue;
        push_span(column_key(l.x, l.z), { l.y0, l.y1, (float)p_time, l.solid, l.cause });
        newest_cause_ = std::max(newest_cause_, l.cause);
        if (l.solid) ceiling_y = std::max(ceiling_y, l.y1);
        else floor_y = std::min(floor_y, std::floor(l.y0) - 1.0f);
        const Vector3i lo(l.x - 1, (int)std::floor(l.y0) - 1, l.z - 1), hi(l.x + 1, (int)std::ceil(l.y1) + 1, l.z + 1);
        if (!b.valid) { b.min_voxel = lo; b.max_voxel = hi; b.valid = true; continue; }
        b.min_voxel = Vector3i(std::min(b.min_voxel.x, lo.x), std::min(b.min_voxel.y, lo.y), std::min(b.min_voxel.z, lo.z));
        b.max_voxel = Vector3i(std::max(b.max_voxel.x, hi.x), std::max(b.max_voxel.y, hi.y), std::max(b.max_voxel.z, hi.z));
    }
    if (b.valid) {
        latest_time_ = std::max(latest_time_, p_time);
        revision_counter++;
    }
    return b;
}

float VividVoxelEdits::required_ceiling_y() const {
    std::lock_guard<std::mutex> lock(mutex);
    return ceiling_y;
}

float VividVoxelEdits::with_layers(const std::vector<Span> &p_spans, const std::vector<Primitive> &p_prims,
                                   const Vector3 &p_at, float p_base) {
    float d = p_base;
    for (const Span &s : p_spans) if (!s.solid) d = std::min(d, s.density(p_at.y));
    for (size_t i = 0; i < p_spans.size(); i++) {
        if (!p_spans[i].solid) continue;
        float v = p_spans[i].density(p_at.y);
        if (v <= d) continue;
        for (size_t k = i + 1; k < p_spans.size(); k++) if (!p_spans[k].solid) v = std::min(v, p_spans[k].density(p_at.y));
        for (const Primitive &q : p_prims) {
            if (v <= d) break;
            if (q.shape == PRIM_BLADE || (float)q.time <= p_spans[i].time) continue;
            const VividEditBounds &b = q.bounds;
            if (p_at.x < (float)b.min_voxel.x || p_at.x > (float)b.max_voxel.x || p_at.y < (float)b.min_voxel.y ||
                p_at.y > (float)b.max_voxel.y || p_at.z < (float)b.min_voxel.z || p_at.z > (float)b.max_voxel.z) continue;
            v = std::min(v, q.cut(p_at));
        }
        d = std::max(d, v);
    }
    return d;
}

float VividVoxelEdits::cut_time_at(const Vector3 &p_point) const {
    static constexpr float SURFACE = 0.6f; // meshed vertices sit within a cell of the cut
    std::lock_guard<std::mutex> lock(mutex);
    float t = -1.0f;
    for (const Primitive &q : prims) {
        if ((float)q.time <= t) continue;
        const VividEditBounds &b = q.bounds;
        if (p_point.x < (float)b.min_voxel.x || p_point.x > (float)b.max_voxel.x || p_point.y < (float)b.min_voxel.y ||
            p_point.y > (float)b.max_voxel.y || p_point.z < (float)b.min_voxel.z || p_point.z > (float)b.max_voxel.z) continue;
        if (std::abs(q.sdf(p_point)) < (q.shape == PRIM_BLADE ? 0.35f : SURFACE)) t = (float)q.time;
    }
    if (!layers_.empty()) { // fresh ground carries no old snow either
        const auto it = layers_.find(column_key((int)std::lround(p_point.x), (int)std::lround(p_point.z)));
        if (it != layers_.end())
            for (const Span &s : it->second)
                if (s.time > t && std::abs(p_point.y - (s.solid ? s.y1 : s.y0)) < 1.2f) t = s.time;
    }
    return t;
}

PackedVector2Array VividVoxelEdits::cut_marks(const PackedVector3Array &p_vertices, float p_origin_x, float p_origin_z) const {
    PackedVector2Array out;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (prims.empty() && layers_.empty()) return out;
    }
    out.resize(p_vertices.size());
    Vector2 *o = out.ptrw();
    const Vector3 *v = p_vertices.ptr();
    for (int i = 0; i < p_vertices.size(); i++) {
        const float t = cut_time_at(Vector3(v[i].x + p_origin_x, v[i].y, v[i].z + p_origin_z));
        o[i] = t < 0.0f ? Vector2() : Vector2(1.0f, t);
    }
    return out;
}

void VividVoxelEdits::add_brushes_from(const VividVoxelEdits &p_other, const VividEditBounds &p_box) {
    std::scoped_lock lock(mutex, p_other.mutex);
    for (const Primitive &q : p_other.prims) {
        VividEditBounds b = q.bounds;
        if (!clip_to(b, p_box)) continue;
        // Every chunk under a brush has its own clipped copy of it: one is enough here.
        const auto same = std::find_if(prims.begin(), prims.end(), [&](const Primitive &o) {
            return o.shape == q.shape && o.center == q.center && o.half == q.half && o.basis == q.basis && o.time == q.time;
        });
        if (same == prims.end()) { prims.push_back(q); continue; }
        VividEditBounds &all = same->bounds;
        all.min_voxel = Vector3i(std::min(all.min_voxel.x, q.bounds.min_voxel.x), std::min(all.min_voxel.y, q.bounds.min_voxel.y), std::min(all.min_voxel.z, q.bounds.min_voxel.z));
        all.max_voxel = Vector3i(std::max(all.max_voxel.x, q.bounds.max_voxel.x), std::max(all.max_voxel.y, q.bounds.max_voxel.y), std::max(all.max_voxel.z, q.bounds.max_voxel.z));
    }
}

void VividVoxelEdits::keep_newest(int p_count) {
    std::lock_guard<std::mutex> lock(mutex);
    if ((int)prims.size() <= p_count) return;
    std::stable_sort(prims.begin(), prims.end(), [](const Primitive &a, const Primitive &b) { return a.time < b.time; });
    prims.erase(prims.begin(), prims.end() - p_count);
}

void VividVoxelEdits::copy_from(const VividVoxelEdits &p_other) {
    std::scoped_lock lock(mutex, p_other.mutex);
    prims = p_other.prims;
    overrides_ = p_other.overrides_;
    baked_ = p_other.baked_;
    rooted_ = p_other.rooted_;
    newest_cause_ = p_other.newest_cause_;
    removed_ = p_other.removed_;
    removed_count = p_other.removed_count;
    layers_ = p_other.layers_;
    layer_count = p_other.layer_count;
    ceiling_y = p_other.ceiling_y;
    latest_time_ = p_other.latest_time_;
    floor_y = p_other.floor_y;
    revision_counter = p_other.revision_counter;
}

// ===== PRIMITIVES (EDIT-PRIM) =====

float VividVoxelEdits::Primitive::sdf(const Vector3 &p) const {
    if (shape == PRIM_CONE) {
        const float dx = p.x - center.x, dz = p.z - center.z, y = p.y - center.y;
        const float n = std::sqrt(1.0f + half.x * half.x);
        return std::max((std::sqrt(dx * dx + dz * dz) * half.x - y) / n, y - half.y);
    }
    if (shape == PRIM_WEDGE) {
        const Vector3 q = inv_basis.xform(p - center);
        const float wide = WEDGE_TIP + (half.y - WEDGE_TIP) * std::clamp(1.0f + q.z / half.z, 0.0f, 1.0f);
        return std::max(std::abs(q.y) - wide, std::max(std::abs(q.x) - half.x, std::abs(q.z) - half.z));
    }
    if (shape == PRIM_BOX || shape == PRIM_BLADE) return sdf_box_local(inv_basis.xform(p - center), half);
    return sdf_sphere(p, center, half.x);
}

bool VividVoxelEdits::Primitive::same_as(const Primitive &o) const {
    return shape == o.shape && center == o.center && half == o.half && basis == o.basis &&
           bounds.min_voxel == o.bounds.min_voxel && bounds.max_voxel == o.bounds.max_voxel;
}

void VividVoxelEdits::add_primitive(Primitive &p_prim) {
    // Firing the same spell at the same spot twice changes nothing (min of equal SDFs); keep
    // the store and the revision unchanged so nothing is re-meshed or re-saved for it.
    for (const Primitive &q : prims) {
        if (q.same_as(p_prim)) return;
    }
    if (p_prim.shape != PRIM_BLADE && (float)p_prim.bounds.min_voxel.y < floor_y) floor_y = (float)p_prim.bounds.min_voxel.y;
    prims.push_back(p_prim);
    if (p_prim.time > latest_time_) latest_time_ = p_prim.time;
    newest_cause_ = std::max(newest_cause_, p_prim.cause);
    if ((int)prims.size() > MAX_PRIMITIVES) bake_locked(KEEP_PRIMITIVES);
    revision_counter++;
}

void VividVoxelEdits::bake_locked(int p_keep) {
    const size_t count = prims.size() - std::min(prims.size(), (size_t)std::max(p_keep, 0));
    Overrides &samples = for_write(overrides_);
    std::vector<Primitive> baked = *baked_;
    for (size_t i = 0; i < count; i++) { // in the order they landed
        const Primitive &q = prims[i];
        if (q.shape == PRIM_BLADE) continue;
        const VividEditBounds &b = q.bounds;
        carve_into(samples, q);
        floor_y = std::min(floor_y, (float)b.min_voxel.y);
        baked.push_back(q);
        // The samples know no order: what the brush took from older layers becomes a layer.
        std::vector<std::pair<int64_t, Span>> hollows;
        for (const auto &kv : layers_) {
            const int x = (int)(kv.first >> 32), z = (int)(int32_t)(uint32_t)kv.first;
            float lo, hi;
            if (x < b.min_voxel.x || x > b.max_voxel.x || z < b.min_voxel.z || z > b.max_voxel.z || kv.second.front().time >= (float)q.time ||
                !column_span(q.center, q.half, q.shape, q.inv_basis, (float)x, (float)z, lo, hi)) continue;
            hollows.push_back({ kv.first, { lo, hi, (float)q.time, false, q.cause } });
        }
        for (const auto &h : hollows) push_span(h.first, h.second);
    }
    if ((int)baked.size() > MAX_BAKED) {
        const auto half = baked.begin() + (ptrdiff_t)(baked.size() / 2);
        Overrides &rooted = for_write(rooted_);
        for (auto q = baked.begin(); q != half; ++q) carve_into(rooted, *q);
        baked.erase(baked.begin(), half);
    }
    baked_ = std::make_shared<std::vector<Primitive>>(std::move(baked));
    // Samples cannot say what a blade parted: it stays, up to a number no fight reaches.
    size_t excess = 0;
    for (const Primitive &q : prims) excess += q.shape == PRIM_BLADE;
    excess -= std::min(excess, (size_t)KEEP_PRIMITIVES);
    size_t kept = 0;
    for (size_t i = 0; i < prims.size(); i++) {
        const bool blade = prims[i].shape == PRIM_BLADE;
        if (blade && excess > 0) { excess--; continue; }
        if (blade || i >= count) prims[kept++] = prims[i];
    }
    prims.resize(kept);
}

void VividVoxelEdits::bake_primitives(int p_keep) {
    std::lock_guard<std::mutex> lock(mutex);
    if (prims.empty()) return;
    bake_locked(p_keep);
    revision_counter++;
}

double VividVoxelEdits::latest_time() const {
    std::lock_guard<std::mutex> lock(mutex);
    return latest_time_;
}

double VividVoxelEdits::primitive_time(int p_index) const {
    std::lock_guard<std::mutex> lock(mutex);
    return (p_index >= 0 && p_index < (int)prims.size()) ? prims[(size_t)p_index].time : 0.0;
}

int VividVoxelEdits::primitive_count() const {
    std::lock_guard<std::mutex> lock(mutex);
    return (int)prims.size();
}

bool VividVoxelEdits::is_empty() const {
    std::lock_guard<std::mutex> lock(mutex);
    return overrides().empty() && prims.empty() && removed_.empty() && layers_.empty();
}

int VividVoxelEdits::edit_count() const {
    std::lock_guard<std::mutex> lock(mutex);
    return (int)(overrides().size() + prims.size() + removed_count + layer_count);
}

void VividVoxelEdits::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    overrides_ = std::make_shared<Overrides>();
    rooted_ = std::make_shared<Overrides>();
    baked_ = std::make_shared<std::vector<Primitive>>();
    newest_cause_ = 0;
    prims.clear();
    removed_ = Removed();
    removed_count = 0;
    layers_ = Layers();
    layer_count = 0;
    ceiling_y = -3.4028235e38f;
    latest_time_ = 0.0;
    floor_y = 3.4028235e38f;
    revision_counter++;
}

uint32_t VividVoxelEdits::revision() const {
    std::lock_guard<std::mutex> lock(mutex);
    return revision_counter;
}

namespace {
constexpr uint32_t EDITS_MAGIC_V1 = 0x31454656u; // "VFE1" little-endian: samples only
constexpr uint32_t EDITS_MAGIC_V2 = 0x32454656u; // "VFE2": primitives + samples
constexpr uint32_t EDITS_MAGIC_V3 = 0x33454656u; // "VFE3": + latest_time, per-primitive time
constexpr uint32_t EDITS_MAGIC_V4 = 0x34454656u; // "VFE4": + removed runs
constexpr uint32_t EDITS_MAGIC_V5 = 0x35454656u; // "VFE5": + layers
constexpr uint32_t EDITS_MAGIC_V6 = 0x36454656u; // "VFE6": + per-run time
constexpr uint32_t EDITS_MAGIC_V7 = 0x37454656u; // "VFE7": + causes, baked brushes
constexpr size_t EDITS_HEADER_V1 = 4 + 4 + 4 + 4;
constexpr size_t EDITS_HEADER_V2 = 4 + 4 + 4 + 4 + 4;
constexpr size_t EDITS_HEADER_V3 = 4 + 4 + 4 + 8 + 4 + 4;
constexpr size_t EDITS_HEADER_V4 = EDITS_HEADER_V3 + 4;
constexpr size_t EDITS_HEADER_V5 = EDITS_HEADER_V4 + 4;
constexpr size_t EDITS_HEADER = EDITS_HEADER_V5 + 4 + 4;
constexpr size_t EDITS_RUN_RECORD_V5 = 4 * 4;
constexpr size_t EDITS_RUN_RECORD_V6 = 5 * 4;
constexpr size_t EDITS_RUN_RECORD = 6 * 4;
constexpr size_t EDITS_LAYER_RECORD_V5 = 6 * 4;
constexpr size_t EDITS_LAYER_RECORD = 7 * 4;
constexpr size_t EDITS_RECORD = 8 + 4;
constexpr size_t EDITS_PRIM_RECORD_V2 = 4 + 12 + 12 + 36 + 24;
constexpr size_t EDITS_PRIM_RECORD_V3 = EDITS_PRIM_RECORD_V2 + 8;
constexpr size_t EDITS_PRIM_RECORD = EDITS_PRIM_RECORD_V3 + 4;

template <typename T>
inline void put(uint8_t *&p, T v) {
    std::memcpy(p, &v, sizeof(T));
    p += sizeof(T);
}
template <typename T>
inline T get(const uint8_t *&p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    p += sizeof(T);
    return v;
}
inline bool finite3(const Vector3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
} // namespace

std::vector<uint8_t> VividVoxelEdits::serialize() const {
    std::lock_guard<std::mutex> lock(mutex);
    const size_t rooted = baked_->empty() ? 0 : rooted_->size(); // without baked brushes they are the samples themselves
    std::vector<uint8_t> out(EDITS_HEADER + layer_count * EDITS_LAYER_RECORD + (prims.size() + baked_->size()) * EDITS_PRIM_RECORD +
                             (overrides().size() + rooted) * EDITS_RECORD + removed_count * EDITS_RUN_RECORD);
    uint8_t *p = out.data();
    put<uint32_t>(p, EDITS_MAGIC_V7);
    put<uint32_t>(p, 7u);
    put<float>(p, floor_y);
    put<double>(p, latest_time_);
    put<uint32_t>(p, (uint32_t)prims.size());
    put<uint32_t>(p, (uint32_t)overrides().size());
    put<uint32_t>(p, (uint32_t)removed_count);
    put<uint32_t>(p, (uint32_t)layer_count);
    put<uint32_t>(p, (uint32_t)baked_->size());
    put<uint32_t>(p, (uint32_t)rooted);
    const auto put_brushes = [&p](const std::vector<Primitive> &p_list) {
        for (const Primitive &q : p_list) {
            put<uint32_t>(p, q.shape);
            for (int i = 0; i < 3; i++) put<float>(p, q.center[i]);
            for (int i = 0; i < 3; i++) put<float>(p, q.half[i]);
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) put<float>(p, q.basis[r][c]);
            put<int32_t>(p, q.bounds.min_voxel.x); put<int32_t>(p, q.bounds.min_voxel.y); put<int32_t>(p, q.bounds.min_voxel.z);
            put<int32_t>(p, q.bounds.max_voxel.x); put<int32_t>(p, q.bounds.max_voxel.y); put<int32_t>(p, q.bounds.max_voxel.z);
            put<double>(p, q.time);
            put<uint32_t>(p, q.cause);
        }
    };
    const auto put_samples = [&p](const Overrides &p_samples) {
        for (const auto &kv : p_samples) {
            put<int64_t>(p, kv.first);
            put<float>(p, kv.second);
        }
    };
    put_brushes(prims);
    put_samples(overrides());
    for (const auto &kv : removed_) {
        for (const auto &r : kv.second) {
            put<int32_t>(p, (int32_t)(kv.first >> 32));
            put<int32_t>(p, (int32_t)(uint32_t)kv.first);
            put<int32_t>(p, r.y0);
            put<int32_t>(p, r.y1);
            put<float>(p, r.time);
            put<uint32_t>(p, r.cause);
        }
    }
    for (const auto &kv : layers_) {
        for (const Span &s : kv.second) {
            put<int32_t>(p, (int32_t)(kv.first >> 32));
            put<int32_t>(p, (int32_t)(uint32_t)kv.first);
            put<float>(p, s.y0);
            put<float>(p, s.y1);
            put<float>(p, s.time);
            put<uint32_t>(p, s.solid ? 1u : 0u);
            put<uint32_t>(p, s.cause);
        }
    }
    put_brushes(*baked_);
    if (rooted > 0) put_samples(*rooted_);
    return out;
}

bool VividVoxelEdits::deserialize(const uint8_t *p_data, size_t p_size, uint32_t *r_version) {
    if (!p_data || p_size < EDITS_HEADER_V1) return false;
    const uint8_t *p = p_data;
    const uint32_t magic = get<uint32_t>(p);
    const uint32_t version = get<uint32_t>(p);
    const float floor = get<float>(p);

    uint32_t prim_count = 0, count = 0, run_count = 0, span_count = 0, baked_count = 0, rooted_count = 0;
    double latest = 0.0;
    bool has_times = false;
    if (magic == EDITS_MAGIC_V1 && version == 1) {
        count = get<uint32_t>(p);
        if (p_size != EDITS_HEADER_V1 + (size_t)count * EDITS_RECORD) return false;
    } else if (magic == EDITS_MAGIC_V2 && version == 2) {
        if (p_size < EDITS_HEADER_V2) return false;
        prim_count = get<uint32_t>(p);
        count = get<uint32_t>(p);
        if (p_size != EDITS_HEADER_V2 + (size_t)prim_count * EDITS_PRIM_RECORD_V2 + (size_t)count * EDITS_RECORD) {
            return false;
        }
    } else if ((magic == EDITS_MAGIC_V3 && version == 3) || (magic == EDITS_MAGIC_V4 && version == 4) ||
               (magic == EDITS_MAGIC_V5 && version == 5) || (magic == EDITS_MAGIC_V6 && version == 6) ||
               (magic == EDITS_MAGIC_V7 && version == 7)) {
        const size_t header = version >= 7 ? EDITS_HEADER : version >= 5 ? EDITS_HEADER_V5 : (version == 4 ? EDITS_HEADER_V4 : EDITS_HEADER_V3);
        if (p_size < header) return false;
        latest = get<double>(p);
        prim_count = get<uint32_t>(p);
        count = get<uint32_t>(p);
        if (version >= 4) run_count = get<uint32_t>(p);
        if (version >= 5) span_count = get<uint32_t>(p);
        if (version >= 7) { baked_count = get<uint32_t>(p); rooted_count = get<uint32_t>(p); }
        has_times = true;
        if (!std::isfinite(latest) ||
            p_size != header + ((size_t)prim_count + baked_count) * (version >= 7 ? EDITS_PRIM_RECORD : EDITS_PRIM_RECORD_V3) +
                              ((size_t)count + rooted_count) * EDITS_RECORD +
                              (size_t)run_count * (version >= 7 ? EDITS_RUN_RECORD : version >= 6 ? EDITS_RUN_RECORD_V6 : EDITS_RUN_RECORD_V5) +
                              (size_t)span_count * (version >= 7 ? EDITS_LAYER_RECORD : EDITS_LAYER_RECORD_V5)) {
            return false;
        }
    } else {
        return false;
    }

    uint32_t newest = 0;
    const auto get_brushes = [&](uint32_t p_count, std::vector<Primitive> &r_list) {
        r_list.reserve(p_count);
        for (uint32_t i = 0; i < p_count; i++) {
            Primitive q;
            q.shape = get<uint32_t>(p);
            if (q.shape > PRIM_WEDGE) return false;
            for (int k = 0; k < 3; k++) q.center[k] = get<float>(p);
            for (int k = 0; k < 3; k++) q.half[k] = get<float>(p);
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) q.basis[r][c] = get<float>(p);
            q.bounds.min_voxel.x = get<int32_t>(p); q.bounds.min_voxel.y = get<int32_t>(p); q.bounds.min_voxel.z = get<int32_t>(p);
            q.bounds.max_voxel.x = get<int32_t>(p); q.bounds.max_voxel.y = get<int32_t>(p); q.bounds.max_voxel.z = get<int32_t>(p);
            if (has_times) {
                q.time = get<double>(p);
                if (!std::isfinite(q.time)) return false;
            }
            if (version >= 7) newest = std::max(newest, q.cause = get<uint32_t>(p));
            q.bounds.valid = q.bounds.min_voxel.x <= q.bounds.max_voxel.x &&
                             q.bounds.min_voxel.y <= q.bounds.max_voxel.y &&
                             q.bounds.min_voxel.z <= q.bounds.max_voxel.z;
            if (!q.bounds.valid || !finite3(q.center) || !finite3(q.half) || !finite3(q.basis[0]) ||
                !finite3(q.basis[1]) || !finite3(q.basis[2]) || q.half.x <= 0.0f) {
                return false;
            }
            q.inv_basis = q.basis.inverse();
            r_list.push_back(q);
        }
        return true;
    };
    const auto get_samples = [&](uint32_t p_count, Overrides &r_samples) {
        r_samples.reserve(p_count);
        for (uint32_t i = 0; i < p_count; i++) {
            const int64_t key = get<int64_t>(p);
            const float v = get<float>(p);
            if (!std::isfinite(v)) return false;
            r_samples[key] = v;
        }
        return true;
    };
    std::vector<Primitive> loaded_prims;
    const auto loaded = std::make_shared<Overrides>();
    if (!get_brushes(prim_count, loaded_prims) || !get_samples(count, *loaded)) return false;

    std::vector<Run> runs(run_count);
    std::vector<float> run_times(run_count, 0.0f);
    for (size_t i = 0; i < runs.size(); i++) {
        Run &r = runs[i];
        r.x = get<int32_t>(p); r.z = get<int32_t>(p); r.y0 = get<int32_t>(p); r.y1 = get<int32_t>(p);
        if (version >= 6) run_times[i] = get<float>(p);
        if (version >= 7) newest = std::max(newest, r.cause = get<uint32_t>(p));
        if (r.y0 > r.y1 || !std::isfinite(run_times[i])) return false;
    }
    std::vector<std::pair<int64_t, Span>> spans(span_count);
    for (auto &s : spans) {
        const int32_t x = get<int32_t>(p), z = get<int32_t>(p);
        s.first = column_key(x, z);
        s.second.y0 = get<float>(p); s.second.y1 = get<float>(p); s.second.time = get<float>(p);
        s.second.solid = get<uint32_t>(p) != 0;
        s.second.cause = version >= 7 ? get<uint32_t>(p) : 0u;
        newest = std::max(newest, s.second.cause);
        if (!std::isfinite(s.second.y0) || !std::isfinite(s.second.y1) || !std::isfinite(s.second.time) || !(s.second.y0 < s.second.y1)) return false;
    }
    const auto loaded_baked = std::make_shared<std::vector<Primitive>>();
    auto loaded_rooted = std::make_shared<Overrides>();
    if (!get_brushes(baked_count, *loaded_baked) || !get_samples(rooted_count, *loaded_rooted)) return false;
    if (baked_count == 0) loaded_rooted = loaded;

    std::lock_guard<std::mutex> lock(mutex);
    removed_ = Removed();
    removed_count = 0;
    layers_ = Layers();
    layer_count = 0;
    ceiling_y = -3.4028235e38f;
    for (size_t i = 0; i < runs.size(); i++) add_run(runs[i], run_times[i]); // before the layers: what a run took from one is a span already
    for (const auto &s : spans) {
        push_span(s.first, s.second);
        if (s.second.solid) ceiling_y = std::max(ceiling_y, s.second.y1);
    }
    overrides_ = loaded;
    baked_ = loaded_baked;
    rooted_ = loaded_rooted;
    newest_cause_ = newest;
    prims.swap(loaded_prims);
    latest_time_ = latest;
    for (const Primitive &q : prims) latest_time_ = std::max(latest_time_, q.time);
    floor_y = floor;
    revision_counter++;
    if (r_version) *r_version = version;
    return true;
}


float VividVoxelEdits::carve_height(float p_x, float p_z, float p_height) const {
    // HM-SPIKES: which samples are left is cut_column's answer and nobody else's. This used to walk
    // the brushes on its own, eight steps down at most: a hill cut into more slices than that
    // stayed standing as needles, and samples baked out of the brushes were not seen at all.
    const int cx = (int)std::lround(p_x), cz = (int)std::lround(p_z);
    const int natural = (int)std::floor(p_height);
    std::vector<std::pair<int, int>> runs(1, { INT_MIN, natural });
    cut_column(cx, cz, runs);

    std::lock_guard<std::mutex> lock(mutex);
    const auto gone = removed_.find(column_key(cx, cz));
    while (runs.size() > 1 && gone != removed_.end()) {
        // Only solid samples are written down as gone. What cave noise had emptied is not known
        // here and looks like a thin crust left hanging above the collapse: it is air. A blade may
        // have passed between the two, so they need not touch.
        const std::pair<int, int> r = runs.back();
        if (r.second - r.first > 3 ||
            std::none_of(gone->second.begin(), gone->second.end(), [&](const auto &g) { return g.y1 < r.first; })) break;
        runs.pop_back();
    }
    const int top = runs.back().second;
    float h = top == natural ? p_height : (float)top + 0.5f, from = -1.0f;
    const auto put_down = layers_.find(column_key(cx, cz));
    if (put_down != layers_.end())
        for (const Span &s : put_down->second)
            if (s.solid && std::floor(s.y1) == (float)top) { h = s.y1; from = s.time; }
    // Where between this sample and the next one the surface lies.
    const float reach = p_x == (float)cx && p_z == (float)cz ? 1.0f : 2.0f; // between columns
    float cut = 1e9f;
    for (const Primitive &q : prims) {
        float lo, hi;
        if (q.shape == PRIM_BLADE) { // its face, once what stood above it is gone
            const Blade b = q.blade();
            if (top == natural || (float)q.time < from || std::abs(b.normal.y) < 0.05f) continue;
            Vector3 at(p_x, b.center.y, p_z);
            at.y -= b.side(at) / b.normal.y;
            if (at.y > (float)top - reach + 0.99f && at.y < (float)top + reach + 0.01f && b.covers(at)) cut = std::min(cut, at.y);
            continue;
        }
        if ((float)q.time < from || p_x < (float)q.bounds.min_voxel.x || p_x > (float)q.bounds.max_voxel.x ||
            p_z < (float)q.bounds.min_voxel.z || p_z > (float)q.bounds.max_voxel.z ||
            !q.span(p_x, p_z, lo, hi)) continue;
        if (lo > (float)top - reach + 0.99f && lo < (float)top + reach + 0.01f && hi >= std::min(h, (float)top + 1.0f) - 1e-4f) cut = std::min(cut, lo);
    }
    if (put_down != layers_.end())
        for (const Span &s : put_down->second)
            if (!s.solid && s.time >= from && s.y0 > (float)top - 0.01f && s.y0 < (float)top + 1.01f && s.y1 >= h - 1e-4f) cut = std::min(cut, s.y0);
    return cut < 1e8f ? (top == natural ? std::min(h, cut) : cut) : h;
}

std::vector<uint8_t> VividVoxelEdits::touched_columns(int p_x0, int p_z0, int p_side) const {
    std::vector<uint8_t> out((size_t)p_side * p_side, 0);
    const auto mark = [&](int x, int z) {
        if (x >= p_x0 && z >= p_z0 && x < p_x0 + p_side && z < p_z0 + p_side) out[(size_t)(z - p_z0) * p_side + (x - p_x0)] = 1;
    };
    std::lock_guard<std::mutex> lock(mutex);
    for (const Primitive &q : prims) {
        if (q.shape == PRIM_BLADE) continue; // takes nothing by itself
        for (int z = std::max(p_z0, q.bounds.min_voxel.z); z <= std::min(p_z0 + p_side - 1, q.bounds.max_voxel.z); z++)
            for (int x = std::max(p_x0, q.bounds.min_voxel.x); x <= std::min(p_x0 + p_side - 1, q.bounds.max_voxel.x); x++) mark(x, z);
    }
    for (const auto &column : removed_) mark((int)(column.first >> 32), (int)(int32_t)column.first);
    for (const auto &column : layers_) mark((int)(column.first >> 32), (int)(int32_t)column.first);
    for (const auto &sample : overrides()) mark((int)((sample.first >> 42) & 0x1FFFFF) - (1 << 20), (int)(sample.first & 0x1FFFFF) - (1 << 20)); // see pack()
    return out;
}

float VividVoxelEdits::laid_at(int p_x, int p_y, int p_z) const {
    const auto put_down = layers_.find(column_key(p_x, p_z));
    if (put_down == layers_.end()) return -1.0f;
    float time = -1.0f;
    for (const Span &s : put_down->second)
        if (s.solid && (float)p_y >= s.y0 && (float)p_y <= s.y1) time = std::max(time, s.time);
    return time;
}

float VividVoxelEdits::heap_base(int p_x, int p_z, float p_top) const {
    const auto put_down = layers_.find(column_key(p_x, p_z));
    if (put_down == layers_.end()) return p_top;
    float base = p_top; // layers begin a metre inside what they lie on
    for (auto s = put_down->second.rbegin(); s != put_down->second.rend(); ++s)
        if (s->solid && s->y1 > base - 0.6f && s->y0 + 1.0f < base) base = s->y0 + 1.0f;
    return base;
}

void VividVoxelEdits::cut_column(int p_x, int p_z, std::vector<std::pair<int, int>> &r_runs) const {
    auto take = [&](int a, int b) { // air in [a, b]
        for (size_t i = 0; i < r_runs.size() && a <= b;) {
            const std::pair<int, int> r = r_runs[i];
            if (r.second < a || r.first > b) { i++; continue; }
            const bool below = r.first < a, above = r.second > b;
            if (below) r_runs[i].second = a - 1;
            if (above) {
                if (below) r_runs.insert(r_runs.begin() + (ptrdiff_t)(++i), { b + 1, r.second });
                else r_runs[i].first = b + 1;
            }
            if (!below && !above) r_runs.erase(r_runs.begin() + (ptrdiff_t)i);
            else i++;
        }
    };
    std::lock_guard<std::mutex> lock(mutex);
    for (const Primitive &q : prims) {
        if (q.shape == PRIM_BLADE) continue;
        if (p_x < q.bounds.min_voxel.x || p_x > q.bounds.max_voxel.x || p_z < q.bounds.min_voxel.z || p_z > q.bounds.max_voxel.z) continue;
        float lo, hi;
        const Vector3 wide = q.shape == PRIM_CONE ? q.half : q.half + Vector3(1, 1, 1) * (2.0f * Primitive::SKIN);
        if (!column_span(q.center, wide, q.shape, q.inv_basis, (float)p_x, (float)p_z, lo, hi)) continue;
        // The span finds the samples, the density decides about the outermost ones: this must
        // agree with apply_to_grid sample by sample.
        int a = std::max(q.bounds.min_voxel.y, (int)std::ceil(lo - 0.01f)), b = std::min(q.bounds.max_voxel.y, (int)std::floor(hi + 0.01f));
        while (a <= b && q.cut(Vector3((float)p_x, (float)a, (float)p_z)) >= 0.0f) a++;
        while (a <= b && q.cut(Vector3((float)p_x, (float)b, (float)p_z)) >= 0.0f) b--;
        take(a, b);
    }
    const auto it = removed_.find(column_key(p_x, p_z));
    if (it != removed_.end()) for (const auto &r : it->second) take(r.y0, r.y1);
    if (!overrides().empty() && r_runs.size() > 0) {
        for (int y = r_runs.back().second; y >= (int)std::floor(std::min(floor_y, 1e6f)); y--) {
            const auto o = overrides().find(pack(p_x, y, p_z));
            if (o != overrides().end() && o->second < 0.0f) take(y, y);
        }
    }
    const auto put_down = layers_.find(column_key(p_x, p_z));
    if (put_down == layers_.end()) return;
    float lo = 1e9f, hi = -1e9f;
    for (const Span &s : put_down->second) {
        if (s.solid) { lo = std::min(lo, s.y0); hi = std::max(hi, s.y1); continue; }
        int a = (int)std::ceil(s.y0 - 0.01f), b = (int)std::floor(s.y1 + 0.01f);
        while (a <= b && s.density((float)a) >= 0.0f) a++;
        while (a <= b && s.density((float)b) >= 0.0f) b--;
        take(a, b);
    }
    for (int y = (int)std::floor(lo); y <= (int)std::ceil(hi) && lo <= hi; y++) {
        if (with_layers(put_down->second, prims, Vector3((float)p_x, (float)y, (float)p_z), -1.0f) < 0.0f) continue;
        size_t i = 0;
        while (i < r_runs.size() && r_runs[i].second < y - 1) i++;
        if (i == r_runs.size() || r_runs[i].first > y + 1) r_runs.insert(r_runs.begin() + (ptrdiff_t)i, { y, y });
        else { r_runs[i].first = std::min(r_runs[i].first, y); r_runs[i].second = std::max(r_runs[i].second, y); }
        if (i + 1 < r_runs.size() && r_runs[i + 1].first <= r_runs[i].second + 1) {
            r_runs[i].second = std::max(r_runs[i].second, r_runs[i + 1].second);
            r_runs.erase(r_runs.begin() + (ptrdiff_t)i + 1);
        }
    }
}

float VividVoxelEdits::required_floor_y() const {
    std::lock_guard<std::mutex> lock(mutex);
    return floor_y;
}

// Cross-chunk floor. Called by VividTerrainManager::_apply_brush on every chunk coupled to a
// brush, not only on the ones the brush actually wrote a lattice point into -- see the GRID
// FLOOR note in the header for why a chunk with no edits of its own can still need a deeper
// slab than its own relief asks for.
void VividVoxelEdits::require_floor_y(float p_world_y) {
    std::lock_guard<std::mutex> lock(mutex);
    if (p_world_y < floor_y) {
        floor_y = p_world_y;
        revision_counter++;
    }
}

void VividVoxelEdits::apply_to_grid(float *p_density, int p_size_xz, int p_size_y,
                                    const Vector3 &p_grid_origin, float p_scale_xz) const {
    if (!p_density || p_size_xz <= 0 || p_size_y <= 0 || p_scale_xz <= 0.0f) return;

    // Work on a snapshot: evaluating the brushes takes milliseconds, and the main thread waits on
    // this lock for every height it asks about.
    std::unique_lock<std::mutex> lock(mutex);
    if (overrides().empty() && prims.empty() && removed_.empty() && layers_.empty()) return;
    const Layers my_layers = layers_;
    const std::vector<Primitive> my_prims = prims;
    const Removed my_removed = removed_;
    const std::shared_ptr<const Overrides> my_overrides = overrides_;
    lock.unlock();

    // Primitives: evaluate the SDF at every grid sample inside the primitive's lattice AABB, at
    // the grid's own resolution (any scale_xz — a coarse LOD grid gets exact values, not just
    // the lattice points that happen to coincide with its samples).
    const float inv_scale = 1.0f / p_scale_xz;
    for (const Primitive &q : my_prims) {
        if (q.shape == PRIM_BLADE) continue;
        const VividEditBounds &b = q.bounds;
        const int x0 = std::max(0, (int)std::ceil(((float)b.min_voxel.x - p_grid_origin.x) * inv_scale - 1e-4f));
        const int x1 = std::min(p_size_xz - 1, (int)std::floor(((float)b.max_voxel.x - p_grid_origin.x) * inv_scale + 1e-4f));
        const int y0 = std::max(0, (int)std::ceil((float)b.min_voxel.y - p_grid_origin.y - 1e-4f));
        const int y1 = std::min(p_size_y - 1, (int)std::floor((float)b.max_voxel.y - p_grid_origin.y + 1e-4f));
        const int z0 = std::max(0, (int)std::ceil(((float)b.min_voxel.z - p_grid_origin.z) * inv_scale - 1e-4f));
        const int z1 = std::min(p_size_xz - 1, (int)std::floor(((float)b.max_voxel.z - p_grid_origin.z) * inv_scale + 1e-4f));
        for (int gz = z0; gz <= z1; gz++) {
            const float wz = p_grid_origin.z + (float)gz * p_scale_xz;
            for (int gy = y0; gy <= y1; gy++) {
                const float wy = p_grid_origin.y + (float)gy;
                float *row = p_density + (size_t)(gz * p_size_y + gy) * p_size_xz;
                for (int gx = x0; gx <= x1; gx++) {
                    const float v = q.cut(Vector3(p_grid_origin.x + (float)gx * p_scale_xz, wy, wz));
                    if (v < row[gx]) row[gx] = v; // hard CSG subtract
                }
            }
        }
    }
    for (const auto &kv : my_removed) {
        const float fx = ((float)(int32_t)(kv.first >> 32) - p_grid_origin.x) * inv_scale;
        const float fz = ((float)(int32_t)(uint32_t)kv.first - p_grid_origin.z) * inv_scale;
        const int gx = (int)std::lround(fx), gz = (int)std::lround(fz);
        if (gx < 0 || gx >= p_size_xz || gz < 0 || gz >= p_size_xz) continue;
        if (std::abs(fx - (float)gx) > 1e-3f || std::abs(fz - (float)gz) > 1e-3f) continue;
        for (const auto &r : kv.second) {
            const int y0 = std::max(0, (int)std::lround((float)r.y0 - p_grid_origin.y));
            const int y1 = std::min(p_size_y - 1, (int)std::lround((float)r.y1 - p_grid_origin.y));
            for (int gy = y0; gy <= y1; gy++) {
                float &d = p_density[(size_t)(gz * p_size_y + gy) * p_size_xz + gx];
                d = std::min(d, GONE);
            }
        }
    }
    // Where ground broke through solid rock the surface is half way to the sample that is gone,
    // or the piece would be born inside it.
    if (!my_removed.empty()) {
        const ptrdiff_t steps[6] = { 1, -1, p_size_xz, -p_size_xz, (ptrdiff_t)p_size_xz * p_size_y, -(ptrdiff_t)p_size_xz * p_size_y };
        for (int gz = 1; gz < p_size_xz - 1; gz++)
            for (int gy = 1; gy < p_size_y - 1; gy++) {
                float *row = p_density + (size_t)(gz * p_size_y + gy) * p_size_xz;
                for (int gx = 1; gx < p_size_xz - 1; gx++) {
                    if (row[gx] != GONE) continue;
                    for (const ptrdiff_t step : steps) row[gx + step] = std::min(row[gx + step], -GONE);
                }
            }
        for (const Primitive &q : my_prims) if (q.shape == PRIM_BLADE) q.blade().flatten(p_density, p_size_xz, p_size_y, p_grid_origin, p_scale_xz);
    }

    // Iterating the SPARSE SET and projecting each edit into the grid, rather than walking the
    // grid and querying the map per sample. A chunk grid is ~200k samples; a crater is a few
    // hundred edits. Walking the grid would be three orders of magnitude more hash lookups for
    // the same result.
    for (const auto &kv : *my_overrides) {
        // Unpack. Must mirror pack() exactly.
        const int64_t k = kv.first;
        const int wx = (int)((k >> 42) & 0x1FFFFF) - (1 << 20);
        const int wy = (int)((k >> 21) & 0x1FFFFF) - (1 << 20);
        const int wz = (int)(k & 0x1FFFFF) - (1 << 20);

        // World -> grid indices. Y is 1 unit per sample by construction (vertical seam rule).
        const float fx = ((float)wx - p_grid_origin.x) / p_scale_xz;
        const float fy = (float)wy - p_grid_origin.y;
        const float fz = ((float)wz - p_grid_origin.z) / p_scale_xz;

        const int gx = (int)std::lround(fx);
        const int gy = (int)std::lround(fy);
        const int gz = (int)std::lround(fz);
        if (gx < 0 || gx >= p_size_xz || gy < 0 || gy >= p_size_y || gz < 0 || gz >= p_size_xz) {
            continue; // edit belongs to a neighbouring chunk's grid
        }
        // Reject lattice points that do not actually land on this grid — a non-unit scale would
        // otherwise snap two distinct edits onto one sample.
        if (std::abs(fx - (float)gx) > 1e-3f || std::abs(fy - (float)gy) > 1e-3f ||
            std::abs(fz - (float)gz) > 1e-3f) {
            continue;
        }

        float &dst = p_density[(size_t)(gz * p_size_y + gy) * p_size_xz + gx];
        dst = std::min(dst, kv.second); // hard CSG subtract
    }

    // Last: a layer may put ground back where all of the above took it.
    for (const auto &kv : my_layers) {
        const float wx = (float)(int32_t)(kv.first >> 32), wz = (float)(int32_t)(uint32_t)kv.first;
        const float fx = (wx - p_grid_origin.x) * inv_scale, fz = (wz - p_grid_origin.z) * inv_scale;
        const int gx = (int)std::lround(fx), gz = (int)std::lround(fz);
        if (gx < 0 || gx >= p_size_xz || gz < 0 || gz >= p_size_xz) continue;
        if (std::abs(fx - (float)gx) > 1e-3f || std::abs(fz - (float)gz) > 1e-3f) continue;
        float lo = 1e9f, hi = -1e9f;
        for (const Span &s : kv.second) { lo = std::min(lo, s.y0); hi = std::max(hi, s.y1); }
        const int y0 = std::max(0, (int)std::floor(lo - p_grid_origin.y) - 2), y1 = std::min(p_size_y - 1, (int)std::ceil(hi - p_grid_origin.y) + 2);
        for (int gy = y0; gy <= y1; gy++) {
            float &d = p_density[(size_t)(gz * p_size_y + gy) * p_size_xz + gx];
            d = with_layers(kv.second, my_prims, Vector3(wx, p_grid_origin.y + (float)gy, wz), d);
        }
    }
}
