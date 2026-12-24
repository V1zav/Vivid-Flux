#ifndef VIVID_DEBRIS_H
#define VIVID_DEBRIS_H

#include "vivid_blocks.h"
#include "vivid_history.h"
#include "vivid_voxel_edits.h"
#include "../../data/resources/vivid_ground_material.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/physics_material.hpp>
#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace godot {

class VividTerrainManager;
class VividBiomeData;

// Physical numbers of one ground kind, copied out of the resources for a worker.
struct VividGroundSpec {
    float density = 2600.0f, repose = 90.0f, friction = 0.7f, bounce = 0.05f, gravity_scale = 1.5f, softness = 0.0f, shard_size = 0.0f, strength = 1.0f;
    bool merges = false;
    bool loose() const { return repose < VividGroundMaterial::LOOSE_BELOW; }
};

// BLOW: what an edit does to loose ground besides cutting it. Momentum, not speed: the same blow
// throws a boulder and hardly stirs a hill.
struct VividBlow {
    Vector3 at, momentum;  // kg m/s given to whatever the blow frees
    float burst = 0.0f;    // the same, away from `at`
    float reach = 0.0f;    // metres, of the burst
    Vector2 half;          // of the blade that struck, centred at `at`; zero = no blade
    Basis basis;
    uint32_t cause = 0;    // its number (vivid_history.h); 0 = not given yet
    static VividBlow of(uint32_t p_cause) { VividBlow b; b.cause = p_cause; return b; } // no force: a consequence of that one
};

// ISLANDS: what a cut leaves hanging in the air falls (2026-12-22).
//
// After a brush a worker looks at the solid runs of every column under it. A run with air below
// is part of a hanging piece unless a neighbour ties it to a column that goes down to bedrock
// (flood fill over runs, 6-connectivity on the 1 m lattice, across chunks). A hanging piece is
// taken out of the terrain (VividVoxelEdits::remove_runs) and becomes a rigid body with the
// same mesh, a convex hull per part and the mass of what it is made of. Loose ground comes down
// in clumps.
//
// Ground that still holds on by a side breaks off when it is too heavy for the joint it hangs on
// (STATICS, vivid_ground_statics.h); so does a pillar too thin for its height. Soil that has been dug
// steeper than it can stand runs down in a few visible steps (SLUMP).
//
// Order matters: the body is shown frozen where the piece was and let go only when every chunk
// it was cut from has its new mesh and collider, or it would be born inside the old one.
//
// Chunks away from the player have no voxel collider. Under a piece they get a height map in the
// physics server on a layer only debris looks at (FAR_GROUND).
//
// A piece stays made of voxels (PIECE-VOXELS): it keeps its density grid in the frame of the place
// it broke off from, so a brush reaches it like it reaches the ground (`strike`): moved into that
// frame, subtracted, and whatever is no longer in one piece becomes several bodies. A blow
// (sphere) also cracks brittle ground into shards; a blade only parts it, nothing is lost (PART).
//
// At rest a piece of ground that `merges` (soil, dust) is poured back into the land as a heap and
// its body goes; rock stays a body. A boulder that comes down hard presses soft ground in.
//
// BLOCKS: a big piece is not moved by the physics engine but by vivid_blocks.h, against the voxels of the
// land (LandTile) and of the other big pieces. For the engine it is a body that nothing can push:
// a stone of 20 t does not shift a mountain, it is the stone that gives way.
//
// A piece of rock lives until the world is left: it is not saved, the hole is.
//
// A plain member of VividTerrainManager, like VividFarTerrain: main thread only, except the task.
class VividDebris {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }
    // Look for hanging pieces in these columns (world lattice, inclusive).
    void request_check(const Vector2i &p_min, const Vector2i &p_max, const VividBlow &p_blow = VividBlow());
    // The same brush on the pieces (shape: VividTerrainManager's BRUSH_*).
    void strike(int p_shape, const Vector3 &p_centre, const Vector3 &p_extents, const Basis &p_basis, double p_time, const VividBlow &p_blow);
    // Gravity is no longer what it was in this sphere: what lies there is let go to feel it (PULL).
    void pull_changed(const Vector3 &p_centre, float p_radius);
    void process(double delta);
    void clear();
    int count() const { return (int)pieces.size(); }
    // HISTORY (vivid_debris_past.cpp): what became of every piece, to be able to fly it back. Called by
    // VividRewind only, in this order.
    void hold(bool p_on) { held = p_on; } // no new search, cut or heap; what is on its way arrives
    bool calm();                          // nothing is on its way
    // Adds to the blows (sorted) those of every piece that went through the sphere after p_time, that comes
    // from one of them, or that met such a piece. True if there is any such piece.
    bool involve(double p_time, const Vector3 &p_centre, float p_radius, std::vector<uint32_t> &r_causes);
    void begin_back(double p_time, std::vector<std::pair<double, double>> &r_busy);
    // Every piece where it was at p_head. False: one that is needed again has no body yet; ask once more.
    bool show_back(double p_head, double p_time, bool p_hurry);
    // Pieces that are back where they broke off go once the land there is whole again.
    void home_back(const std::function<bool(const Vector2i &, const Vector2i &)> &p_whole);
    void end_back(double p_time, const std::vector<uint32_t> &p_causes);
    struct Past { int lives = 0, keys = 0; size_t track_bytes = 0, solid_bytes = 0; };
    Past past() const;
    // The pieces' copy of the terrain material; null until the first piece.
    Ref<ShaderMaterial> get_material() const { return material; }

private:
    static constexpr int MAX_PIECES = 160;       // alive at once
    static constexpr int MAX_NEW_PIECES = 16;    // from one check; the rest just drops as rubble
    static constexpr int CRUMB_SAMPLES = 4;      // m3; smaller than this is dust: no body at all
    static constexpr int SMALL_SAMPLES = 40;     // m3; smaller pieces are cleaned up once at rest and out of sight
    static constexpr float SMALL_LIFETIME = 45.0f;
    static constexpr float PROP_SLIP = 0.12f;    // metres a support may shift before it counts as gone; a hundredth of its radius more for a big piece
    static constexpr int MOST_PROPS = 24;
    static constexpr uint64_t GROUND_BUDGET_USEC = 2000;
    static constexpr float GROUND_EVERY = 0.2f, GROUND_KEEP = 20.0f; // seconds
    static constexpr uint64_t SPAWN_BUDGET_USEC = 2000; // bodies made per frame, at least one
    // SETTLE: a piece this slow for this long becomes static. Jolt keeps a whole heap awake while
    // any body in it twitches: 48 stacked pieces cost 5-20 ms per physics step, for good.
    // LANDING: a big piece that hits the ground hard breaks. How hard: stronger and smaller ones bear more.
    static constexpr int CRACK_SAMPLES = 30, BRUSH_CRACK = -1;
    // ROOM: past this many the smallest pieces at rest become part of the land, a few at a time. At the
    // limit itself one has to vanish, often in plain sight, and nothing may break any more.
    static constexpr int CROWD = MAX_PIECES * 3 / 4, CROWD_SAMPLES = 400, AT_ONCE = 3;
    // BEND: ground bears a quick blow better than a load that stays; and a piece is a few big shards, never a cloud.
    static constexpr float SNAP_STRENGTH = 1.5f, SNAP_PAUSE = 0.35f;
    static constexpr int SNAP_SHARDS = 10;
    static constexpr float SETTLE_SPEED = 0.25f, SETTLE_SPIN = 0.1f, SETTLE_SECONDS = 0.6f;
    // DRIFT: a piece in a heap trembles or creeps faster than that for ever. What does not leave the spot
    // for a while is at rest as well (the way Jolt judges sleep); what tips over does leave it.
    static constexpr float DRIFT = 0.12f, DRIFT_SECONDS = 1.2f; // metres; more with patience
    static constexpr float BLOCK_STILL = 0.06f; // m/s, of its furthest point
    static constexpr float BLOCK_PATIENCE = 4.0f; // seconds awake after which a block may rest though it creeps a little; three times that at most
    // CRUSH-ONCE: the solver knows by itself how deep a block has gone in; the land is told when it
    // has all but stopped, or is this deep. Told on the way, every edit meshed the chunks anew and
    // woke the neighbours, who crushed the land in turn.
    static constexpr float CRUSH_TOLD = 0.4f, CRUSH_DEEP = 2.5f, CRUSH_SLOW = 0.2f; // metres, metres, m/s
    static constexpr uint64_t BLOCKS_BUDGET_USEC = 12000; // of a worker; past it no further step: a heap falls slower, the game does not
    static constexpr int BLOCKS_CATCH_UP = 3; // ticks
    static constexpr double RELEASE_TIMEOUT = 4.0;
    static constexpr float STIR_SECONDS = 3.0f; // at most, if the edit does not reach the collider
    static constexpr float STIR_NOTICE = 0.25f;

    static constexpr float BIG_RADIUS = 8.0f;    // m; from here on a piece is a block, if it is no splinter
    static constexpr int BIG_SAMPLES = 400;
    static constexpr int MAX_MARKS = 64;         // newest cuts a piece remembers, for the shader
    static constexpr int MAX_HANGING = 150000;   // columns of one overhang; more is not judged
    static constexpr float CRUSH_STRENGTH = 1e7f; // Pa of a free edge per unit of `strength`: ground bears ten times more pressed than bent
    // SLICK: a face a blade left is polished until the piece has slid off it.
    static constexpr float SLICK_FRICTION = 0.45f, SLICK_SECONDS = 8.0f;
    static constexpr float EASE_OUT = 1.5f;       // m/s, how the drawn piece follows a leap of its body
    static constexpr float MAX_THROW = 9.0f, MAX_SPIN = 1.5f; // m/s and rad/s a blow can give
    static constexpr float DENT_SPEED = 4.0f;    // m/s lost at once that leaves a print

    // Density of one piece on the 1 m lattice of the place it broke off from. Square in X/Z.
    struct Solid {
        int sx = 0, sy = 0, ox = 0, oy = 0, oz = 0; // samples; lattice position of sample 0
        std::vector<float> d;
        size_t at(int x, int y, int z) const { return ((size_t)z * sy + y) * sx + x; }
    };
    struct Hit { // a brush, in the frame of the piece
        int shape = 0;
        Vector3 centre, extents;
        Basis basis;
        double time = 0.0;
        VividBlow blow; // in the world
    };

    struct Built { // one piece, from the worker
        std::vector<VividVoxelEdits::Run> runs;
        PackedVector3Array vertices, normals; // vertices are relative to `centre`
        PackedColorArray colors;
        PackedVector2Array cut;
        PackedFloat32Array rest;              // world position at rest, for the shader
        PackedInt32Array indices;
        Ref<ArrayMesh> look;                  // made by the worker: nobody else knows it yet
        Ref<ArrayMesh> lines;                 // edges of its hulls, only while the engine shows collision shapes
        std::vector<PackedVector3Array> hulls;
        std::shared_ptr<const vivid_blocks::Shape> block; // only a big one has it
        std::shared_ptr<const Solid> solid;
        std::shared_ptr<const VividVoxelEdits> marks; // the cuts that shaped it, for the shader
        float unit_mass = 1000.0f;            // kg per sample
        Vector3 spin;                         // what broke by its own weight turns about where it broke
        std::vector<VividBlow> blows;         // what set it free
        bool clean = false;                   // a blade parted it: its faces are slick (SLICK)
        uint32_t cause = 0;                   // the blow it comes from
        std::vector<VividVoxelEdits::Layer> rubble; // no body: its ground, dropped straight down
        std::shared_ptr<const std::vector<VividVoxelEdits::Run>> whole; // GIANT: what it is a share of
        std::vector<Vector3> seeds;
        size_t share = 0;
        Vector3 centre;
        int samples = 0;
        float mass = 1.0f;
        VividGroundSpec spec;
    };
    // One piece from the moment it broke off until it was no more.
    static constexpr double FOR_EVER = 1e300;
    static constexpr size_t PAST_BYTES = 64u << 20; // of pieces that are no more; past it the oldest lose their shape
    struct Life {
        uint32_t cause = 0, parent = 0; // the piece it is a shard of; 0: of the land
        double born = 0.0, let_go = 0.0, ended = FOR_EVER;
        vivid_history::Track track;
        std::shared_ptr<const Solid> solid; // shared with the piece
        std::shared_ptr<const VividVoxelEdits> marks;
        VividGroundSpec spec;
        Vector3 centre;
        float unit_mass = 1000.0f, radius = 1.0f;
        bool involved = false; // in the rewind going on
        bool asked = false;    // a worker is making its body again
    };
    std::unordered_map<uint32_t, Life> lives;
    uint32_t next_life = 1;
    float forget_timer = 0.0f;
    bool held = false;
    struct Piece;
    struct RebuildTask;
    std::unordered_map<uint32_t, Built> rebuilt;
    std::vector<std::pair<uint32_t, Built>> result_rebuilt;
    int rebuilding = 0;
    static void _rebuild(void *p_userdata);
    static Transform3D _place_of(const Piece &p_piece, const RigidBody3D *p_body);
    void _born(Piece &p_piece, const Transform3D &p_at);
    void _stands(const Piece &p_piece, const RigidBody3D *p_body); // comes to rest here, or starts from here
    void _over(const Piece &p_piece, const RigidBody3D *p_body);   // is no more
    void _start_back(Piece &p_piece, RigidBody3D *p_body);
    void _forget_oldest();

    struct Region { Vector2i lo, hi; VividBlow blow; };
    struct Task;
    static void _search(void *p_userdata);
    static void _part_giant(Built &p_piece, std::vector<Built> &r_out);
    static constexpr int64_t GIANT_GRID = 1200000; // samples of a grid past which a piece is parted
    static void _build_piece(const Task &p_task, Built &r_piece);
    static void _finish_piece(const VividBiomeData *p_biome, float p_sharpness, Built &r_piece, bool p_look_only = false);
    static void _keep_part(Solid &r_solid, const std::vector<uint8_t> &p_mine);
    struct StrikeTask;
    struct StampTask;
    struct Struck { uint64_t body_id = 0; Vector3 centre; bool changed = false; std::vector<Built> parts; std::vector<Hit> hits; std::shared_ptr<const VividVoxelEdits> marks; };
    struct Stamped { uint64_t body_id = 0; bool merge = false; std::vector<VividVoxelEdits::Layer> layers; };
    static void _strike(void *p_userdata);
    static void _crack(const Solid &p_solid, const StrikeTask &p_task, const std::vector<Hit> &p_hits, bool p_changed, std::vector<int32_t> &r_label, std::unordered_map<int32_t, Vector3> &r_seeds);
    static void _stamp(void *p_userdata);

    // PROPS: a point a piece at rest lies on. It is woken only when enough of them are gone.
    struct Prop {
        uint64_t with = 0;  // body of a piece; 0 = the land
        Vector3 at, local;  // in the world; in the frame of that piece
        Vector3 into;       // of the support, from its face inwards
    };

    struct Piece {
        uint64_t body_id = 0;
        uint32_t cause = 0; // the blow that made it: all it does to the land is done by that blow
        uint32_t life = 0;  // HISTORY
        bool returning = false; // REWIND moves it; for everybody else it is `merging`, that is, gone
        bool home = false;      // back where it broke off
        bool lay = false;       // was at rest at the moment it has been taken back to
        Vector3 drive;          // m/s it had then
        int samples = 0;
        float radius = 1.0f;
        float gravity_scale = 1.0f;
        float age = 0.0f;
        float stir = 0.0f; // seconds left during which it may not fall asleep
        float still = 0.0f;
        float restless = 0.0f; // seconds awake
        Transform3D anchor;    // DRIFT: where it was `anchored` seconds ago
        float anchored = 0.0f;
        double wait = 0.0;
        bool grounded = false; // the land it will fall on has colliders
        bool lost = false;
        bool cut = false;      // the ground has been told to lose it
        bool released = false;
        bool settled = false;  // static until the ground under it is touched
        bool buried = false;   // settled inside the ground
        bool striking = false; // a worker is cutting it
        bool stamping = false; // a worker is working out its heap or its print
        bool merging = false;  // the land has it; the body goes once the land shows it
        Vector3 heading; // of its last move
        bool no_merge = false, fell = false; // fell: it has hit something hard
        float merge_wait = 0.0f, crack_pause = 0.5f;
        int merge_tries = 0;
        Vector3 spin;
        std::vector<VividBlow> blows; // to be felt when it is let go
        Ref<PhysicsMaterial> surface;
        bool slick = false;
        bool wet = false, afloat = false; // in water; lighter than it
        Vector3 slick_from;    // where it was let go
        float slick_time = 0.0f;
        float speed = 0.0f, dent_pause = 0.0f, wake_pause = 0.0f;
        Vector3 centre;        // in the frame of the solid
        VividGroundSpec spec;
        float unit_mass = 1000.0f;
        std::shared_ptr<const Solid> solid;
        std::shared_ptr<const VividVoxelEdits> marks;
        std::vector<Hit> hits; // not worked on yet
        uint32_t mask = 0;
        std::shared_ptr<const vivid_blocks::Shape> shape; // BLOCKS; null = the physics engine moves it
        vivid_blocks::Block block;
        bool handled = false;  // the main thread moved or stopped it while a worker stepped it: that counts
        float load = 0.0f;     // impulse of a step it is used to bearing at rest: a knock is well above it
        float peak = 0.0f;     // m/s, lately: a mountain does not stop within one step
        bool unsure = false;   // at rest, but something changed under it: PROPS are to be looked at
        bool dug = false;      // the ground near it was edited since its props were looked at
        std::vector<Prop> props; // what it lies on; none = whatever stirs beside it wakes it
        uint64_t look_id = 0;  // its mesh, drawn between physics ticks
        Transform3D before, now;
        Vector3 slack;         // how far the drawn piece is behind its body: EASE-OUT
        std::vector<std::pair<Vector2i, uint32_t>> waiting; // chunk, edit revision to be applied
        bool shell = false;       // a part of it stood where only the far shell is drawn
        uint32_t shell_stamp = 0; // what the shell has to show before it may go
    };
    struct Ground {
        Vector2i coords;
        RID body, shape;
        uint32_t revision = 0; // of the edits it shows
        uint64_t faces = 0;    // hash of them: an edit elsewhere in the chunk builds nothing anew
        uint64_t ticket = 0;   // of the worker that reads it now; 0 = none
        bool ready = false, used = false;
        float idle = 0.0f; // seconds nobody needed it
    };
    struct GroundMade { uint64_t ticket = 0, hash = 0; uint32_t revision = 0; PackedVector3Array faces; };
    struct GroundTask;
    std::vector<GroundMade> result_ground, laid; // laid: main thread, not in the physics world yet
    uint64_t next_ticket = 1;
    int ground_tasks = 0;

    struct LandForm { // solid ground of one chunk, column by column
        std::vector<float> top;
        std::unordered_map<int, std::vector<std::pair<float, float>>> spans; // columns with air in them, bottom up
    };
    struct LandTile {
        uint32_t revision = 0;
        std::shared_ptr<const LandForm> form;
        bool ready = false, asked = false;
        float idle = 0.0f;
    };
    struct LandView { // the land as the solver reads it: nothing in it changes any more
        int chunk_size = 32;
        Ref<VividBiomeData> biome;
        std::unordered_map<int64_t, std::shared_ptr<const LandForm>> forms;
        float at(const Vector3 &p_at) const;
    };
    struct BlocksJob;
    std::shared_ptr<const LandView> land_view; // null: `land` has changed since
    std::shared_ptr<BlocksJob> blocks_job;     // in flight; null: none
    int blocks_due = 0;                        // physics ticks not stepped yet
    float blocks_since = 0.0f, blocks_wait = 0.0f, blocks_every = 1.0f / 60.0f; // seconds shown of the last step, since the last answer, between answers
    struct LandTask;
    std::unordered_map<int64_t, LandTile> land;
    std::vector<std::pair<Vector2i, LandTile>> result_land;
    int land_tasks = 0;

    void _break_up(const VividBlow &p_blow);
    void _dispatch();
    void _apply();
    Piece _make(Built &p_piece);
    Piece *_place(Piece &&p_piece, const Transform3D &p_at, uint32_t p_life = 0);
    void _drop_shards();
    void _snapshot(Task &r_task, const Vector2i &p_chunk) const;
    void _dispatch_strike(Piece &p_piece);
    void _dispatch_stamp(Piece &p_piece, const Transform3D &p_at, bool p_merge, float p_depth, bool p_crush = false);
    void _apply_struck();
    void _apply_stamped();
    void _settle(Piece &p_piece, RigidBody3D *p_body, bool p_on);
    // What the blows do to a body here: velocity and spin. False if it is not worth waking it.
    static bool _thrown(const std::vector<VividBlow> &p_blows, const Vector3 &p_at, float p_mass, float p_radius, float p_softness, Vector3 &r_velocity, Vector3 &r_spin);
    static float _crack_speed(const Piece &p_piece);
    void _snap(Piece &p_piece, RigidBody3D *p_body, int p_section);
    bool _seen(const Piece &p_piece) const; // could the player see it go?
    bool _in_ground(const RigidBody3D *p_body) const;
    Piece *_piece_of(uint64_t p_body_id);
    void _make_room();
    int _expected() const; // pieces there will be once all that is being broken has come apart
    void _note_props(Piece &p_piece, RigidBody3D *p_body);
    bool _props_hold(Piece &p_piece, RigidBody3D *p_body);
    // BLOCKS
    static void _shape_block(const Solid &p_solid, const PackedVector3Array &p_normals, Built &r_piece);
    static void _read_land(void *p_userdata);
    void _update_land();
    static void _run_blocks(void *p_userdata);
    Vector3 _pull_on(const Piece &p_piece, const RigidBody3D *p_body) const;
    bool _take_blocks(); // true: the blocks are somewhere new
    void _step_blocks(int p_ticks);
    Vector3 _in_water(Piece &p_piece, const Vector3 &p_at, const Vector3 &p_pull, const Vector3 &p_velocity, float &r_damp);
    bool _in_block(const Vector3 &p_at) const;
    bool _lies_still(const RigidBody3D *p_body) const;
    static Vector3 _velocity(const Piece &p_piece, const RigidBody3D *p_body) { return p_piece.shape ? p_piece.block.v : p_body->get_linear_velocity(); }
    static Vector3 _turning(const Piece &p_piece, const RigidBody3D *p_body) { return p_piece.shape ? p_piece.block.w : p_body->get_angular_velocity(); }
    static void _set_motion(Piece &p_piece, RigidBody3D *p_body, const Vector3 &p_velocity, const Vector3 &p_spin);
    void _let_go(Piece &p_piece, RigidBody3D *p_body);
    static void _push(Piece &p_piece, RigidBody3D *p_body, const Vector3 &p_velocity, const Vector3 &p_spin);
    void _wait_for_chunks(Piece &p_piece, const std::vector<Vector2i> &p_columns) const;
    void _finish_apply();
    void _stir(const Vector2i &p_min, const Vector2i &p_max, float p_above = -1e9f);
    static void _smooth(Piece &p_piece, RigidBody3D *p_body, bool p_new_tick, float p_fraction, float p_passed);
    bool _ready_to_fall(Piece &p_piece);
    static void _read_ground(void *p_userdata);
    void _update_ground();
    // Revision of the edits of a chunk; `r_known` for one round of questions: a hundred pieces ask
    // about the same few chunks, and every answer waits for whoever carves there.
    uint32_t _revision_of(const Vector2i &p_chunk, std::unordered_map<int64_t, uint32_t> &r_known) const;
    bool _fell_out(const Piece &p_piece, const Vector3 &p_at, float p_far) const;
    void _lay_ground(Ground &r_ground, const PackedVector3Array &p_faces);
    void _free_ground(Ground &p_ground);

    VividTerrainManager *manager = nullptr;
    Ref<ShaderMaterial> material;
    Ref<StandardMaterial3D> line_material;
    static inline std::atomic<bool> hulls_shown{ false }; // "Visible Collision Shapes"
    std::vector<Region> pending;
    std::vector<std::vector<VividVoxelEdits::Layer>> slides; // steps of a slump still to be shown
    float slide_wait = 0.0f;
    static constexpr float SLIDE_STEP = 0.2f; // seconds; a bank of ten metres takes a second and a half to come down
    std::vector<Piece> pieces;
    std::vector<Built> spawning; // found, not all in the world yet; the ground keeps them till then
    size_t spawn_next = 0;
    int spawn_waited = 0, struck_waited = 0, stamped_waited = 0, ground_waited = 0; // FRAME-SHARE
    std::vector<uint64_t> fresh; // bodies of `spawning`, to be told what to wait for
    uint64_t last_tick = 0;
    std::vector<Ground> grounds;
    float ground_timer = 0.0f;
    double remove_ms = 0.0; // last removal from the terrain, for the slow-frame log
    int task_seed = 0;
    std::vector<VividBlow> blades; // of the search in flight: FISSURE if they free nothing
    bool in_flight = false;

    std::mutex result_mutex;
    std::vector<Built> result;
    std::vector<std::vector<VividVoxelEdits::Layer>> result_slides;
    using Gone = std::vector<std::pair<std::pair<int, int>, std::vector<VividVoxelEdits::Run>>>;
    Gone result_gone, gone; // what each chunk loses
    size_t gone_next = 0;
    float gone_floor = 0.0f;
    bool result_ready = false;
    std::vector<Struck> struck;
    Struck breaking;            // whose shards are being made
    std::vector<Piece> shards;  // made, not in the world yet
    std::vector<Stamped> stamped;
};

} // namespace godot

#endif // VIVID_DEBRIS_H
