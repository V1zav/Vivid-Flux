#ifndef VIVID_BODY_INERTIA_H
#define VIVID_BODY_INERTIA_H

#include "vivid_inertia.h"

#include <godot_cpp/classes/skeleton_modifier3d.hpp>

#include <vector>

namespace godot {

// INERTIA on a skeleton (vivid_inertia.h): the clip is cut hard, and begin() is called in the same frame, before the
// AnimationTree has gone on. Stands before every other modifier: it works on the clip alone.
class VividBodyInertia : public SkeletonModifier3D {
    GDCLASS(VividBodyInertia, SkeletonModifier3D)

private:
    struct Bone {
        Quaternion turn, turn_before, clip_turn; // as shown in the last frame and in the one before it; as the clip had it
        Vector3 at, at_before, clip_at;
        vivid_inertia::Rest turns, moves;
    };
    std::vector<Bone> bones;
    float lasts = 0.0f, time = 0.0f, delta_before = 0.0f;
    int known = 0;         // frames behind her, 2 are enough for a speed
    bool begins = false;
    uint64_t frame = 0;

protected:
    static void _bind_methods();

public:
    void begin(float p_seconds); // after so long nothing is left of the motion before
    bool is_going_over() const { return begins || time < lasts; }

    void _process_modification() override;
};

} // namespace godot

#endif // VIVID_BODY_INERTIA_H
