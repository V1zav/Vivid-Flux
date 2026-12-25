#ifndef VIVID_VOXEL_EDITS_H
#define VIVID_VOXEL_EDITS_H

// VividVoxelEdits — the player's deformations, as a sparse override on top of the analytic
// density field. Replaces the old `std::unordered_map<uint32_t, uint8_t> voxel_data`.
//
// TWO THINGS CHANGE VERSUS THE OLD LAYER, AND BOTH MATTER:
//
// 1. VALUES ARE SIGNED DISTANCES, NOT A MATERIAL BYTE. The old layer stored VOXEL_AIR and the
//    mesher slammed the density to a flat -1.0 at those samples. That is a binary mask: the
//    iso-surface can then only pass through the middle of a cell, so a crater comes out
//    stair-stepped and Surface Nets has no gradient to snap a crease to. Storing the brush's
//    own signed distance gives QEF real Hermite data at the cut, which is the whole reason the
//    sharp-feature snap exists. A blade cut lands as a flat face with a hard rim, not a
//    quantised staircase.
//
// 2. KEYS ARE WORLD VOXEL COORDINATES, NOT GRID INDICES. The old key was
//    x + y*full_res + z*full_res^2 where y was an index into a grid whose origin
//    (world_offset.y) is derived per chunk from that chunk's own relief. An edit was therefore
//    only meaningful relative to a grid placement that the sampler is free to recompute.
//    World coordinates are stable under re-placement, survive save/load, and let a brush that
//    straddles a chunk border write the same lattice points from either side.
//
// COMBINE RULE IS HARD CSG, DELIBERATELY. Carving is density = min(density, brush_sdf), never a
// smooth-min. A smooth blend rounds the rim, which is exactly the "polygonal soap" look the
// cel-shaded art direction rejects: the gradient discontinuity where the brush surface meets
// untouched rock IS the chiselled edge, and smoothing it away deletes the feature QEF snaps to.
//
// X/Z lattice spacing is chunk_size/(full_res-1), which is 1.0 everywhere in this project
// (full_res == chunk_size + 1), so the lattice is integer world coordinates. apply_to_grid()
// takes the scale explicitly rather than assuming it.
//
// Worker-thread safe: apply_to_grid() takes the lock and touches nothing but POD.
//
// STORAGE = PRIMITIVES (EDIT-PRIM, 2026-12-20). A brush is stored as the shape itself (sphere /
// oriented box + the lattice AABB it may write, clipped to the chunk) and its SDF is evaluated
// at apply time, at whatever resolution the grid has. It used to be stored as one SDF sample
// per lattice point: a radius-3 sphere was ~2.5k entries per chunk, a 50 m crater would have
// been millions, and a coarse LOD grid could only use the lattice points that happened to land
// on it. Now any brush is one record, and the same record serves a full-detail grid, a step-4
// LOD grid, or a far heightmap.
//   Lattice samples still exist as the second representation: blobs saved before EDIT-PRIM
//   load into it, and when a chunk accumulates more than MAX_PRIMITIVES brushes they are baked
//   into it (bounded apply cost: sum of brush volumes instead of an unbounded list).
//   At scale 1 both representations give identical grids (unit test edits.bake_equivalent).

#include "vivid_column_table.h"
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector3i.hpp>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <unordered_set>
#include <vector>

namespace godot {

// World-space AABB of lattice points an edit touched, in integer voxel coordinates.
struct VividEditBounds {
    Vector3i min_voxel;
    Vector3i max_voxel; // inclusive
    bool valid = false;
};

class VividVoxelEdits {
public:
    // ===== BRUSHES (hard CSG subtract) =====
    // Each returns the lattice AABB actually written, so the caller can mark the bricks that
    // intersect it dirty without re-deriving the brush's footprint.

    // p_clip, when valid, restricts the write to that lattice AABB and the returned bounds are
    // the CLIPPED region -- what was actually written. A chunk passes its own sampled region so
    // that it stores only lattice points it can ever read back. Without it, every chunk a brush
    // is coupled to keeps the whole brush, and apply_to_grid walks the entire override map on
    // every remesh of that chunk, forever, for samples that are not in its grid.

    // Explosion / spell impact. Sphere SDF: smooth surface, hard rim where it meets rock.
    // p_time: world-clock seconds when the brush landed (EDIT-TIME, VividTerrainManager's
    // world clock). Stored with the primitive; the basis for rewinding edits later.
    VividEditBounds carve_sphere(const Vector3 &p_center, float p_radius,
                                 const VividEditBounds &p_clip = VividEditBounds(),
                                 double p_time = 0.0, uint32_t p_cause = 0);

    // Blade cut / slab removal. Box SDF: flat faces, hard 90-degree edges. This is the brush the
    // art direction wants for weapon cuts — a sphere can only ever leave a rounded crater,
    // however sharp the mesher is.
    //
    // p_basis orients the box. An axis-aligned slab would still prove the EDGE is hard, but a
    // cut you cannot aim is useless for judging how a slash reads against a rock face, which is
    // the thing being evaluated. Identity basis gives the axis-aligned case.
    VividEditBounds carve_box(const Vector3 &p_center, const Vector3 &p_half_extents,
                              const Basis &p_basis = Basis(),
                              const VividEditBounds &p_clip = VividEditBounds(),
                              double p_time = 0.0, uint32_t p_cause = 0);

    // BLADE: a cut with no width. It takes no sample away, it parts the samples on its two sides:
    // what it separates from the bedrock breaks off standing exactly where it stood, and both faces
    // lie in the plane. Its normal is column 1 of p_basis, p_half its reach along columns 0 and 2.
    // A slit that parts nothing yet stays recorded: the next one may meet it.
    struct Blade {
        Vector3 center, normal, along, across;
        float reach_along = 0.0f, reach_across = 0.0f;
        double time = 0.0;
        // Signed distance from the plane; the sample at exactly 0 belongs to the upper side.
        float side(const Vector3 &p) const { return normal.dot(p - center); }
        bool covers(const Vector3 &p) const {
            const Vector3 d = p - center;
            return std::abs(along.dot(d)) <= reach_along && std::abs(across.dot(d)) <= reach_across;
        }
        // Does it pass between two neighbouring samples?
        bool parts(const Vector3 &a, const Vector3 &b) const {
            const float da = side(a), db = side(b);
            return (da >= 0.0f) != (db >= 0.0f) && covers(a + (b - a) * (da / (da - db)));
        }
        // Moves the surface into the plane where only one side of it is still there. Samples of the
        // value GONE were taken out whole and say nothing about where the surface was.
        void flatten(float *p_density, int p_size_xz, int p_size_y, const Vector3 &p_origin, float p_scale) const;
    };
    static constexpr float GONE = -1.0f;
    static VividEditBounds blade_bounds(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis);
    VividEditBounds part(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis,
                         const VividEditBounds &p_clip = VividEditBounds(), double p_time = 0.0, uint32_t p_cause = 0);
    std::vector<Blade> blades() const;

    // FISSURE: a stretch of a crack. Basis: along, across, out of the ground. Half extents: length,
    // width at the surface, depth; p_center is on the surface and as much is cut above it.
    // Narrows to WEDGE_TIP at the bottom, or it would slip between the samples.
    static VividEditBounds wedge_bounds(const Vector3 &p_center, const Vector3 &p_half, const Basis &p_basis);
    VividEditBounds carve_wedge(const Vector3 &p_center, const Vector3 &p_half, const Basis &p_basis,
                                const VividEditBounds &p_clip = VividEditBounds(), double p_time = 0.0, uint32_t p_cause = 0);
    static constexpr float WEDGE_TIP = 0.55f;

    // Slumped pit in loose ground: everything above a cone of the given slope opening upwards
    // from p_apex, up to p_height above it (ground that cannot stand steeper slides in).
    VividEditBounds carve_cone(const Vector3 &p_apex, float p_slope, float p_height,
                               const VividEditBounds &p_clip = VividEditBounds(),
                               double p_time = 0.0);
    static VividEditBounds cone_bounds(const Vector3 &p_apex, float p_slope, float p_height);

    // ===== DETACHED PIECES (ISLANDS, 2026-12-22) =====
    // Solid lattice samples (x, y0..y1, z) that broke off and now live as a rigid body: air here
    // from now on. Runs per column, because a cut-off hilltop is tens of thousands of samples
    // but only a few thousand columns. Exact at any step (grids share the integer lattice) and
    // consulted by carve_height, so a felled hill is gone from the far mesh too.
    struct Run {
        int32_t x = 0, z = 0, y0 = 0, y1 = 0; // inclusive
        uint32_t cause = 0;
    };
    VividEditBounds remove_runs(const std::vector<Run> &p_runs, double p_time,
                                const VividEditBounds &p_clip = VividEditBounds());

    // ===== REWIND (EDIT-REWIND) =====
    // Forgets everything that happened after p_time: the land of that moment. Every record carries
    // its time, a baked brush too (see baked_). Returns the box that changed.
    VividEditBounds rewind(double p_time);

    // CAUSE: every record also carries the number of the blow it comes from, whether the blow did it
    // itself or a stone it set free did it a minute later (vivid_history.h). 0 = nobody knows: a save
    // older than version 7. What belongs together goes back together, and the neighbours stay.
    // Forgets what these blows (sorted) did after p_time.
    VividEditBounds undo(const std::vector<uint32_t> &p_causes, double p_time);
    // Everything recorded after p_time that comes within p_radius of p_centre (p_radius < 0: anywhere).
    struct Deed { uint32_t cause; float time; bool operator<(const Deed &o) const { return cause != o.cause ? cause < o.cause : time < o.time; } };
    std::vector<Deed> done_after(double p_time, const Vector3 &p_centre = Vector3(), float p_radius = -1.0f) const; // sorted, no doubles
    uint32_t newest_cause() const;

    // Saves older than version 6 were written when a chunk missed every brush that landed while it
    // was not in the scene: a neighbour answers for its own columns (p_owned) and for the brushes.
    void adopt(const VividVoxelEdits &p_owner, const VividEditBounds &p_owned, const VividEditBounds &p_clip);

    // ===== LAYERS (EDIT-LAYER, 2026-12-22) =====
    // Ground that was put down (a heap of dirt that merged with the land) or pressed in (the print
    // of a boulder): one vertical span per lattice column, with fractional ends so the surface
    // stays smooth. Unlike every other edit a layer can ADD ground, so order matters: a cut takes
    // away only the layers that are older than it. Same lattice rule as Run.
    struct Layer {
        int32_t x = 0, z = 0;
        float y0 = 0.0f, y1 = 0.0f;
        bool solid = false; // true: ground is added in the span, false: it is taken out
        uint32_t cause = 0;
    };
    VividEditBounds add_layers(const std::vector<Layer> &p_layers, double p_time,
                               const VividEditBounds &p_clip = VividEditBounds());
    // Where the ground put down on column (x, z) begins, if what lies at p_top is such; else p_top.
    float heap_base(int p_x, int p_z, float p_top) const;
    // World time at which the ground at this lattice point was put down, or -1 if it always was there.
    float laid_at(int p_x, int p_y, int p_z) const;
    // The highest world Y the density grid must reach because of added ground, or -FLT_MAX.
    float required_ceiling_y() const;

    // Takes everything removed in column (x, z) out of its solid runs [y0, y1], bottom first, and
    // adds what was put down there.
    void cut_column(int p_x, int p_z, std::vector<std::pair<int, int>> &r_runs) const;

    // World-clock time of the newest cut whose surface passes through this point, or -1.
    // The shader keeps snow that fell earlier off such a surface.
    float cut_time_at(const Vector3 &p_point) const;

    // The same for a whole mesh, as a vertex attribute: (1, time) on a cut, (0, 0) elsewhere.
    // Empty when there is nothing to mark. Vertices are chunk-local in X/Z, world in Y.
    PackedVector2Array cut_marks(const PackedVector3Array &p_vertices, float p_origin_x, float p_origin_z) const;

    // Replaces this store with a copy of another one (a worker's private snapshot).
    void copy_from(const VividVoxelEdits &p_other);

    // Adds the other store's brushes that reach this box: they shaped the surface there, and
    // cut_time_at has to know them.
    void add_brushes_from(const VividVoxelEdits &p_other, const VividEditBounds &p_box);

    // Drops all but the newest brushes. For a store that only answers cut_time_at.
    void keep_newest(int p_count);

    // ===== FOOTPRINT =====
    // The lattice AABB a brush WOULD write, without writing it. The manager needs a brush's
    // reach before it carves anything, in order to decide which chunks are coupled to it.
    // carve_sphere / carve_box are defined in terms of these, so the coupling test and the
    // carve can never disagree about how far a brush reaches -- which for an ORIENTED box is
    // not something you can read off the half-extents.
    static VividEditBounds sphere_bounds(const Vector3 &p_center, float p_radius);
    static VividEditBounds box_bounds(const Vector3 &p_center, const Vector3 &p_half_extents,
                                      const Basis &p_basis = Basis());

    // ===== READ =====
    bool is_empty() const;
    // Stored records: primitives + baked lattice samples.
    int edit_count() const;
    int primitive_count() const;
    // Latest brush time ever added to this store (survives baking and save/load). The world
    // clock is raised to at least this on restore, so a brush after a crash-without-clock-save
    // can never be stamped EARLIER than one already on disk.
    double latest_time() const;
    // Stamp of primitive i (tests / future rewind). 0 for out-of-range.
    double primitive_time(int p_index) const;
    // Bakes every primitive into lattice samples (identical result at scale 1). Called
    // automatically past MAX_PRIMITIVES; public for tests.
    void bake_primitives(int p_keep = 0); // all but the newest p_keep
    static const int MAX_PRIMITIVES = 512, KEEP_PRIMITIVES = 256; // blades are never baked
    // Baked brushes a chunk remembers, to be able to take one back. A hundred bytes each and read by
    // nothing but undo(); past the limit the older half stays in the land for good.
    static const int MAX_BAKED = 4096;
    int baked_count() const;

    // ===== GRID FLOOR (cross-chunk invariant) =====
    // The lowest world Y this chunk's density grid must reach, or +FLT_MAX when untouched.
    // The sampler needs it because the grid is a finite slab: it must be told to reach below
    // the deepest excavation, or the player digs straight out of the bottom of the world.
    //
    // WHY THIS IS NOT "the deepest edit in this chunk". Two chunks that share a border also
    // share the cells their seam is built from -- each samples 2*step halo cells into the
    // other. If they disagree on where the slab stops, the deeper one meshes cells the
    // shallower one has no samples for at all, so the seam plane below the shallow floor is
    // covered from at most one side. Where an excavation has put a surface down there, that is
    // a hole in the floor of the shaft, one cell wide, running along the chunk border. You fall
    // through it.
    //
    // The floor is therefore a property of the EXCAVATION, not of the chunk: the manager lowers
    // it, through require_floor_y(), on every chunk whose grid can SEE the brush -- including
    // chunks the brush wrote no lattice point into.
    float required_floor_y() const;

    // Lowers the floor without carving anything. Monotonic by construction, so a later and
    // shallower brush can never raise it back and re-open a hole under a shaft that is still
    // there.
    void require_floor_y(float p_world_y);

    // Applies every stored override to a density grid, in place.
    // grid layout matches VividVoxelGrid: index = (z * size_y + y) * size_xz + x.
    // grid_origin is the WORLD position of sample (0,0,0); scale_xz is world units per X/Z
    // sample (Y is always 1.0). Writes through a raw pointer — Packed array set() is a
    // GDExtension boundary ptrcall, and an edit-heavy chunk would pay one per sample.
    void apply_to_grid(float *p_density, int p_size_xz, int p_size_y,
                       const Vector3 &p_grid_origin, float p_scale_xz) const;

    void clear();

    // ===== SECOND REPRESENTATION: HEIGHTMAP (EDIT-HM, 2026-12-20) =====
    // The surface height at world (x, z) of a heightfield whose surface was p_height, after all
    // edits: the topmost sample cut_column leaves, and how far above it the brushes let the ground
    // reach. A brush entirely below the surface is a cave and does not change the height. Used by
    // chunks that render a heightmap instead of voxels, so a spell landing far away is visible.
    float carve_height(float p_x, float p_z, float p_height) const;
    // Which columns of a square any record may have changed (1), row by row along x: where it says 0,
    // carve_height gives back what it got. For whoever asks a whole chunk, column by column.
    std::vector<uint8_t> touched_columns(int p_x0, int p_z0, int p_side) const;

    // ===== REVISION (EDIT-REV) =====
    // Bumped by every change to the stored state: a carve that wrote anything, a floor that
    // actually moved, clear(), deserialize(). A mesh built from this store is stamped with the
    // revision read at the START of meshing (see generate_voxel_mesh_data). Edits only ever
    // deepen (min), so a mesh labelled with an older revision than it actually saw is merely
    // re-done, never wrong; a mesh labelled newer than it saw is impossible by that ordering.
    // Consumers: brick collision bookkeeping (which dirty bricks a mesh has covered) and
    // persistence (whether the chunk has unsaved edits).
    uint32_t revision() const;

    // ===== PERSISTENCE (EDIT-PERSIST) =====
    // Version 7 ('VFE7') = version 6 + u32 cause in every primitive, run and layer, and after the layer
    // count: u32 baked brushes, u32 rooted samples; they follow the layers (as primitives and samples).
    // Version 6 ('VFE6') = version 5 + f32 time in every run.
    // Version 5 ('VFE5') = version 4 + u32 layer count after the run count, and the layers
    // (i32 x, z, f32 y0, y1, time, u32 solid) at the end.
    // Version 4 ('VFE4') = version 3 + u32 run count after the sample count, and the runs
    // (i32 x, z, y0, y1) at the end.
    // Flat little-endian blob, version 3: magic 'VFE3', u32 version, f32 floor_y,
    // f64 latest_time, u32 primitive count, u32 sample count, then primitives (u32 shape,
    // f32 centre[3], f32 half[3], f32 basis[9], i32 bounds[6], f64 time) and samples
    // (i64 packed key, f32 value). Versions 1 ('VFE1': samples only) and 2 ('VFE2': no
    // times — loaded with time 0) are still read. Godot-free on purpose: compression and
    // file I/O belong to the caller.
    std::vector<uint8_t> serialize() const;
    // Replaces the whole store. Rejects anything that is not a well-formed v1/v2 blob and
    // leaves the store untouched in that case.
    // r_version: of the blob.
    bool deserialize(const uint8_t *p_data, size_t p_size, uint32_t *r_version = nullptr);

private:
    // Packs a world voxel coordinate into one key. 21 bits per axis, signed, biased — covers
    // +/-1,048,576 world units per axis, far past any streamed range.
    static inline int64_t pack(int x, int y, int z) {
        return ((int64_t)(x + (1 << 20)) << 42) |
               ((int64_t)(y + (1 << 20)) << 21) |
               (int64_t)(z + (1 << 20));
    }

    // Writes v at the lattice point if it carves MORE than what is already there.
    // min() is what makes repeated overlapping brushes idempotent and order-independent.

    enum PrimShape : uint32_t { PRIM_SPHERE = 0, PRIM_BOX = 1, PRIM_CONE = 2, PRIM_BLADE = 3, PRIM_WEDGE = 4 };
    struct Primitive {
        uint32_t shape = PRIM_SPHERE;
        Vector3 center;
        Vector3 half;          // sphere: x = radius; cone: x = slope, y = height, centre = apex
        Basis basis;           // box orientation
        Basis inv_basis;       // derived, not stored
        VividEditBounds bounds; // lattice AABB this primitive may write (already clipped)
        double time = 0.0;      // world-clock seconds (EDIT-TIME); not part of same_as()
        uint32_t cause = 0;     // nor is this
        float sdf(const Vector3 &p) const;
        // The density a brush leaves behind. SKIN: a sample exactly on the brush surface is air.
        // At density 0 it meshed as a fin of no thickness: invisible, and it held up the very
        // piece that had been cut free.
        static constexpr float SKIN = 0.002f;
        float cut(const Vector3 &p) const { return sdf(p) - SKIN; }
        // [lo, hi] of world Y the brush covers in a column.
        bool span(float x, float z, float &lo, float &hi) const;
        Blade blade() const { return { center, basis.get_column(1), basis.get_column(0), basis.get_column(2), half.x, half.z, time }; }
        bool same_as(const Primitive &o) const;
    };
    void add_primitive(Primitive &p_prim); // caller holds the lock
    void bake_locked(int p_keep);
    template <class Gone_> VividEditBounds forget(const Gone_ &p_gone); // caller holds the lock
    std::vector<Primitive> prims;
    double latest_time_ = 0.0;
    uint32_t newest_cause_ = 0;

    static inline int64_t column_key(int x, int z) { return ((int64_t)x << 32) | (uint32_t)z; }
    struct Gone { int32_t y0, y1; float time; uint32_t cause; };
    // column -> [y0, y1]. Shared between copies and cloned on write: a worker's snapshot of a
    // felled hill is thousands of columns, taken on the main thread.
    using Removed = ColumnTable<Gone>;
    Removed removed_;
    size_t removed_count = 0;
    bool add_run(const Run &p_run, float p_time); // caller holds the lock

    struct Span {
        float y0, y1, time;
        bool solid;
        uint32_t cause;
        // Density of the span alone: what a solid adds (max), what a hollow leaves (min).
        float density(float y) const {
            return solid ? std::min(y1 - y, y - y0) : std::max(y0 - y, y - y1) - Primitive::SKIN;
        }
    };
    // Oldest first within a column. Shared between copies like Removed.
    using Layers = ColumnTable<Span>;
    Layers layers_;
    size_t layer_count = 0;
    float ceiling_y = -3.4028235e38f;
    static constexpr size_t MAX_SPANS = 64; // per column; past it the oldest go
    void push_span(int64_t p_key, const Span &p_span); // keeps the order of time; caller holds the lock
    // Density at a point where everything but the layers left p_base.
    static float with_layers(const std::vector<Span> &p_spans, const std::vector<Primitive> &p_prims,
                             const Vector3 &p_at, float p_base);

    // Baked samples. Shared between copies like Removed: a dug-up chunk has tens of thousands.
    using Overrides = std::unordered_map<int64_t, float>;
    std::shared_ptr<Overrides> overrides_ = std::make_shared<Overrides>();
    const Overrides &overrides() const { return *overrides_; }
    static Overrides &for_write(std::shared_ptr<Overrides> &r_samples); // caller holds the lock
    // Writes what the brush leaves inside its box: min() makes overlapping brushes order-independent.
    // p_only: nowhere but at these samples.
    static void carve_into(Overrides &r_samples, const Primitive &p_brush, const std::unordered_set<int64_t> *p_only = nullptr);
    // The brushes behind those samples, oldest first, and the samples nobody can take back: of brushes
    // past MAX_BAKED and of saves that did not know better. overrides_ = both together, always.
    std::shared_ptr<std::vector<Primitive>> baked_ = std::make_shared<std::vector<Primitive>>();
    std::shared_ptr<Overrides> rooted_ = std::make_shared<Overrides>();
    // Tracked incrementally rather than scanned: apply_to_grid already walks the whole map, and
    // the sampler asks for this on every remesh. Lowered both by this chunk's own carves and by
    // require_floor_y() for a neighbour's -- see the GRID FLOOR note above.
    float floor_y = 3.4028235e38f; // FLT_MAX
    uint32_t revision_counter = 0;
    mutable std::mutex mutex;
};

} // namespace godot

#endif // VIVID_VOXEL_EDITS_H
