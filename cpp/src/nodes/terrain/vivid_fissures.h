#ifndef VIVID_FISSURES_H
#define VIVID_FISSURES_H

#include <godot_cpp/variant/vector3.hpp>
#include <vector>

namespace godot {

struct VividBlow;
class VividTerrainManager;

// FISSURE: what a blade leaves in ground it parted but could not free: a crack, wide at the surface
// and closing with depth. It runs from the one who struck to the far end, a stretch at a time, so
// the near part is there at once and the rest has time to be worked out.
//
// Every stretch is told by VividTerrainManager.fissure_opened: light, lava, wind of the blow hang on it.
class VividFissures {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }
    void open(const VividBlow &p_blow); // main thread
    void process(double delta);
    void clear() { stretches.clear(); }
    void forget(const std::vector<uint32_t> &p_causes); // sorted

private:
    struct Stretch {
        Vector3 at, along, normal, down; // at: on the surface
        float half_length = 6.0f, half_width = 1.0f, depth = 10.0f, wait = 0.0f;
        uint32_t cause = 0;
    };
    static constexpr float STEP = 9.0f, SPEED = 90.0f; // metres of a stretch, m/s of the front
    static constexpr float BEAT = 0.1f;                // seconds: a chunk is not meshed anew for every stretch
    static constexpr float MAX_DEPTH = 40.0f;
    VividTerrainManager *manager = nullptr;
    std::vector<Stretch> stretches;
    float beat = 0.0f;
};

} // namespace godot

#endif // VIVID_FISSURES_H
