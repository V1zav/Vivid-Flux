#ifndef VIVID_MELEE_H
#define VIVID_MELEE_H

#include <godot_cpp/classes/node3d.hpp>

#include <cstdint>
#include <unordered_set>

namespace godot {
class Area3D;

// One melee swing with readable windows: startup → active → recovery. A part of its owner, not a
// node: the owner ticks update() in its own order. The body carries the hitbox and is the source of
// the damage.
class VividMelee {
public:
    enum Phase { IDLE, STARTUP, ACTIVE, RECOVERY };

    explicit VividMelee(Node3D &p_body) : body(p_body) {}

    void setup(); // hangs the hitbox on the body
    void update(double delta);
    bool start(); // false while a swing is running: the input buffer relies on it
    void cancel() { phase = IDLE; }
    Phase get_phase() const { return phase; }

private:
    Node3D &body;
    Area3D *hitbox = nullptr;          // child sensor in front of the body
    std::unordered_set<uint64_t> hits; // one hit per target per swing
    Phase phase = IDLE;
    float timer = 0.0f;

    float startup_time = 0.12f;
    float active_time = 0.08f;
    float recovery_time = 0.22f;
    float damage = 12.0f;

    void _hit_overlapping();
};

} // namespace godot

#endif // VIVID_MELEE_H
