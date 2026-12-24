#ifndef VIVID_MELEE_H
#define VIVID_MELEE_H

#include "../../data/resources/vivid_move.h"

#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/character_body3d.hpp>

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace godot {
class AudioStreamPlayer3D;
class VividEnemy;

// The blows of a fighter: startup -> active -> recovery, as long as the move says. A part of its owner,
// not a node: the owner ticks update() in its own order and moves by step_speed().
//
// LIMB-PATH: what is seen is what hits. The move carries the way of the fist or the foot out of its clip;
// while it strikes, that way is swept through the world frame by frame, and whoever it meets is struck there.
// There is no damage in it: vivid_strike turns mass, speed and contact time into a push and a crack.
class VividMelee {
public:
    enum Phase { IDLE, STARTUP, ACTIVE, RECOVERY };

    explicit VividMelee(CharacterBody3D &p_body) : body(p_body) {}

    void setup(); // loads the moves, makes the sounds
    void update(double delta, const Vector3 &p_sole, const Vector3 &p_up);
    // False while a swing is running: the input buffer relies on it. p_direction: VividMove::Direction held.
    bool start(const StringName &p_action, int p_direction, const Vector3 &p_sole, const Vector3 &p_up);
    void cancel() { phase = IDLE; }
    Phase get_phase() const { return phase; }
    Ref<VividMove> get_move() const { return move; } // the one that runs or ran last

    Vector3 get_way() const { return way; }   // where the blow goes, level
    float get_bend() const { return bend; }   // radians down from the waist, to a low target
    bool holds_feet() const { return phase != IDLE && move->get_plants(); }
    float step_speed() const;                 // m/s along the way: what the blow itself walks
    Vector3 take_recoil();                    // N*s given back by what was hit since the last call

private:
    CharacterBody3D &body;
    std::vector<Ref<VividMove>> moves;
    Ref<VividMove> move;
    Phase phase = IDLE;
    float time = 0.0f;                        // since it began
    Vector3 way = Vector3(0, 0, -1);
    float bend = 0.0f;
    Vector3 recoil;

    std::vector<Vector3> path;                // of the move that runs
    Vector3 limb;                             // where it was at the last tick, in the world
    bool stopped = false;                     // by a wall
    std::unordered_set<uint64_t> hits;        // one hit per target per blow
    Ref<CapsuleShape3D> swept;

    AudioStreamPlayer3D *swing = nullptr, *blow = nullptr, *push = nullptr; // children of the body

    Vector3 _limb_at(float p_time, const Vector3 &p_sole, const Vector3 &p_up) const;
    void _aim(const Vector3 &p_sole, const Vector3 &p_up);
    void _sweep(const Vector3 &p_to, const Vector3 &p_up);
    void _strike(VividEnemy *p_enemy, const Vector3 &p_at, const Vector3 &p_along, const Vector3 &p_up);
    void _sound(AudioStreamPlayer3D *p_player, const Vector3 &p_at, float p_loud_db, float p_pitch);
};

} // namespace godot

#endif // VIVID_MELEE_H
