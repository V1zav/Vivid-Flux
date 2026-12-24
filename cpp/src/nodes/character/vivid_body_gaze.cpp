#include "vivid_body_gaze.h"

#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/skeleton3d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <cmath>

namespace godot {
namespace {

constexpr float NECK_SHARE = 0.4f;  // of the turn of the head
constexpr float LID_SHARE = 0.35f;  // of the turn of the eye up and down goes the upper lid, as in Blender
constexpr float IRIS_BACK = 0.35f;  // the iris turns back a little inside the eye, as in Blender
constexpr float JUMP = 18.0f;       // degrees at once: from here a blink goes with it
constexpr float WANDER = 1.6f;      // degrees the eyes jump round what they look at ..
constexpr float WANDER_NEAR = 0.5f; // .. and round the eyes of somebody
constexpr float HEAD_QUICK = 9.0f;  // 1/s
constexpr float CHEST_QUICK = 5.0f;

} // namespace

void VividBodyGaze::setup() {
    const Skeleton3D *skeleton = get_skeleton();
    ERR_FAIL_NULL_MSG(skeleton, "VividBodyGaze must be a child of a Skeleton3D");
    chest_bone = skeleton->find_bone("UpperChest");
    neck_bone = skeleton->find_bone("Neck");
    head_bone = skeleton->find_bone("Head");
    const char *sides[2] = { "Right", "Left" };
    for (int i = 0; i < 2; i++) {
        const String side = sides[i];
        eyes[i].eye = skeleton->find_bone(side + String("Eye"));
        eyes[i].iris = skeleton->find_bone(side + String("Iris"));
        eyes[i].lid = skeleton->find_bone(side + String("LidUp"));
        if (eyes[i].eye < 0) VIVID_ERR("[GAZE] no bone ", side, "Eye");
    }
}

void VividBodyGaze::look(const Vector3 &p_target, float p_weight, bool p_head_follows, bool p_contact) {
    target = p_target;
    weight = p_weight;
    head_follows = p_head_follows;
    contact = p_contact;
}

// p_turn is in the frame of the skeleton
void VividBodyGaze::_turn(Skeleton3D *p_skeleton, int p_bone, const Quaternion &p_turn) {
    if (p_bone < 0) return;
    const Quaternion above = p_skeleton->get_bone_global_pose(p_skeleton->get_bone_parent(p_bone)).basis.get_rotation_quaternion();
    p_skeleton->set_bone_pose_rotation(p_bone, above.inverse() * p_turn * above * p_skeleton->get_bone_pose_rotation(p_bone));
}

void VividBodyGaze::_advance(const Vector3 &p_to, float p_near, const Basis &p_stands, float p_delta) {
    shown = Math::move_toward(shown, weight, p_delta * 3.0f);
    if (last.angle_to(p_to) * 57.29578f > JUMP) emit_signal("jumped");
    last = p_to;
    hold -= p_delta;
    if (hold <= 0.0f) { // two of three jumps come back to the target itself
        const bool away = chance.next() > 0.6f;
        const float far = contact ? WANDER_NEAR : WANDER;
        aside = away ? Vector2(chance.next() + chance.next() - 1.0f, (chance.next() + chance.next() - 1.0f) * 0.5f) * (far * 2.0f) : Vector2();
        hold = away ? 0.25f + 0.45f * chance.next() : 0.6f + 1.8f * chance.next();
    }
    const vivid_gaze::Share share = head_follows ? vivid_gaze::share_of(vivid_gaze::angles_of(p_stands.xform_inv(p_to)), p_near) : vivid_gaze::Share();
    chest.advance(share.chest, CHEST_QUICK, p_delta);
    head.advance(share.head, HEAD_QUICK, p_delta);
}

void VividBodyGaze::_process_modification() {
    VIVID_PROF_SCOPE(SPRINGS);
    Skeleton3D *skeleton = get_skeleton();
    if (!skeleton || head_bone < 0 || eyes[0].eye < 0 || eyes[1].eye < 0) return;
    const Transform3D stands = skeleton->get_global_transform();
    const auto place = [&](int i) { return skeleton->get_bone_global_pose(eyes[i].eye).origin; };
    const Vector3 apart = (place(0) - place(1)) * 0.5f, before = (place(0) + place(1)) * 0.5f;
    const Vector3 goal = stands.affine_inverse().xform(target);
    // The skeleton may ask twice in a frame: no time has passed then, only the poses are written again
    const uint64_t now = Engine::get_singleton()->get_process_frames();
    const float delta = now != frame ? (float)get_process_delta_time() : 0.0f;
    if (delta > 0.0f) {
        frame = now;
        // A turned head has carried the eyes along: from near that is ten degrees and more
        const Vector3 neck = skeleton->get_bone_global_pose(neck_bone).origin;
        const Vector3 to = goal - neck - vivid_gaze::turn_of((chest.at + head.at) * shown).xform(before - neck);
        _advance(stands.basis.xform(to).normalized(), Math::rad_to_deg(std::atan(apart.length() * vivid_gaze::MEET / MAX(0.05f, to.length()))), stands.basis, delta);
    }
    if (shown <= 0.0f) return;
    const float k = shown * shown * (3.0f - 2.0f * shown);

    _turn(skeleton, chest_bone, vivid_gaze::turn_of(chest.at * k));
    const Quaternion whole = vivid_gaze::turn_of(head.at * k), low = Quaternion().slerp(whole, NECK_SHARE);
    _turn(skeleton, neck_bone, low);
    _turn(skeleton, head_bone, whole * low.inverse());

    // The eyes last: from where they are now, in the frame of the head as it is now
    const Quaternion rest = skeleton->get_bone_global_rest(head_bone).basis.get_rotation_quaternion();
    const Quaternion frame_of_head = skeleton->get_bone_global_pose(head_bone).basis.get_rotation_quaternion() * rest.inverse();
    const Vector3 from = (place(0) + place(1)) * 0.5f, there = goal - from;
    const Vector3 point = frame_of_head.xform_inv(there.normalized() * MAX(0.05f, there.length()));
    const Vector3 own[2] = { frame_of_head.xform_inv(place(0) - from), frame_of_head.xform_inv(place(1) - from) };
    const Vector2 wanted[2] = { vivid_gaze::eye_turn(point, own[0]), vivid_gaze::eye_turn(point, own[1]) };
    // Both eyes turn aside as one, or the one nearer to its end stops and the other goes on alone
    const Vector2 both = (wanted[0] + wanted[1]) * 0.5f, soft = vivid_gaze::eased(both, std::fabs(wanted[0].x - both.x));
    for (int i = 0; i < 2; i++) {
        Eye &e = eyes[i];
        e.turn = e.turn.move_toward(vivid_gaze::within(soft + wanted[i] - both), vivid_gaze::EYE_SPEED * delta);
        e.off = vivid_gaze::way_of(e.turn).angle_to(point - own[i] * vivid_gaze::MEET) * 57.29578f;
        const Vector2 with = vivid_gaze::within(e.turn + aside);
        const Quaternion turn = vivid_gaze::turn_of(with);
        // The clip may hold a look of its own: ours takes its place, not its side
        const auto put = [&](int bone, const Quaternion &by) {
            if (bone < 0) return;
            const Quaternion above = skeleton->get_bone_global_rest(skeleton->get_bone_parent(bone)).basis.get_rotation_quaternion();
            const Quaternion still = skeleton->get_bone_rest(bone).basis.get_rotation_quaternion();
            skeleton->set_bone_pose_rotation(bone, skeleton->get_bone_pose_rotation(bone).slerp(above.inverse() * by * above * still, k));
        };
        put(e.eye, turn);
        put(e.iris, Quaternion().slerp(turn.inverse(), IRIS_BACK));
        if (e.lid >= 0) _turn(skeleton, e.lid, frame_of_head * vivid_gaze::turn_of(Vector2(0.0f, with.y * LID_SHARE * k)) * frame_of_head.inverse());
    }
}

Dictionary VividBodyGaze::probe() const {
    Dictionary seen;
    seen["chest"] = chest.at;
    seen["head"] = head.at;
    seen["right"] = eyes[0].turn;
    seen["left"] = eyes[1].turn;
    seen["off"] = Vector2(eyes[0].off, eyes[1].off); // degrees past the target
    seen["aside"] = aside;
    return seen;
}

void VividBodyGaze::_bind_methods() {
    ClassDB::bind_method(D_METHOD("setup"), &VividBodyGaze::setup);
    ClassDB::bind_method(D_METHOD("look", "target", "weight", "head_follows", "contact"), &VividBodyGaze::look);
    ClassDB::bind_method(D_METHOD("probe"), &VividBodyGaze::probe);
    ADD_SIGNAL(MethodInfo("jumped"));
}

} // namespace godot
