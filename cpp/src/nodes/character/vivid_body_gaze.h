#ifndef VIVID_BODY_GAZE_H
#define VIVID_BODY_GAZE_H

#include "vivid_gaze.h"
#include "vivid_life.h"

#include <godot_cpp/classes/skeleton_modifier3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>

namespace godot {

// GAZE on a skeleton: chest, neck, head, eyes and lids turn to `target` on top of any clip (the rules are in
// vivid_gaze.h). Stands after VividBodyLife and before the springs: the hair hangs on the head that is already
// turned. The eyes never stand still: small jumps round the target, some on the way there and back (Lee,
// Badler and Badler 2002). The upper lid goes along with the eye, or a look up shows white above the iris.
class VividBodyGaze : public SkeletonModifier3D {
    GDCLASS(VividBodyGaze, SkeletonModifier3D)

private:
    struct Eye {
        int eye = -1, iris = -1, lid = -1;
        Vector2 turn;     // degrees, small jumps not counted
        float off = 0.0f; // what is missing to the target
    };
    Eye eyes[2];
    int chest_bone = -1, neck_bone = -1, head_bone = -1;

    Vector3 target;
    float weight = 1.0f, shown = 0.0f;
    bool head_follows = true;
    bool contact = false;
    Vector3 last = Vector3(0, 0, -1); // in the world: the way to the target in the last frame
    vivid_gaze::Follow chest, head;
    Vector2 aside;     // of the target, degrees
    float hold = 0.5f; // seconds until the next small jump
    vivid_life::Chance chance;
    uint64_t frame = 0;

    void _advance(const Vector3 &p_to, float p_near, const Basis &p_stands, float p_delta);
    static void _turn(Skeleton3D *p_skeleton, int p_bone, const Quaternion &p_turn);

protected:
    static void _bind_methods();

public:
    void setup();
    void look(const Vector3 &p_target, float p_weight, bool p_head_follows, bool p_contact); // every frame; p_contact: into somebody's eyes, she holds the look

    void _process_modification() override;

    Dictionary probe() const; // for tests and films
};

} // namespace godot

#endif // VIVID_BODY_GAZE_H
