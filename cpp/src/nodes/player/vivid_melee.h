#ifndef VIVID_MELEE_H
#define VIVID_MELEE_H

#include "../../data/resources/vivid_move.h"

#include <godot_cpp/classes/node3d.hpp>

#include <cstdint>
#include <unordered_set>

namespace godot {
class Area3D;

// One melee swing with readable windows: startup → active → recovery, as long as its move says. A
// part of its owner, not a node: the owner ticks update() in its own order. The body carries the
// hitbox and is the source of the damage.
class VividMelee {
public:
    enum Phase { IDLE, STARTUP, ACTIVE, RECOVERY };

    explicit VividMelee(Node3D &p_body) : body(p_body) {}

    void setup(); // hangs the hitbox on the body, loads the move
    void update(double delta);
    bool start(); // false while a swing is running: the input buffer relies on it
    void cancel() { phase = IDLE; }
    Phase get_phase() const { return phase; }
    Ref<VividMove> get_move() const { return move; } // the one that runs or ran last

private:
    Node3D &body;
    Area3D *hitbox = nullptr;          // child sensor in front of the body
    std::unordered_set<uint64_t> hits; // one hit per target per swing
    Phase phase = IDLE;
    float timer = 0.0f;

    Ref<VividMove> move; // the straight punch is all there is until the moves are chosen by input
    float damage = 12.0f;

    void _hit_overlapping();
};

} // namespace godot

#endif // VIVID_MELEE_H
