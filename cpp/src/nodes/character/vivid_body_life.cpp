#include "vivid_body_life.h"

#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/skeleton3d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <cmath>

namespace godot {
namespace {

constexpr float FACE_SECONDS = 0.22f;  // in which a face goes 63 % of the way
constexpr float HEAD_LEVEL = 0.7f;     // of the lean the neck and the head take back: she keeps the horizon

Quaternion turned(const Vector3 &p_turn) {
    const float angle = p_turn.length();
    return angle < 1e-6f ? Quaternion() : Quaternion(p_turn / angle, angle);
}

} // namespace

std::vector<VividBodyLife::Way> VividBodyLife::_read(const Skeleton3D *p_skeleton, const Dictionary &p_from) {
    std::vector<Way> ways;
    const Array names = p_from.keys();
    for (int i = 0; i < names.size(); i++) {
        const Array n = p_from[names[i]];
        Way way;
        way.bone = p_skeleton->find_bone(names[i]);
        if (way.bone < 0 || n.size() != 6) {
            VIVID_ERR("[LIFE] no bone ", names[i]);
            continue;
        }
        // The numbers are in the axes of the skeleton, a pose is in those of the bone above
        const int above = p_skeleton->get_bone_parent(way.bone);
        const Basis back = above < 0 ? Basis() : p_skeleton->get_bone_global_rest(above).basis.orthonormalized().inverse();
        way.move = back.xform(Vector3(n[0], n[1], n[2]));
        way.turn = back.xform(Vector3(n[3], n[4], n[5]));
        ways.push_back(way);
    }
    return ways;
}

void VividBodyLife::setup(const Dictionary &p_numbers) {
    Skeleton3D *skeleton = get_skeleton();
    ERR_FAIL_NULL_MSG(skeleton, "VividBodyLife must be a child of a Skeleton3D");
    root_bone = skeleton->find_bone("Root");
    spine_bone = skeleton->find_bone("Spine");
    chest_bone = skeleton->find_bone("Chest");
    neck_bone = skeleton->find_bone("Neck");
    head_bone = skeleton->find_bone("Head");
    breath_ways = _read(skeleton, p_numbers["breath"]);
    faces.clear();
    blink_ways.clear();
    const Dictionary all = p_numbers["faces"];
    const Array names = all.keys();
    for (int i = 0; i < names.size(); i++) {
        const std::vector<Way> ways = _read(skeleton, all[names[i]]);
        if (String(names[i]) == "blink") {
            blink_ways = ways;
        } else {
            Face face;
            face.name = names[i];
            face.ways = ways;
            faces.push_back(face);
        }
    }
}

void VividBodyLife::move(const Vector3 &p_velocity, const Vector3 &p_gravity, float p_work, float p_stride, float p_stride_seconds) {
    velocity = p_velocity;
    gravity = p_gravity.length();
    if (gravity > 0.1f) up = -p_gravity / gravity;
    work = p_work;
    stride = p_stride;
    stride_seconds = p_stride_seconds;
}

void VividBodyLife::set_face(const StringName &p_name, float p_much) {
    for (Face &face : faces) {
        if (face.name == p_name) {
            face.wanted = p_much;
            return;
        }
    }
    VIVID_ERR("[LIFE] no face ", p_name);
}

void VividBodyLife::_add(Skeleton3D *p_skeleton, const Way &p_way, float p_much) {
    if (std::abs(p_much) < 1e-4f) return;
    p_skeleton->set_bone_pose_rotation(p_way.bone, turned(p_way.turn * p_much) * p_skeleton->get_bone_pose_rotation(p_way.bone));
    if (p_way.move != Vector3()) p_skeleton->set_bone_pose_position(p_way.bone, p_skeleton->get_bone_pose_position(p_way.bone) + p_way.move * p_much);
}

// The whole body about the soles, the head stays nearly level. Done on the bones, not on the node: for the
// hair and the look the frame of the skeleton stays upright.
void VividBodyLife::_tilt(Skeleton3D *p_skeleton) {
    if (root_bone < 0 || lean.at.length_squared() < 1e-7f) return;
    const Basis stands = p_skeleton->get_global_transform().basis.orthonormalized();
    const Vector3 turn = stands.inverse().xform(up.cross(lean.at));
    const Quaternion q = turned(turn);
    p_skeleton->set_bone_pose_position(root_bone, q.xform(p_skeleton->get_bone_pose_position(root_bone)));
    p_skeleton->set_bone_pose_rotation(root_bone, q * p_skeleton->get_bone_pose_rotation(root_bone));
    for (const int bone : { neck_bone, head_bone }) {
        if (bone < 0) continue;
        const Quaternion above = p_skeleton->get_bone_global_pose(p_skeleton->get_bone_parent(bone)).basis.get_rotation_quaternion();
        const Quaternion back = turned(turn * (-0.5f * HEAD_LEVEL));
        p_skeleton->set_bone_pose_rotation(bone, above.inverse() * back * above * p_skeleton->get_bone_pose_rotation(bone));
    }
}

// Bone poses above are read after the one below has turned: each takes half of the way.
void VividBodyLife::_bow(Skeleton3D *p_skeleton) {
    if (std::abs(bow) < 1e-3f) return;
    const Quaternion half(Vector3(1, 0, 0), -0.5f * bow); // she looks along -Z
    for (const int bone : { spine_bone, chest_bone }) {
        if (bone < 0) continue;
        const Quaternion above = p_skeleton->get_bone_global_pose(p_skeleton->get_bone_parent(bone)).basis.get_rotation_quaternion();
        p_skeleton->set_bone_pose_rotation(bone, above.inverse() * half * above * p_skeleton->get_bone_pose_rotation(bone));
    }
}

void VividBodyLife::_process_modification() {
    VIVID_PROF_SCOPE(SPRINGS);
    Skeleton3D *skeleton = get_skeleton();
    if (!skeleton || breath_ways.empty()) return;
    // The skeleton may ask twice in a frame: no time has passed then, only the poses are written again
    const uint64_t now = Engine::get_singleton()->get_process_frames();
    const float delta = (float)get_process_delta_time();
    if (now != frame && delta > 0.0f) {
        frame = now;
        breath.advance(work, stride, stride_seconds, delta);
        blinks.advance(often, delta);
        if (steady) lean.known = velocity; // as if nothing sped her up: she comes upright
        lean.advance(velocity, up, gravity, delta);
        for (Face &face : faces) face.shown += (face.wanted - face.shown) * (1.0f - std::exp(-delta / FACE_SECONDS));
    }
    const float air = breath.air(), shut = blinks.shut();
    for (const Way &way : breath_ways) _add(skeleton, way, air);
    for (const Face &face : faces) {
        for (const Way &way : face.ways) {
            bool lid = false; // a closing lid leaves its face, or it would close too far or not at all
            for (const Way &b : blink_ways) lid = lid || b.bone == way.bone;
            _add(skeleton, way, face.shown * (lid ? 1.0f - shut : 1.0f));
        }
    }
    for (const Way &way : blink_ways) _add(skeleton, way, shut);
    _bow(skeleton);
    _tilt(skeleton);
}

Dictionary VividBodyLife::probe() const {
    Dictionary seen;
    seen["effort"] = breath.effort;
    seen["air"] = breath.air();
    seen["phase"] = breath.phase;
    seen["strides"] = breath.ratio;
    seen["shut"] = blinks.shut();
    seen["lean"] = lean.at * (float)(180.0 / Math_PI); // degrees, in the world
    Dictionary shown;
    for (const Face &face : faces) shown[face.name] = face.shown;
    seen["faces"] = shown;
    return seen;
}

void VividBodyLife::_bind_methods() {
    ClassDB::bind_method(D_METHOD("setup", "numbers"), &VividBodyLife::setup);
    ClassDB::bind_method(D_METHOD("set_steady", "steady"), &VividBodyLife::set_steady);
    ClassDB::bind_method(D_METHOD("set_bow", "angle"), &VividBodyLife::set_bow);
    ClassDB::bind_method(D_METHOD("move", "velocity", "gravity", "work", "stride", "stride_seconds"), &VividBodyLife::move);
    ClassDB::bind_method(D_METHOD("set_face", "name", "much"), &VividBodyLife::set_face);
    ClassDB::bind_method(D_METHOD("set_blinking", "often"), &VividBodyLife::set_blinking);
    ClassDB::bind_method(D_METHOD("blink"), &VividBodyLife::blink);
    ClassDB::bind_method(D_METHOD("get_effort"), &VividBodyLife::get_effort);
    ClassDB::bind_method(D_METHOD("probe"), &VividBodyLife::probe);
}

} // namespace godot
