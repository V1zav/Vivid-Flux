#include "vivid_voxel_edits.h"

#include <algorithm>
#include <cmath>
#include <cstring>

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

void VividVoxelEdits::carve_at(int x, int y, int z, float v) {
    if ((float)y < floor_y) floor_y = (float)y;
    const int64_t key = pack(x, y, z);
    auto it = overrides.find(key);
    if (it == overrides.end()) {
        overrides.emplace(key, v);
    } else if (v < it->second) {
        // Deeper carve wins. min() keeps overlapping brushes order-independent and idempotent:
        // firing the same spell twice at the same spot must not deepen the crater.
        it->second = v;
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
                                             const VividEditBounds &p_clip, double p_time) {
    VividEditBounds b = sphere_bounds(p_center, p_radius);
    if (!clip_to(b, p_clip)) return b;

    Primitive prim;
    prim.shape = PRIM_SPHERE;
    prim.center = p_center;
    prim.half = Vector3(p_radius, p_radius, p_radius);
    prim.bounds = b;
    prim.time = p_time;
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
                                          double p_time) {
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
    std::lock_guard<std::mutex> lock(mutex);
    add_primitive(prim);
    return b;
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

bool VividVoxelEdits::add_run(const Run &p_run) {
    if (removed_.use_count() > 1) removed_ = std::make_shared<Removed>(*removed_);
    auto &column = (*removed_)[column_key(p_run.x, p_run.z)];
    for (const auto &r : column) {
        if (r.first <= p_run.y0 && r.second >= p_run.y1) return false;
    }
    column.emplace_back(p_run.y0, p_run.y1);
    removed_count++;
    if ((float)(p_run.y0 - 1) < floor_y) floor_y = (float)(p_run.y0 - 1);
    return true;
}

VividEditBounds VividVoxelEdits::remove_runs(const std::vector<Run> &p_runs, const VividEditBounds &p_clip) {
    VividEditBounds b;
    std::lock_guard<std::mutex> lock(mutex);
    for (const Run &r : p_runs) {
        if (p_clip.valid && (r.x < p_clip.min_voxel.x || r.x > p_clip.max_voxel.x ||
                             r.z < p_clip.min_voxel.z || r.z > p_clip.max_voxel.z)) continue;
        if (!add_run(r)) continue;
        const Vector3i lo(r.x - 1, r.y0 - 1, r.z - 1), hi(r.x + 1, r.y1 + 1, r.z + 1);
        if (!b.valid) { b.min_voxel = lo; b.max_voxel = hi; b.valid = true; continue; }
        b.min_voxel = Vector3i(std::min(b.min_voxel.x, lo.x), std::min(b.min_voxel.y, lo.y), std::min(b.min_voxel.z, lo.z));
        b.max_voxel = Vector3i(std::max(b.max_voxel.x, hi.x), std::max(b.max_voxel.y, hi.y), std::max(b.max_voxel.z, hi.z));
    }
    if (b.valid) revision_counter++;
    return b;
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
        if (std::abs(q.sdf(p_point)) < SURFACE) t = (float)q.time;
    }
    return t;
}

PackedVector2Array VividVoxelEdits::cut_marks(const PackedVector3Array &p_vertices, float p_origin_x, float p_origin_z) const {
    PackedVector2Array out;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (prims.empty()) return out;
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

void VividVoxelEdits::copy_from(const VividVoxelEdits &p_other) {
    std::scoped_lock lock(mutex, p_other.mutex);
    prims = p_other.prims;
    overrides = p_other.overrides;
    removed_ = p_other.removed_;
    removed_count = p_other.removed_count;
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
    if (shape == PRIM_BOX) return sdf_box_local(inv_basis.xform(p - center), half);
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
    if ((float)p_prim.bounds.min_voxel.y < floor_y) floor_y = (float)p_prim.bounds.min_voxel.y;
    prims.push_back(p_prim);
    if (p_prim.time > latest_time_) latest_time_ = p_prim.time;
    if ((int)prims.size() > MAX_PRIMITIVES) bake_locked();
    revision_counter++;
}

void VividVoxelEdits::bake_locked() {
    for (const Primitive &q : prims) {
        const VividEditBounds &b = q.bounds;
        for (int z = b.min_voxel.z; z <= b.max_voxel.z; z++) {
            for (int y = b.min_voxel.y; y <= b.max_voxel.y; y++) {
                for (int x = b.min_voxel.x; x <= b.max_voxel.x; x++) {
                    carve_at(x, y, z, q.cut(Vector3((float)x, (float)y, (float)z)));
                }
            }
        }
    }
    prims.clear();
}

void VividVoxelEdits::bake_primitives() {
    std::lock_guard<std::mutex> lock(mutex);
    if (prims.empty()) return;
    bake_locked();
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
    return overrides.empty() && prims.empty() && removed().empty();
}

int VividVoxelEdits::edit_count() const {
    std::lock_guard<std::mutex> lock(mutex);
    return (int)(overrides.size() + prims.size() + removed_count);
}

void VividVoxelEdits::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    overrides.clear();
    prims.clear();
    removed_ = std::make_shared<Removed>();
    removed_count = 0;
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
constexpr size_t EDITS_HEADER_V1 = 4 + 4 + 4 + 4;
constexpr size_t EDITS_HEADER_V2 = 4 + 4 + 4 + 4 + 4;
constexpr size_t EDITS_HEADER_V3 = 4 + 4 + 4 + 8 + 4 + 4;
constexpr size_t EDITS_HEADER_V4 = EDITS_HEADER_V3 + 4;
constexpr size_t EDITS_RUN_RECORD = 4 * 4;
constexpr size_t EDITS_RECORD = 8 + 4;
constexpr size_t EDITS_PRIM_RECORD_V2 = 4 + 12 + 12 + 36 + 24;
constexpr size_t EDITS_PRIM_RECORD_V3 = EDITS_PRIM_RECORD_V2 + 8;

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
    std::vector<uint8_t> out(EDITS_HEADER_V4 + prims.size() * EDITS_PRIM_RECORD_V3 +
                             overrides.size() * EDITS_RECORD + removed_count * EDITS_RUN_RECORD);
    uint8_t *p = out.data();
    put<uint32_t>(p, EDITS_MAGIC_V4);
    put<uint32_t>(p, 4u);
    put<float>(p, floor_y);
    put<double>(p, latest_time_);
    put<uint32_t>(p, (uint32_t)prims.size());
    put<uint32_t>(p, (uint32_t)overrides.size());
    put<uint32_t>(p, (uint32_t)removed_count);
    for (const Primitive &q : prims) {
        put<uint32_t>(p, q.shape);
        for (int i = 0; i < 3; i++) put<float>(p, q.center[i]);
        for (int i = 0; i < 3; i++) put<float>(p, q.half[i]);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) put<float>(p, q.basis[r][c]);
        put<int32_t>(p, q.bounds.min_voxel.x); put<int32_t>(p, q.bounds.min_voxel.y); put<int32_t>(p, q.bounds.min_voxel.z);
        put<int32_t>(p, q.bounds.max_voxel.x); put<int32_t>(p, q.bounds.max_voxel.y); put<int32_t>(p, q.bounds.max_voxel.z);
        put<double>(p, q.time);
    }
    for (const auto &kv : overrides) {
        put<int64_t>(p, kv.first);
        put<float>(p, kv.second);
    }
    for (const auto &kv : removed()) {
        for (const auto &r : kv.second) {
            put<int32_t>(p, (int32_t)(kv.first >> 32));
            put<int32_t>(p, (int32_t)(uint32_t)kv.first);
            put<int32_t>(p, r.first);
            put<int32_t>(p, r.second);
        }
    }
    return out;
}

bool VividVoxelEdits::deserialize(const uint8_t *p_data, size_t p_size) {
    if (!p_data || p_size < EDITS_HEADER_V1) return false;
    const uint8_t *p = p_data;
    const uint32_t magic = get<uint32_t>(p);
    const uint32_t version = get<uint32_t>(p);
    const float floor = get<float>(p);

    uint32_t prim_count = 0, count = 0, run_count = 0;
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
    } else if ((magic == EDITS_MAGIC_V3 && version == 3) || (magic == EDITS_MAGIC_V4 && version == 4)) {
        const bool v4 = version == 4;
        const size_t header = v4 ? EDITS_HEADER_V4 : EDITS_HEADER_V3;
        if (p_size < header) return false;
        latest = get<double>(p);
        prim_count = get<uint32_t>(p);
        count = get<uint32_t>(p);
        if (v4) run_count = get<uint32_t>(p);
        has_times = true;
        if (!std::isfinite(latest) ||
            p_size != header + (size_t)prim_count * EDITS_PRIM_RECORD_V3 + (size_t)count * EDITS_RECORD +
                              (size_t)run_count * EDITS_RUN_RECORD) {
            return false;
        }
    } else {
        return false;
    }

    std::vector<Primitive> loaded_prims;
    loaded_prims.reserve(prim_count);
    for (uint32_t i = 0; i < prim_count; i++) {
        Primitive q;
        q.shape = get<uint32_t>(p);
        if (q.shape > PRIM_CONE) return false;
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
        q.bounds.valid = q.bounds.min_voxel.x <= q.bounds.max_voxel.x &&
                         q.bounds.min_voxel.y <= q.bounds.max_voxel.y &&
                         q.bounds.min_voxel.z <= q.bounds.max_voxel.z;
        if (!q.bounds.valid || !finite3(q.center) || !finite3(q.half) || !finite3(q.basis[0]) ||
            !finite3(q.basis[1]) || !finite3(q.basis[2]) || q.half.x <= 0.0f) {
            return false;
        }
        q.inv_basis = q.basis.inverse();
        loaded_prims.push_back(q);
    }

    std::unordered_map<int64_t, float> loaded;
    loaded.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        const int64_t key = get<int64_t>(p);
        const float v = get<float>(p);
        if (!std::isfinite(v)) return false;
        loaded[key] = v;
    }

    std::vector<Run> runs(run_count);
    for (Run &r : runs) {
        r.x = get<int32_t>(p); r.z = get<int32_t>(p); r.y0 = get<int32_t>(p); r.y1 = get<int32_t>(p);
        if (r.y0 > r.y1) return false;
    }

    std::lock_guard<std::mutex> lock(mutex);
    removed_ = std::make_shared<Removed>();
    removed_count = 0;
    for (const Run &r : runs) add_run(r);
    overrides.swap(loaded);
    prims.swap(loaded_prims);
    latest_time_ = latest;
    for (const Primitive &q : prims) latest_time_ = std::max(latest_time_, q.time);
    floor_y = floor;
    revision_counter++;
    return true;
}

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

float VividVoxelEdits::carve_height(float p_x, float p_z, float p_height) const {
    std::lock_guard<std::mutex> lock(mutex);
    float h = p_height;
    for (int pass = 0; pass < 8; pass++) {
        bool changed = false;
        for (const Primitive &q : prims) {
            // Only where this chunk's copy of the brush was allowed to write (clipped AABB).
            if (p_x < (float)q.bounds.min_voxel.x || p_x > (float)q.bounds.max_voxel.x ||
                p_z < (float)q.bounds.min_voxel.z || p_z > (float)q.bounds.max_voxel.z) {
                continue;
            }
            float lo, hi;
            if (!column_span(q.center, q.half, q.shape, q.inv_basis, p_x, p_z, lo, hi)) continue;
            if (lo < h - 1e-4f && h <= hi + 1e-4f) {
                h = lo;
                changed = true;
            }
        }
        if (!removed().empty()) {
            const auto it = removed().find(column_key((int)std::lround(p_x), (int)std::lround(p_z)));
            if (it != removed().end()) {
                // The sample under a run is air (that is what cut it off), so the next pass
                // finds the brush that contains it and drops to the real ground.
                for (const auto &r : it->second) {
                    // Cave noise can leave the topmost samples of a column empty: allow for that.
                    if (h >= (float)r.first && h < (float)r.second + 4.0f) { h = (float)(r.first - 1); changed = true; }
                }
            }
        }
        if (!changed) break;
    }
    return h;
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
    const auto it = removed().find(column_key(p_x, p_z));
    if (it != removed().end()) for (const auto &r : it->second) take(r.first, r.second);
    if (!overrides.empty() && r_runs.size() > 0) {
        for (int y = r_runs.back().second; y >= (int)std::floor(std::min(floor_y, 1e6f)); y--) {
            const auto o = overrides.find(pack(p_x, y, p_z));
            if (o != overrides.end() && o->second < 0.0f) take(y, y);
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
    if (overrides.empty() && prims.empty() && removed().empty()) return;
    const std::vector<Primitive> my_prims = prims;
    const std::shared_ptr<const Removed> my_removed = removed_;
    if (overrides.empty()) lock.unlock();

    // Primitives: evaluate the SDF at every grid sample inside the primitive's lattice AABB, at
    // the grid's own resolution (any scale_xz — a coarse LOD grid gets exact values, not just
    // the lattice points that happen to coincide with its samples).
    const float inv_scale = 1.0f / p_scale_xz;
    for (const Primitive &q : my_prims) {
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
    for (const auto &kv : *my_removed) {
        const float fx = ((float)(int32_t)(kv.first >> 32) - p_grid_origin.x) * inv_scale;
        const float fz = ((float)(int32_t)(uint32_t)kv.first - p_grid_origin.z) * inv_scale;
        const int gx = (int)std::lround(fx), gz = (int)std::lround(fz);
        if (gx < 0 || gx >= p_size_xz || gz < 0 || gz >= p_size_xz) continue;
        if (std::abs(fx - (float)gx) > 1e-3f || std::abs(fz - (float)gz) > 1e-3f) continue;
        for (const auto &r : kv.second) {
            const int y0 = std::max(0, (int)std::lround((float)r.first - p_grid_origin.y));
            const int y1 = std::min(p_size_y - 1, (int)std::lround((float)r.second - p_grid_origin.y));
            for (int gy = y0; gy <= y1; gy++) {
                float &d = p_density[(size_t)(gz * p_size_y + gy) * p_size_xz + gx];
                d = std::min(d, -1.0f);
            }
        }
    }
    if (!lock.owns_lock()) return;

    // Iterating the SPARSE SET and projecting each edit into the grid, rather than walking the
    // grid and querying the map per sample. A chunk grid is ~200k samples; a crater is a few
    // hundred edits. Walking the grid would be three orders of magnitude more hash lookups for
    // the same result.
    for (const auto &kv : overrides) {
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
}
