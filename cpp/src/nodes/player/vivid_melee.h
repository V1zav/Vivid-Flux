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
//
// CANCELS (COMBAT 12): the wind-up may turn into the guard or, by another button, into another blow (a feint);
// the blow itself never stops; out of the recovery one goes into the guard or a dodge at once and into the next
// blow when the limb is half way back.
// HOLD: the wind-up begins with the press. Is the button still down, the same wind-up grows into the heavy move.
class VividMelee {
public:
    enum Phase { IDLE, STARTUP, ACTIVE, RECOVERY };

    explicit VividMelee(CharacterBody3D &p_body) : body(p_body) {}

    void setup(); // loads the moves, makes the sounds
    // p_held: the button of the running move is still down. p_burst: seconds the dodge goes on carrying her.
    void update(double delta, const Vector3 &p_sole, const Vector3 &p_up, bool p_held, float p_burst);
    // False when it cannot begin now: the input buffer relies on it.
    struct Press {
        StringName action;
        int direction = VividMove::ANY_WAY;
        bool hold = false;
        int position = 0;              // VividMove::Position bits the body is in
        std::vector<StringName> with;  // other actions that are down (chords)
    };
    // The move a press asks for, null if there is none. A table of COMBAT 3 and 4 kept in the moves themselves.
    static Ref<VividMove> choose(const std::vector<Ref<VividMove>> &p_moves, const Press &p_press);
    // The one position that decides, of several the body is in at once.
    static int leading(int p_position);
    const std::vector<Ref<VividMove>> &get_moves() const { return moves; }

    bool start(const Press &p_press, bool p_held, const Vector3 &p_sole, const Vector3 &p_up);
    void cancel() { phase = IDLE; }
    bool is_heavy() const { return loaded; }
    float get_clip_time() const { return time; } // seconds of the clip that is shown; it stands while the blow is loaded

    // Where the last move or step left the body; it fades when nothing follows.
    int get_position() const { return position_left > 0.0f ? position : 0; }
    void leave_in(int p_position, float p_for = POSITION_LASTS) { position = p_position; position_left = p_for; }
    static constexpr float POSITION_LASTS = 0.8f;

    void sound_of_guard(bool p_parried, const Vector3 &p_at, float p_impulse);
    Phase get_phase() const { return phase; }
    Ref<VividMove> get_move() const { return move; } // the one that runs or ran last

    Vector3 get_way() const { return way; }   // where the blow goes, level
    float get_bend() const { return bend; }   // radians down from the waist, to a low target
    bool holds_feet() const;                  // a kick stands on one leg; any blow begun nearly from a stand is one of the whole body
    float step_speed() const;                 // m/s along the way: what the blow itself walks
    Vector3 take_recoil();                    // N*s given back by what was hit since the last call

private:
    CharacterBody3D &body;
    std::vector<Ref<VividMove>> moves;
    Ref<VividMove> move;
    Phase phase = IDLE;
    float time = 0.0f;                        // of its clip
    float since = 0.0f;                       // the press, whatever the clip does
    Ref<VividMove> heavy;                     // what it becomes if the button stays down
    bool held = false, loaded = false, waits = false;
    float burst = 0.0f;
    int position = 0;
    float position_left = 0.0f;
    Vector3 way = Vector3(0, 0, -1);
    float bend = 0.0f;
    bool rooted = false;                      // it was begun from a stand
    float step = 0.0f;                        // metres of the move's own step that this blow needs
    Vector3 recoil;

    std::vector<Vector3> path;                // of the move that runs
    Vector3 limb;                             // where it was at the last tick, in the world
    bool stopped = false;                     // by a wall
    std::unordered_set<uint64_t> hits;        // one hit per target per blow
    Ref<CapsuleShape3D> swept;

    AudioStreamPlayer3D *swing = nullptr, *blow = nullptr, *push = nullptr, *parry = nullptr; // children of the body

    Vector3 _limb_at(float p_time, const Vector3 &p_sole, const Vector3 &p_up) const;
    void _take(const Ref<VividMove> &p_move);
    void _load();
    Vector3 _goes_in(float p_seconds, const Vector3 &p_up) const;
    void _aim(const Vector3 &p_sole, const Vector3 &p_up);
    void _sweep(const Vector3 &p_to, const Vector3 &p_up);
    void _strike(VividEnemy *p_enemy, const Vector3 &p_at, const Vector3 &p_along, const Vector3 &p_up);
    void _sound(AudioStreamPlayer3D *p_player, const Vector3 &p_at, float p_loud_db, float p_pitch);
};

} // namespace godot

#endif // VIVID_MELEE_H
