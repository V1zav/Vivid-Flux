#ifndef VIVID_GROUND_STATICS_H
#define VIVID_GROUND_STATICS_H

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

// STATICS: which ground holds and which does not. Pure C++, no engine types: runs on a worker and
// in unit tests.
namespace vivid_statics {

// ===== LOAD =====
// Ground with air under it, as slabs one metre wide joined side by side. Each carries its weight and
// the weight of what hangs further out towards the support; the bending this makes in a joint is
// compared with what a joint of that thickness bears. So a shelf holds by being thick, a bridge by its
// two ends, and a heavy mass does not hang on a thin neck.
struct Slab {
    int x = 0, z = 0, y0 = 0, y1 = 0; // lattice samples, inclusive
    float weight = 0.0f;              // N
    bool rests = false;               // on something under it
};
struct Joint {
    int a = 0, b = -1; // slabs; b < 0 = ground that stands on bedrock
    float thick = 1.0f;    // metres of contact
    float strength = 1e6f; // Pa, in bending
    bool cut = false;
};
// For every slab the number of the part it breaks off with, or -1 if it holds. Breaks the most
// loaded joints first and works the load out anew, as a real collapse goes.
std::vector<int> broken_parts(const std::vector<Slab> &p_slabs, std::vector<Joint> &r_joints, const std::function<bool()> &p_stop);

// ===== SLUMP =====
// Soil sticks together (Coulomb: cohesion and friction), so a wall dug in it stands up to a height, and
// a gentler slope up to a greater one (Culmann). Higher than that a wedge comes loose along the plane
// that bears least; what is loose does not stick any more and runs down to the angle of repose.
// Nothing is lost. Slopes nature made steeper than that are left alone.
struct Soil {
    float top = 0.0f;     // of the ground now
    float hard = 0.0f;    // below this it does not run
    float natural = 0.0f; // the ground before any edit
    float slope = 1.0f;   // rise per metre it can hold
    float was = 0.0f;     // top before the slump
    float grip = 0.0f;    // metres: 4 x cohesion / weight of a cubic metre; 0 = dry, never sticks
    float whole = 1e9f;   // above this it is loose already
};
using SoilMap = std::unordered_map<int64_t, Soil>;
inline int64_t soil_key(int x, int z) { return ((int64_t)x << 32) | (uint32_t)z; }
// Does ground stay up that drops by p_drop within p_dist?
bool stands(float p_grip, float p_slope, float p_drop, float p_dist);
// p_open: columns to begin with. Returns true while it still moves after p_passes.
bool slump(SoilMap &r_soil, std::vector<int64_t> &r_open, int p_passes, const std::function<Soil(int, int)> &p_column);

} // namespace vivid_statics

#endif // VIVID_GROUND_STATICS_H
