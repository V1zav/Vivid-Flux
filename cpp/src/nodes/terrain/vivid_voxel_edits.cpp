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
                                             const VividEditBounds &p_clip) {
    VividEditBounds b = sphere_bounds(p_center, p_radius);
    if (!clip_to(b, p_clip)) return b;

    std::lock_guard<std::mutex> lock(mutex);
    for (int z = b.min_voxel.z; z <= b.max_voxel.z; z++) {
        for (int y = b.min_voxel.y; y <= b.max_voxel.y; y++) {
            for (int x = b.min_voxel.x; x <= b.max_voxel.x; x++) {
                carve_at(x, y, z, sdf_sphere(Vector3((float)x, (float)y, (float)z), p_center, p_radius));
            }
        }
    }
    revision_counter++;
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
                                          const Basis &p_basis, const VividEditBounds &p_clip) {
    VividEditBounds b = box_bounds(p_center, p_half_extents, p_basis);
    if (!clip_to(b, p_clip)) return b;

    const Basis inv = p_basis.inverse();

    std::lock_guard<std::mutex> lock(mutex);
    for (int z = b.min_voxel.z; z <= b.max_voxel.z; z++) {
        for (int y = b.min_voxel.y; y <= b.max_voxel.y; y++) {
            for (int x = b.min_voxel.x; x <= b.max_voxel.x; x++) {
                const Vector3 local = inv.xform(Vector3((float)x, (float)y, (float)z) - p_center);
                carve_at(x, y, z, sdf_box_local(local, p_half_extents));
            }
        }
    }
    revision_counter++;
    return b;
}

bool VividVoxelEdits::is_empty() const {
    std::lock_guard<std::mutex> lock(mutex);
    return overrides.empty();
}

int VividVoxelEdits::edit_count() const {
    std::lock_guard<std::mutex> lock(mutex);
    return (int)overrides.size();
}

void VividVoxelEdits::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    overrides.clear();
    floor_y = 3.4028235e38f;
    revision_counter++;
}

uint32_t VividVoxelEdits::revision() const {
    std::lock_guard<std::mutex> lock(mutex);
    return revision_counter;
}

namespace {
constexpr uint32_t EDITS_MAGIC = 0x31454656u; // "VFE1" little-endian
constexpr uint32_t EDITS_VERSION = 1;
constexpr size_t EDITS_HEADER = 4 + 4 + 4 + 4;
constexpr size_t EDITS_RECORD = 8 + 4;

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
} // namespace

std::vector<uint8_t> VividVoxelEdits::serialize() const {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<uint8_t> out(EDITS_HEADER + overrides.size() * EDITS_RECORD);
    uint8_t *p = out.data();
    put<uint32_t>(p, EDITS_MAGIC);
    put<uint32_t>(p, EDITS_VERSION);
    put<float>(p, floor_y);
    put<uint32_t>(p, (uint32_t)overrides.size());
    for (const auto &kv : overrides) {
        put<int64_t>(p, kv.first);
        put<float>(p, kv.second);
    }
    return out;
}

bool VividVoxelEdits::deserialize(const uint8_t *p_data, size_t p_size) {
    if (!p_data || p_size < EDITS_HEADER) return false;
    const uint8_t *p = p_data;
    if (get<uint32_t>(p) != EDITS_MAGIC) return false;
    if (get<uint32_t>(p) != EDITS_VERSION) return false;
    const float floor = get<float>(p);
    const uint32_t count = get<uint32_t>(p);
    if (p_size != EDITS_HEADER + (size_t)count * EDITS_RECORD) return false;

    std::unordered_map<int64_t, float> loaded;
    loaded.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        const int64_t key = get<int64_t>(p);
        const float v = get<float>(p);
        if (!std::isfinite(v)) return false;
        loaded[key] = v;
    }

    std::lock_guard<std::mutex> lock(mutex);
    overrides.swap(loaded);
    floor_y = floor;
    revision_counter++;
    return true;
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

    std::lock_guard<std::mutex> lock(mutex);
    if (overrides.empty()) return;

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
