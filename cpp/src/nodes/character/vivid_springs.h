#ifndef VIVID_SPRINGS_H
#define VIVID_SPRINGS_H

#include <godot_cpp/variant/quaternion.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <vector>

// SPRINGS: hair and the soft parts of a body. Pure numbers, no nodes: the tests know the answers.
//
// HAIR: chains with weight. Each step: weight, air, bending, lengths, bodies (order of Han and Harada
// 2012, the hair of TressFX). The weight is shared out so that a lock as it was modelled is in balance
// while the head is upright; the head tilts and the lock stays hanging, only its first centimetres go
// along. Steps are always 1/60 s, what is between them is blended.
// SOFT parts (chest, seat): one short bone each, a weight on a damped spring (a frequency and a damping
// ratio, as such parts are measured). The step is the exact solution, so it is stable and the same at
// any frame rate, and it needs no fixed step: it takes the frame as it is.
//
// The world here is the frame of the character turned like the world but standing where she stands:
// her way through it comes as air against the hair and as a push when it changes.
// The preview in Blender does the same (vela_tools.py: lock_step, soft_step); the numbers come from there.
namespace vivid_springs {

constexpr float STEP = 1.0f / 60.0f;
constexpr int MOST_STEPS = 4; // after a hitch the rest of the time is dropped

struct Air {
    float gravity = 9.81f;
    float terminal = 4.5f; // the wind that is as strong as the weight
    float damp = 4.0f;
    float felt = 2.5f;     // of her own speed the hair never feels more
    float jolt = 5.0f;     // no start or stop is felt harder than this, m/s2: less than the gravity, or a lock goes slack
    float soft_jolt = 12.0f; // the same for the soft parts
};

struct Lock {
    int parent = 0;                             // number of the pose
    godot::Vector3 root;                        // in the frame of the bone above
    godot::Quaternion above;                    // turn of that bone at rest, in the skeleton
    std::vector<godot::Quaternion> rest;        // the same of its own bones
    std::vector<godot::Vector3> dirs;           // the pieces at rest, in the skeleton
    std::vector<float> length, bend, limit;     // bend: share of the way back to the shape in a step; limit of a joint, radians
    float phase = 0.0f;
    std::vector<int> near;                      // the bodies it can reach ..
    std::vector<std::vector<float>> least;      // .. and how near a joint may come to the axis of each

    std::vector<godot::Vector3> at, before;     // the ends of the pieces
    std::vector<godot::Vector3> felt;           // the speed of the chest at each point, as the hair knows it
    std::vector<godot::Quaternion> turn, turn_before; // poses of the bones after this step and the one before
};

struct Soft {
    int parent = 0;
    godot::Transform3D rest;    // in the frame of the bone above
    godot::Quaternion level;    // turn of the soft bone at rest, in the skeleton: there its weight is in balance
    float length = 0.07f;
    float hertz = 4.0f;
    float damping = 0.35f;      // 1 = comes back without passing over
    float limit = 0.2f;         // radians it never quite reaches
    float sag = 0.5f;           // share of the weight it feels when the body leans

    godot::Vector3 off, speed;  // of its tip against the place at rest
    godot::Vector3 tip;         // that place, where it was
    godot::Quaternion turn;     // added to the pose at rest
};

struct Body {
    int bone = 0;
    godot::Vector3 a, b;
    godot::Vector3 out;    // a rod of the trunk: whatever gets inside leaves on this side ..
    godot::Vector2 deep;   // .. if it is no deeper behind the axis than this, at `a` and at `b`
};

// A body in this step.
struct Rod {
    godot::Vector3 a, way, out;
    godot::Vector2 deep;
    float share = 0.0f; // one through its length squared
    bool trunk = false;
};

struct Blow { // what the locks feel in this step
    godot::Vector3 wind;  // the air against them
    godot::Vector3 push;  // her start or stop
    godot::Vector3 up = godot::Vector3(0, 1, 0);
    float wave = 0.0f;
};

// All lengths of a chain at once: Newton on a system of three diagonals. Point after point (the usual way)
// does not hand the weight up the chain in time and the lock creeps away from its shape.
void lengths(std::vector<godot::Vector3> &r_at, const godot::Vector3 &p_root, const std::vector<float> &p_length);

// The lock in its modelled shape, at rest.
void hang(Lock &r_lock, const godot::Transform3D &p_above);
// `p_carry`: the way of the chest in this step.
void step_lock(Lock &r_lock, const Air &p_air, const godot::Transform3D &p_above, const godot::Transform3D &p_carry,
               const Blow &p_blow, const std::vector<Rod> &p_rods);

void settle(Soft &r_soft, const godot::Transform3D &p_above);
// `p_push`: what else pulls at it, m/s2. Any `p_delta`.
void step_soft(Soft &r_soft, const Air &p_air, const godot::Transform3D &p_above, const godot::Vector3 &p_up,
               const godot::Vector3 &p_push, float p_delta);

// All of one character. The poses are those of the bones in `bones`, in the order of that list.
struct Figure {
    Air air;
    std::vector<int> bones; // of the skeleton, each once
    std::vector<Lock> locks;
    std::vector<Soft> softs;
    std::vector<Body> bodies;
    int chest = 0;

    godot::Vector3 speed;   // hers, smoothed
    godot::Vector3 way;     // the part of it that the hair feels
    std::vector<Rod> rods;  // after the last step
    float between = 0.0f;   // of the way from the last step but one to the last one

    int number_of(int p_bone); // place in `bones`
    void start(const std::vector<godot::Transform3D> &p_poses);
    void advance(const std::vector<godot::Transform3D> &p_poses, const godot::Vector3 &p_speed, const godot::Vector3 &p_wind,
                 const godot::Vector3 &p_up, float p_delta);
    // How far the nearest joint of a lock is from the bodies, metres (0 = it lies on one).
    float gap(const Lock &p_lock) const;

private:
    std::vector<godot::Transform3D> was, here; // poses of the last frame, poses at the step
    godot::Transform3D chest_was;              // at the last step
    float time = 0.0f, wave = 0.0f;
    void _step(const godot::Vector3 &p_speed, const godot::Vector3 &p_wind, const godot::Vector3 &p_up);
};

} // namespace vivid_springs

#endif // VIVID_SPRINGS_H
