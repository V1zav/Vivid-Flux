#ifndef VIVID_TERRAIN_MANAGER_H
#define VIVID_TERRAIN_MANAGER_H

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/timer.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/list.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <atomic>
#include <mutex>
#include "../../core/vivid_profiler.h"
#include <cstdint>
#include "vivid_terrain_chunk.h"
#include "vivid_world_save_system.h"
#include "vivid_sparse_voxel_chunk.h"
#include "vivid_voxel_modification.h"

#include "vivid_collision_manager.h"
#include "vivid_debris.h"
#include "vivid_fissures.h"
#include "vivid_history.h"
#include "vivid_rewind.h"
#include "vivid_far_terrain.h"
#include "../world/vivid_water.h"
#include <functional>
#include "vivid_terrain_persistence.h"
#include "vivid_chunk_streamer.h"
#include "vivid_terrain_generator.h"
#include "vivid_world_lifecycle.h"
#include "vivid_voxel_jobs.h"

namespace godot {

// PROFESSIONAL NOTE: VoxelRenderMode is defined in vivid_terrain_chunk.h
// (included above) to avoid duplicate definitions.

class VividBiomeData;

// ========================================================================
// PROFESSIONAL NOTE (decomposition): VividTerrainManager is now a thin facade.
//
// Responsibilities retained on facade:
//   - GDCLASS binding, exported properties, _ready/_process/_notification
//   - Shared state ownership (active_chunks, caches, mutexes)
//   - Orchestration: calls into subsystems each frame
//   - Voxel worker-thread dispatch & result queues (cannot easily separate
//     without massive interface changes)
//
// Delegated to subsystems:
//   VividChunkStreamer   — spawn/despawn, pool, streaming logic
//   VividTerrainGenerator — generation queues, pregen, LOD calc
//   VividCollisionManager — throttled collision create/destroy
//   VividTerrainPersistence — deferred save/load jobs
//
// Thread safety:
//   Worker threads NEVER touch active_chunks, Godot Object API, or caches.
//   Worker threads produce POD results → command queues → main thread finalizes.
//   Lock order: edge_cache_mutex → heightmap_cache_mutex → chunk_data_mutex
//               → generation_queue_mutex
//               → dedup_mutex → voxelization_queue_mutex
//               → voxelization_result_queue_mutex → lod_upgrade_queue_mutex
//               → lod_upgrade_result_queue_mutex
// ========================================================================

class VividTerrainManager : public Node3D {
    friend class VividRewind;
    GDCLASS(VividTerrainManager, Node3D)

public:
    // PROFESSIONAL NOTE: VoxelRenderMode is now defined in vivid_terrain_chunk.h
    // (included via our header chain) to avoid circular dependency.

    // === Shared state (owned by facade, accessed by subsystems) ===
    HashMap<Vector2i, VividTerrainChunk*> active_chunks;
    Ref<VividBiomeData> biome_data;

    int render_distance = 5;
    int collision_radius_chunks = 5;
    int hysteresis_chunks = 6;
    int seed = 0;
    int64_t _current_seed = -1;
    Vector2i last_player_chunk;
    mutable Vector3 last_valid_player_position;
    // PERF: per-frame memo for get_player_position() (see its comment). UINT64_MAX = nothing
    // cached yet; frame_player_position mirrors what that frame's resolve returned, including
    // the fallbacks, so callers within one frame all see the same value.
    mutable Vector3 frame_player_position;
    mutable uint64_t player_position_frame = UINT64_MAX;

    Timer *update_timer = nullptr;

    void _connect_biome_signals();
    void _on_noise_changed();
    void _on_biome_data_changed();

    bool update_pending = false;
    bool biome_setup_in_progress = false;
    bool is_editor_mode = false;
    bool properties_fully_applied = false;
    void _do_deferred_update();
    Ref<Material> terrain_material;

    // LOD system
    int lod_levels = 2;
    float lod_threshold = 0.6f;

    // ===== EXPORTED TOGGLES =====
    // enable_voxelization: when false, no generation/voxelization work is enqueued.
    //   Existing heightmap meshes remain visible. Queues are cleared safely on toggle-off.
    // generate_heightmap_collisions: when false, no StaticBody3D/CollisionShape3D is
    //   created for heightmap chunks. MeshInstance3D stays visible. Supports runtime toggle.
    bool enable_voxelization = true;
    bool generate_heightmap_collisions = true;

    // ===== HYBRID DISTANCE CONTROLS (Inspector-tunable, in CHUNK units) =====
    // full_voxel_distance:  chunks closer than this render FULL_VOXEL (step=1 + collision).
    //                       Doubles as the collision-preemption radius — widen it so ground
    //                       collision is ready a bit before the player arrives.
    // depth_aware_distance: chunks closer than this (but >= full_voxel_distance) render a
    //                       DEPTH_AWARE voxel mesh; farther chunks render HEIGHTMAP_ONLY.
    // voxel_lod_distance:   chunk-units of distance per coarser voxel-LOD step inside the
    //                       DEPTH_AWARE band (smaller = detail drops off faster with distance).
    float full_voxel_distance = 1.5f;
    float depth_aware_distance = 8.0f;
    float voxel_lod_distance = 2.0f;
    static const int MAX_DISTANCE_VOXEL_LOD = 2; // step 4

    // ===== MESHING ALGORITHM (feature flag) =====
    // voxel_mesh_algorithm: VoxelMeshAlgorithm. Switchable at runtime for A/B comparison —
    //   changing it only affects chunks meshed AFTER the change, so re-enter an area (or
    //   toggle voxelization off/on) to re-mesh what is already built.
    // surface_nets_sharpness: 0..1 feature snap for MESH_ALGO_SURFACE_NETS. 0 = plain
    //   Surface Nets (rounded, like MC), 1 = full QEF snap (chiselled cut faces).
    //   Ignored by MESH_ALGO_MARCHING_CUBES.
    int voxel_mesh_algorithm = (int)MESH_ALGO_MARCHING_CUBES;
    float surface_nets_sharpness = 0.6f;

    // Pool is owned by VividChunkStreamer

public:
    // ===== HYBRID VOXEL MODE =====
    VoxelRenderMode _compute_render_mode_for_chunk(const Vector2i& coords) const;
    // Distance-driven target voxel LOD (0 = finest .. INITIAL_VOXEL_LOD = coarsest).
    int _compute_target_voxel_lod(const Vector2i& coords) const;
    float get_chunk_distance_to_player(const Vector2i& coords) const;
    int calculate_lod_level(float distance);
    int get_lod_stride(int lod_level);

    // ===== CACHES (shared state, mutex-protected) =====
    HashMap<Vector2i, PackedFloat32Array> heightmap_cache;
    std::mutex heightmap_cache_mutex;
    std::mutex chunk_data_mutex;
    static const int MAX_CACHE_SIZE = 2000;
    List<Vector2i> heightmap_cache_lru;
    HashMap<Vector2i, VividTerrainChunk::EdgeHeights> edge_height_cache;
    std::mutex edge_cache_mutex;

    void _evict_old_cache_entries();

    // ===== SUBSYSTEMS (composition, initialized in constructor) =====
    VividChunkStreamer streamer;
    VividTerrainGenerator generator;
    VividCollisionManager collision_mgr;
    VividTerrainPersistence persistence;
    VividDebris debris;          // pieces a cut left hanging: they fall (ISLANDS)
    VividFissures fissures;     // cracks blades leave (FISSURE)
    VividRewind rewind;         // takes blows back (REWIND)
    VividFarTerrain far_terrain; // the horizon beyond the streamed chunks (FAR-SHELL)
    VividWater *water = nullptr; // child: rivers and lakes on screen, what a body is in (WATER); null in the editor
    // Seed changes, reconfiguration, wholesale clears and the editor's static grid. Everything
    // that discards and rebuilds the WHOLE world, as opposed to the per-frame streaming cycle.
    VividWorldLifecycle lifecycle;

    // ===== GENERATION QUEUES (kept on facade for voxel worker access) =====
    List<VividTerrainChunk*> generation_queue;
    std::mutex generation_queue_mutex;

    // ===== SUBSYSTEM-FACING ORCHESTRATION =====
    void update_chunks(const Vector3 &player_position);
    void update_streaming(const Vector2i &current_chunk);
    void start_generation();
    void update_collisions();
    Vector2i world_to_chunk_coords(float world_x, float world_z) const;
    Vector2i _world_to_grid(const Vector3 &world_pos);
    VividTerrainChunk* get_chunk_at(const Vector3 &world_pos);

    // ===== VOXEL MODE =====
    bool use_voxel_mode = true;
    int chunk_size = 32;
    int voxel_grid_resolution = 33;
    int get_voxel_grid_resolution() const { return voxel_grid_resolution; }

    // ===== TERRAFORMING =====
    // World-space CSG brushes. Entry point for spells and weapon hits.
    //
    // Lives on the manager, not on a chunk: a brush lands in world space and normally straddles
    // 2-4 chunks, each of which must store only its own lattice points and then be re-meshed
    // through the claim-gate. The manager is the only object that owns both the chunk map and
    // the gate. Per the terraform ADR, an edit is another PRODUCER of the existing meshing
    // queue, never a path around it.
    void deform_sphere(const Vector3 &p_world_center, float p_radius);
    void deform_box(const Vector3 &p_world_center, const Vector3 &p_half_extents,
                    const Basis &p_basis = Basis());
    // BLADE: parts the ground along a plane and takes nothing (VividVoxelEdits::Blade). The normal is
    // column 1 of p_basis, p_half its reach along columns 0 and 2. p_momentum (kg m/s) goes to what it
    // frees: 3e8 pushes a hilltop, 1e6 a house.
    void deform_blade(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis, const Vector3 &p_momentum = Vector3());
    // One stretch of a crack (FISSURE): half length, half width at the surface, depth.
    void deform_wedge(const Vector3 &p_at, const Vector3 &p_half, const Basis &p_basis, uint32_t p_cause) { _apply_brush(BRUSH_WEDGE, p_at, p_half, p_basis, VividBlow::of(p_cause)); }

    // Takes broken-off samples out of every chunk that samples them, and remeshes those chunks.
    void part_ground(const Vector3 &p_center, const Vector2 &p_half, const Basis &p_basis, uint32_t p_cause); // a crack in the ground only: strikes nothing, checks nothing
    void remove_runs_from(const Vector2i &p_chunk, const std::vector<VividVoxelEdits::Run> &p_runs, float p_floor); // ISLANDS
    enum BrushShape { BRUSH_SPHERE = 0, BRUSH_BOX = 1, BRUSH_BLADE = 2, BRUSH_WEDGE = 3 };
    // Ground put down or pressed in by a piece that landed (EDIT-LAYER).
    // Layers that name no blow are one of their own.
    // Puts ground down over a rectangle, from what is there up to p_top: a dam, a wall.
    void heap_up(const Vector3 &p_centre, const Vector2 &p_half, float p_top);
    void add_terrain_layers(std::vector<VividVoxelEdits::Layer> p_layers);
    // Top of the ground with the player's edits, as a height field (no tunnels). Main thread.
    float ground_height(float p_x, float p_z) const;
    // Is there ground at this point, caves and cuts included? Main thread.
    // FRAME-SHARE: meshes, colliders, shards, slides and the far ground each have a budget of their own, and
    // the frame of a great cut used to pay all of them at once. Work that can wait asks here first; a queue
    // put off SHARE_PATIENCE frames running gets its turn anyway (r_waited is its own counter).
    static constexpr uint64_t FRAME_SHARE_USEC = 3000;
    static constexpr int SHARE_PATIENCE = 3;
    bool share_left() const { return vivid_prof::now_usec() - share_since < FRAME_SHARE_USEC; }
    bool take_turn(int &r_waited) {
        if (!share_left() && ++r_waited <= SHARE_PATIENCE) return false;
        r_waited = 0;
        return true;
    }
    uint64_t share_since = 0; // start of this frame's terrain work
    bool solid_at(const Vector3 &p_at) const;
    // BURIED-ALIVE: ground that runs down or is heaped up closes over whoever stands there, and inside
    // it there is no collider to hold him: he falls out of the world. Metres to raise him; 0 = he is free.
    float lift_out(const Vector3 &p_middle) const;
    // Where a line of sight meets that surface. Reaches past the colliders, which exist only
    // around the player.
    bool aim_ground(const Vector3 &p_from, const Vector3 &p_dir, float p_reach, Vector3 &r_point) const;
    int get_debris_count() const { return debris.count(); }
    // REWIND (vivid_rewind.h). Takes back what happened within p_radius of p_centre after a moment of the
    // world clock. False: nothing did, or another one is still going on.
    bool rewind_to(const Vector3 &p_centre, float p_radius, double p_time) { return rewind.start(p_centre, p_radius, p_time); }
    // The moments to choose from: world times just before each blow that reached there, newest first.
    PackedFloat64Array rewind_moments(const Vector3 &p_centre, float p_radius);
    bool is_rewinding() const { return rewind.active(); }
    Dictionary past_stats() const; // what remembering costs: tests, tuning
    // Whoever changes gravity somewhere says so (VividGravityZone does): the ground lying there is static.
    void pull_changed(const Vector3 &p_centre, float p_radius) { debris.pull_changed(p_centre, p_radius); }
    // Tests: columns two neighbours both sample and answer differently for (a slit you see the sky
    // through). Loaded chunks only.
    int count_seam_faults() const;

    // ===== GROUND MATERIALS (GROUND-MATERIAL) =====
    TypedArray<VividGroundMaterial> ground_materials; // order of VividGroundMaterial::Kind
    void set_ground_materials(const TypedArray<VividGroundMaterial> &p_v) { ground_materials = p_v; }
    TypedArray<VividGroundMaterial> get_ground_materials() const { return ground_materials; }
    Ref<VividGroundMaterial> get_ground_material_at(const Vector3 &p_position) const;
    VividGroundSpec ground_spec(int p_kind) const;

    // ===== DEFORMATION TIMING (debug) =====
    // Two numbers, reported separately because they are different problems:
    //   * MESH LATENCY  — brush call to new mesh on screen. Includes queue wait and worker time,
    //                     none of which stalls the frame. This is how long the crater takes to
    //                     appear, not how much it hurts.
    //   * COLLISION BVH — microseconds spent inside ConcavePolygonShape3D::set_faces on the MAIN
    //                     thread. THIS is the stutter, and the number the brick work must cut.
    // Reported by VividSparseVoxelChunk::_setup_voxel_collision, which is where the BVH is built.
    void report_collision_rebuild(const Vector2i &p_coords, uint64_t p_bvh_usec, int p_face_count);
    // Called by VividVoxelJobs when a chunk's post-deformation mesh reaches the screen. The
    // manager owns the clock because it owns the brush that started it.
    // Drops a pending brush timestamp (chunk evicted before its remesh landed).
    void forget_deform(const Vector2i &p_coords) { deform_pending_usec.erase(p_coords); }
    void report_remesh_applied(const Vector2i &p_coords, int p_tri_count, int p_render_mode);

private:
    // Shared fan-out: world AABB -> touched chunks -> carve -> forced remesh.
    void _apply_brush(int p_shape, const Vector3 &p_center, const Vector3 &p_extents,
                      const Basis &p_basis, VividBlow p_blow = VividBlow());
    // The one way to change the land: hands p_edit the store of every chunk that samples a point of
    // these columns (inclusive), and has those chunks shown anew. p_floor: how deep it goes.
    // p_seen false: nothing to look at yet (a slit that parted nothing).
    using Edit = std::function<VividEditBounds(VividVoxelEdits &, const VividEditBounds &)>;
    int _edit_chunks(const Vector2i &p_lo, const Vector2i &p_hi, float p_floor, const Edit &p_edit, bool p_seen = true);
    bool _edit_chunk(const Vector2i &coords, float p_floor, const Edit &p_edit, bool p_seen = true);

    // CAUSE: tells the journal that this blow reached these columns now.
    void _note_blow(uint32_t p_cause, const Vector2i &p_lo, const Vector2i &p_hi) { blows.touch(p_cause, world_time, p_lo, p_hi); }
    // Chunks whose post-deformation remesh has not landed yet, and when the brush fired.
    HashMap<Vector2i, uint64_t> deform_pending_usec;
public:
    // ===== WORLD CLOCK (WORLD-CLOCK, 2026-12-21) =====
    // Game-time seconds of THIS world: advances by delta * time_scale in _process (so it stops
    // while the tree is paused and never runs in the editor), is saved per seed in
    // world_clock.json (seed switch, shutdown, every CLOCK_SAVE_PERIOD s) and stamps every
    // terrain edit (EDIT-TIME). One clock for the world — future time-scale fields, run
    // pressure and rewind read it instead of keeping their own timers.
    double world_time = 0.0;
    float time_scale = 1.0f;
    static constexpr double CLOCK_SAVE_PERIOD = 10.0;
    double get_world_time() const { return world_time; }
    void set_time_scale(float p_scale) { time_scale = p_scale < 0.0f ? 0.0f : p_scale; }
    float get_time_scale() const { return time_scale; }
    // Monotonic guard: an edit restored from disk stamped later than the clock (clock file
    // older than the edits, e.g. after a crash) pulls the clock forward, so new edits always
    // sort after old ones.
    void observe_edit_time(double p_time) { if (p_time > world_time) world_time = p_time; }
    vivid_history::Journal blows; // every blow to the land of this world, saved beside the clock (HISTORY)
private:
    double clock_save_accum = 0.0;
    // Editor: notices that a game run saved this world, by its clock file.
    double editor_poll = 0.0;
    uint64_t editor_save_stamp = 0;
    void _editor_follow_save(double delta);
    void _load_world_clock();
    void _save_world_clock();
public:
    void set_use_voxel_mode(bool p_enabled);
    bool get_use_voxel_mode() const { return use_voxel_mode; }

    // ===== VOXEL WORKER PIPELINE (delegated) =====
    // The queues, the claim-gate, the task structs and the result handling all live in
    // VividVoxelJobs now. The facade keeps only the entry points other subsystems already call
    // by name, as one-line delegates — the streamer and the chunk nodes reach the pipeline
    // through the manager, and changing that would ripple far past this refactor.
    VividVoxelJobs jobs;

    void queue_voxelize_chunk(const Vector2i &coords, bool p_force = false);
    void queue_lod_upgrade(const Vector2i &coords);
    void wait_for_workers(uint32_t p_timeout_ms = 3000);
    void process_pending_sparse_free();

    // Stops feeding the pool, aborts running tasks and blocks until none are left. Idempotent.
    // Must run BEFORE the scene tree starts deleting chunks — see the call sites.
    void begin_shutdown();
    std::atomic<bool> shutting_down{false};

    // ===== PERSISTENCE (delegated) =====
    VividWorldSaveSystem *save_system = nullptr;
    int pregenerate_radius = 12;

    // ===== WORLD LIFECYCLE (delegates to `lifecycle`) =====
    // These stay on the manager as one-line delegates on purpose: force_editor_refresh and
    // _spawn_batch are reached by NAME via call_deferred(), and the rest are the class's
    // established call surface. Moving the bodies out without keeping the names would break the
    // scene silently — call_deferred resolves at runtime, so there would be no compile error.
    void force_editor_refresh();
    void regenerate_all_visible_chunks();
    void spawn_all_cached_chunks();
    void _spawn_batch();
    void _clear_all_chunks();
    void _reset_terrain_for_new_seed(int64_t new_seed);

    void reconfigure_all_chunks();
    void set_lod_levels(int levels) { lod_levels = levels; }
    int get_lod_levels() const { return lod_levels; }
    void set_lod_threshold(float threshold) { lod_threshold = threshold; }
    float get_lod_threshold() const { return lod_threshold; }
    // ===== GDCLASS LIFECYCLE =====
    void _process(double delta) override;
    void _ready() override;
    void _notification(int p_what);
    void _on_update_timer_timeout();
    static void _bind_methods();

    VividTerrainManager();
    ~VividTerrainManager();

    // ===== PUBLIC API (GDScript-facing, preserved) =====
    void set_biome_data(const Ref<VividBiomeData> p_data);
    void set_render_distance(int distance);
    void set_chunk_size(float size);
    Ref<VividBiomeData> get_biome_data() const { return biome_data; }
    int get_render_distance() const { return render_distance; }
    float get_chunk_size() const { return chunk_size; }

    void set_terrain_material(const Ref<Material> p_material);
    Ref<Material> get_terrain_material() const { return terrain_material; }

    void set_seed(int p_seed);
    int get_seed() const { return seed; }

    void set_player_node_path(const NodePath &p_path);
    NodePath get_player_node_path() const;

    void set_collision_radius_chunks(int val);
    int get_collision_radius_chunks() const { return collision_radius_chunks; }

    void set_hysteresis_chunks(int val);
    int get_hysteresis_chunks() const { return hysteresis_chunks; }

    // Voxelization toggle
    void set_enable_voxelization(bool p_enabled);
    bool get_enable_voxelization() const { return enable_voxelization; }

    // Heightmap collision toggle
    void set_generate_heightmap_collisions(bool p_enabled);
    bool get_generate_heightmap_collisions() const { return generate_heightmap_collisions; }

    // Hybrid distance controls (Inspector-tunable)
    void set_full_voxel_distance(float v);
    float get_full_voxel_distance() const { return full_voxel_distance; }
    void set_depth_aware_distance(float v);
    float get_depth_aware_distance() const { return depth_aware_distance; }
    void set_voxel_lod_distance(float v);
    float get_voxel_lod_distance() const { return voxel_lod_distance; }

    // Meshing algorithm feature flag
    void set_voxel_mesh_algorithm(int v);
    int get_voxel_mesh_algorithm() const { return voxel_mesh_algorithm; }
    void set_surface_nets_sharpness(float v);
    float get_surface_nets_sharpness() const { return surface_nets_sharpness; }

    // Per-chunk / per-frame terrain logging. OFF by default: those prints go to stdout
    // synchronously on the calling thread, and at streaming or terraforming rates that is
    // console I/O showing up as frame stutter. One-off diagnostics (startup, seed change,
    // shutdown) are unaffected and always print in debug builds.
    void set_verbose_logging(bool p_enabled);
    bool get_verbose_logging() const { return verbose_logging; }

    // Shader parameter of the ground (weather, traces): goes to the chunks and the far shell alike.
    void set_ground_parameter(const StringName &p_name, const Variant &p_value);
    Vector3 get_player_position() const;

    PackedFloat32Array generate_chunk_data(const Vector2i &coords);

    // DEAD FACADE REMOVED (2026-09-08): the manager re-exported the whole persistence API —
    // get_world_dir / get_chunks_dir / ensure_world_directory / save_chunk_to_disk /
    // load_chunk_from_disk / save_world_metadata / load_world_metadata — as pass-throughs that
    // nothing ever called and nothing bound. Every real caller already goes to
    // save_system-> or persistence-> directly. Disk layout is VividWorldSaveSystem's business;
    // the manager had no reason to know a path exists.

    // EDIT-PERSIST: saves every active chunk's unsaved cuts. Before a seed switch and at shutdown.
    void persist_all_voxel_edits();
    // EDIT-STORE: the edits of any chunk of this world, in the scene or not. Null: none, unless p_create.
    std::shared_ptr<VividVoxelEdits> edits_of(const Vector2i &coords, bool p_create = false);

    void enqueue_save_job(const Vector2i &coords, const PackedFloat32Array &data);
    void enqueue_cleanup_job(const Vector2i &coords);
    void process_deferred_jobs();

    // Pregen entry point (called by name via call_deferred — must stay a bound method here).
    // generate_chunk_spiral() removed with the facade above: the spiral lives in
    // VividTerrainGenerator::pregenerate_world and the manager's copy was never called.
    void pregenerate_world(const Vector3 &player_pos);

    static const int CHUNKS_PER_BATCH = 35;

private:
    NodePath player_node_path;
    bool verbose_logging = false;
};

}

#endif