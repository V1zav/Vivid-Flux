#ifndef VIVID_BODY_LIFE_H
#define VIVID_BODY_LIFE_H

#include "vivid_life.h"

#include <godot_cpp/classes/skeleton_modifier3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/quaternion.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <vector>

namespace godot {

// LIFE on a skeleton: breath, blinks, faces and the lean of the whole body, on top of any clip (the rules
// are in vivid_life.h). How far each bone goes comes with the character (vela.json, part "life"): the ends
// of the sliders in Blender. Stands first among the modifiers: the look and the hair build on it.
class VividBodyLife : public SkeletonModifier3D {
    GDCLASS(VividBodyLife, SkeletonModifier3D)

private:
    struct Way { // of one bone with the slider at 1, in the axes of the bone above
        int bone;
        Vector3 move, turn;
    };
    struct Face {
        StringName name;
        std::vector<Way> ways;
        float wanted = 0.0f, shown = 0.0f;
    };
    std::vector<Way> breath_ways, blink_ways;
    std::vector<Face> faces;
    int root_bone = -1, spine_bone = -1, chest_bone = -1, neck_bone = -1, head_bone = -1;

    vivid_life::Breath breath;
    vivid_life::Blink blinks;
    vivid_life::Lean lean;
    float work = 0.0f, stride = -1.0f, stride_seconds = 1.0f, often = 1.0f;
    Vector3 velocity, up = Vector3(0, 1, 0);
    float gravity = 9.81f;
    float bow = 0.0f;
    bool steady = false;
    void _bow(Skeleton3D *p_skeleton);
    uint64_t frame = 0;

    static std::vector<Way> _read(const Skeleton3D *p_skeleton, const Dictionary &p_from);
    static void _add(Skeleton3D *p_skeleton, const Way &p_way, float p_much);
    void _tilt(Skeleton3D *p_skeleton);

protected:
    static void _bind_methods();

public:
    void setup(const Dictionary &p_numbers);
    // Every frame. p_work: 0 rest .. 1 a run. p_stride: how far the stride is, 0 .. 1, below 0 when she does not step.
    void move(const Vector3 &p_velocity, const Vector3 &p_gravity, float p_work, float p_stride, float p_stride_seconds);
    void set_steady(bool p_steady) { steady = p_steady; } // the clip has its own lean: a blow of the whole body
    void set_bow(float p_angle) { bow = p_angle; } // radians ahead and down from the waist, at once: a blow at something low
    void set_face(const StringName &p_name, float p_much); // goes there softly
    void set_blinking(float p_often) { often = p_often; }  // 1 at rest, less when the eyes are busy, 0 never
    void blink() { blinks.start(); }
    float get_effort() const { return breath.effort; } // 0 rested .. 1 out of breath

    void _process_modification() override;

    Dictionary probe() const; // for tests and films
};

} // namespace godot

#endif // VIVID_BODY_LIFE_H
