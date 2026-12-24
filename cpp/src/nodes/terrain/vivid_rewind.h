#ifndef VIVID_REWIND_H
#define VIVID_REWIND_H

#include "vivid_history.h"

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <vector>

namespace godot {

class VividTerrainManager;

// REWIND: takes back what happened at a place after a moment (docs/tech/REWIND.md).
//
// Whole blows go back, not the inside of a sphere: a blow that reached the sphere is undone wherever it
// reached, with everything it set off, and what never touched it stays as it is. The world clock runs on,
// so whoever is not part of it notices nothing.
//
//   land    every record in it carries its blow and its time; the ones to undo are dropped as the shown
//           moment passes them (VividVoxelEdits::undo), and the chunk is meshed again like after a cut
//   pieces  fly their remembered way backwards (VividDebris, vivid_history::Track) and are the land again
//   water   its states and formulas are functions of time: it is shown the earlier one
//
// Then physics takes over again from that moment. Main thread only.
class VividRewind {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }
    std::vector<double> moments(const Vector3 &p_centre, float p_radius) const; // newest first
    bool start(const Vector3 &p_centre, float p_radius, double p_time);
    bool active() const { return stage != IDLE; }
    void process(double delta);
    void clear();

private:
    enum Stage { IDLE, CALM, READ, PLAY, LAND };
    struct Patch { // a chunk and when it was changed by what goes back, newest first
        Vector2i coords;
        std::vector<double> times;
        size_t next = 0;
        Vector2i lo{ INT32_MAX, INT32_MAX }, hi{ INT32_MIN, INT32_MIN }; // columns that changed
    };
    static constexpr double JUST_BEFORE = 0.02; // seconds before a blow
    static constexpr double SAME_TICK = 0.001;  // the clock steps by frames: what was done at that very moment goes back too
    static constexpr double PATIENCE = 4.0;     // seconds to wait for a worker before going on without it
    static constexpr uint64_t READ_BUDGET_USEC = 2000;

    VividTerrainManager *manager = nullptr;
    Stage stage = IDLE;
    Vector3 centre;
    float radius = 0.0f;
    double to = 0.0, from = 0.0;     // world clock
    double elapsed = 0.0, stuck = 0.0;
    double worst_ms = 0.0;
    vivid_history::Pace pace;
    std::vector<uint32_t> causes, whole; // sorted; whole: began after `to`, nothing of them stays
    std::vector<std::pair<double, double>> busy;
    std::vector<Vector2i> unread;
    std::vector<Patch> patches;

    std::vector<uint32_t> _blows_in(const Vector3 &p_centre, float p_radius, double p_after) const;
    void _plan();
    void _read();
    void _land(double p_head, bool p_last);
    void _finish();
};

} // namespace godot

#endif // VIVID_REWIND_H
