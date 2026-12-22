#ifndef VIVID_DEBRIS_H
#define VIVID_DEBRIS_H

#include "vivid_voxel_edits.h"
#include "../../data/resources/vivid_ground_material.h"

#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <cstdint>
#include <mutex>
#include <vector>

namespace godot {

class VividTerrainManager;

// Physical numbers of one ground kind, copied out of the resources for a worker.
struct VividGroundSpec {
    float density = 2600.0f, repose = 90.0f, friction = 0.7f, bounce = 0.05f, gravity_scale = 1.5f;
    bool loose() const { return repose < VividGroundMaterial::LOOSE_BELOW; }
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
// Order matters: the body is shown frozen where the piece was and let go only when every chunk
// it was cut from has its new mesh and collider, or it would be born inside the old one.
//
// Chunks away from the player have no voxel collider. Under a piece they get a height map in the
// physics server on a layer only debris looks at (FAR_GROUND).
//
// A piece lives until the world is left: it is not saved, the hole is.
//
// A plain member of VividTerrainManager, like VividFarTerrain: main thread only, except the task.
class VividDebris {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }
    // Look for hanging pieces in these columns (world lattice, inclusive).
    void request_check(const Vector2i &p_min, const Vector2i &p_max);
    void process(double delta);
    void clear();
    int count() const { return (int)pieces.size(); }
    // The pieces' copy of the terrain material; null until the first piece.
    Ref<ShaderMaterial> get_material() const { return material; }

private:
    static constexpr int MAX_PIECES = 32;        // alive at once
    static constexpr int MAX_NEW_PIECES = 12;    // from one check; smaller ones just vanish
    static constexpr int CRUMB_SAMPLES = 4;      // m3; smaller than this is dust: no body at all
    static constexpr int SMALL_SAMPLES = 40;     // m3; smaller pieces are cleaned up once at rest
    static constexpr float SMALL_LIFETIME = 45.0f;
    static constexpr uint64_t SPAWN_BUDGET_USEC = 2000; // bodies made per frame, at least one
    // SETTLE: a piece this slow for this long becomes static. Jolt keeps a whole heap awake while
    // any body in it twitches: 48 stacked pieces cost 5-20 ms per physics step, for good.
    static constexpr float SETTLE_SPEED = 0.25f, SETTLE_SPIN = 0.1f, SETTLE_SECONDS = 0.6f;
    static constexpr double RELEASE_TIMEOUT = 4.0;
    static constexpr float STIR_SECONDS = 3.0f; // longer than an edit takes to reach the collider

    struct Built { // one piece, from the worker
        std::vector<VividVoxelEdits::Run> runs;
        PackedVector3Array vertices, normals; // vertices are relative to `centre`
        PackedColorArray colors;
        PackedVector2Array cut;
        PackedFloat32Array rest;              // world position at rest, for the shader
        PackedInt32Array indices;
        std::vector<PackedVector3Array> hulls;
        Vector3 centre;
        int samples = 0;
        float mass = 1.0f;
        VividGroundSpec spec;
    };
    struct Region { Vector2i lo, hi; };
    struct Task;
    static void _search(void *p_userdata);
    static void _build_piece(const Task &p_task, Built &r_piece);

    struct Piece {
        uint64_t body_id = 0;
        int samples = 0;
        float radius = 1.0f;
        float gravity_scale = 1.0f;
        float age = 0.0f;
        float stir = 0.0f; // seconds left during which it may not fall asleep
        float still = 0.0f;
        double wait = 0.0;
        bool grounded = false; // the land it will fall on has colliders
        bool lost = false;
        bool cut = false;      // the ground has been told to lose it
        bool released = false;
        bool settled = false;  // static until the ground under it is touched
        bool held = false;     // over land that is not loaded
        uint64_t look_id = 0;  // its mesh, drawn between physics ticks
        Transform3D before, now;
        std::vector<std::pair<Vector2i, uint32_t>> waiting; // chunk, edit revision to be applied
    };
    struct Ground {
        Vector2i coords;
        RID body, shape;
        uint32_t revision = 0;
        bool used = false;
    };

    void _dispatch();
    void _apply();
    void _spawn(Built &p_piece);
    void _finish_apply();
    void _stir(const Vector2i &p_min, const Vector2i &p_max);
    static void _smooth(Piece &p_piece, RigidBody3D *p_body, bool p_new_tick, float p_fraction);
    bool _ready_to_fall(Piece &p_piece);
    void _update_ground();
    void _free_ground(Ground &p_ground);

    VividTerrainManager *manager = nullptr;
    Ref<ShaderMaterial> material;
    std::vector<Region> pending;
    std::vector<Piece> pieces;
    std::vector<Built> spawning; // found, not all in the world yet; the ground keeps them till then
    size_t spawn_next = 0;
    std::vector<uint64_t> fresh; // bodies of `spawning`, to be told what to wait for
    uint64_t last_tick = 0;
    std::vector<Ground> grounds;
    float ground_timer = 0.0f;
    double remove_ms = 0.0; // last removal from the terrain, for the slow-frame log
    int task_seed = 0;
    bool in_flight = false;

    std::mutex result_mutex;
    std::vector<Built> result;
    bool result_ready = false;
};

} // namespace godot

#endif // VIVID_DEBRIS_H
