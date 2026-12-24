#include "vivid_body_springs.h"

#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/skeleton3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>

#include <cmath>

namespace godot {
namespace {

constexpr float JUMP = 4.0f; // metres in a frame: a teleport

std::vector<float> floats(const Array &p_from) {
    std::vector<float> to;
    for (int i = 0; i < p_from.size(); i++) to.push_back((float)(double)p_from[i]);
    return to;
}

Vector3 vector(const Array &p_from) { return Vector3(p_from[0], p_from[1], p_from[2]); }

} // namespace

void VividBodySprings::setup(const Dictionary &p_numbers) {
    Skeleton3D *skeleton = get_skeleton();
    ERR_FAIL_NULL_MSG(skeleton, "VividBodySprings must be a child of a Skeleton3D");
    figure = vivid_springs::Figure();
    lock_bones.clear();
    soft_bones.clear();
    soft_rest.clear();
    fresh = true;

    const Dictionary air = p_numbers["air"];
    figure.air.gravity = air["gravity"];
    figure.air.terminal = air["terminal"];
    figure.air.damp = air["damp"];
    figure.air.felt = air["felt"];
    figure.air.jolt = air["jolt"];
    figure.air.soft_jolt = air["soft_jolt"];

    const Dictionary chains = p_numbers["chains"];
    const Array names = chains.keys();
    for (int n = 0; n < names.size(); n++) {
        const Dictionary c = chains[names[n]];
        const Array bones = c["bones"];
        const int first = skeleton->find_bone(bones[0]);
        if (first < 0) {
            VIVID_ERR("[SPRINGS] no bone ", bones[0]);
            continue;
        }
        const int parent = skeleton->get_bone_parent(first);
        const std::vector<float> length = floats(c["length"]);
        if (c.get("free", false)) {
            vivid_springs::Soft soft;
            soft.parent = figure.number_of(parent);
            soft.rest = skeleton->get_bone_rest(first);
            soft.level = skeleton->get_bone_global_rest(first).basis.get_rotation_quaternion();
            soft.length = length[0];
            soft.hertz = c["hertz"];
            soft.damping = c["damping"];
            soft.limit = c["limit"];
            soft.sag = c["sag"];
            figure.softs.push_back(soft);
            soft_bones.push_back(first);
            soft_rest.push_back(soft.rest.basis.get_rotation_quaternion());
            continue;
        }
        vivid_springs::Lock lock;
        lock.parent = figure.number_of(parent);
        lock.above = skeleton->get_bone_global_rest(parent).basis.get_rotation_quaternion();
        lock.root = skeleton->get_bone_rest(first).origin;
        lock.phase = c["phase"];
        lock.length = length;
        lock.bend = floats(c["bend"]);
        lock.limit = floats(c["limit"]);
        const Array near = c["near"], least = c["least"];
        for (int i = 0; i < near.size(); i++) lock.near.push_back((int)(double)near[i]);
        std::vector<int> numbers;
        for (int i = 0; i < bones.size(); i++) {
            const int bone = skeleton->find_bone(bones[i]);
            const Basis rest = skeleton->get_bone_global_rest(bone).basis;
            numbers.push_back(bone);
            lock.rest.push_back(rest.get_rotation_quaternion());
            lock.dirs.push_back(rest.get_column(1).normalized());
            lock.least.push_back(floats(least[i]));
        }
        figure.locks.push_back(lock);
        lock_bones.push_back(numbers);
    }
    const Array bodies = p_numbers["colliders"];
    for (int i = 0; i < bodies.size(); i++) {
        const Dictionary c = bodies[i];
        vivid_springs::Body body;
        body.bone = figure.number_of(skeleton->find_bone(c["bone"]));
        body.a = vector(c["a"]);
        body.b = vector(c["b"]);
        if (c.has("out")) {
            body.out = vector(c["out"]);
            const Array deep = c["deep"];
            body.deep = Vector2(deep[0], deep[1]);
        }
        figure.bodies.push_back(body);
    }
    figure.chest = figure.number_of(skeleton->find_bone("UpperChest"));
    poses.resize(figure.bones.size());
}

void VividBodySprings::_process_modification() {
    VIVID_PROF_SCOPE(SPRINGS);
    Skeleton3D *skeleton = get_skeleton();
    if (!skeleton || poses.empty()) return;
    const Transform3D stands = skeleton->get_global_transform();
    const Transform3D turned(stands.basis, Vector3());
    for (size_t i = 0; i < poses.size(); i++) poses[i] = turned * skeleton->get_bone_global_pose(figure.bones[i]);

    const Vector3 way = stands.origin - place;
    if (fresh || way.length() > JUMP) {
        figure.start(poses);
        fresh = false;
        place = stands.origin;
        frame = Engine::get_singleton()->get_process_frames();
    } else {
        // The skeleton may ask twice in a frame: no time has passed then, only the poses are written again
        const uint64_t now = Engine::get_singleton()->get_process_frames();
        const float delta = (float)get_process_delta_time();
        if (now != frame && delta > 0.0f) {
            figure.advance(poses, way / delta, wind, stands.basis.get_column(1).normalized(), delta);
            place = stands.origin;
            frame = now;
        }
    }
    for (size_t k = 0; k < lock_bones.size(); k++) {
        const vivid_springs::Lock &lock = figure.locks[k];
        for (size_t i = 0; i < lock_bones[k].size(); i++) {
            skeleton->set_bone_pose_rotation(lock_bones[k][i], lock.turn_before[i].slerp(lock.turn[i], figure.between));
        }
    }
    for (size_t k = 0; k < soft_bones.size(); k++) skeleton->set_bone_pose_rotation(soft_bones[k], soft_rest[k] * figure.softs[k].turn);
}

Dictionary VividBodySprings::probe() const {
    Dictionary seen;
    Skeleton3D *skeleton = get_skeleton();
    if (!skeleton || figure.rods.empty()) return seen;
    const Transform3D stands = skeleton->get_global_transform();
    const Basis back = stands.basis.orthonormalized().inverse();
    seen["speed"] = figure.speed.length();
    Array locks;
    for (size_t k = 0; k < figure.locks.size(); k++) {
        const vivid_springs::Lock &lock = figure.locks[k];
        Dictionary d;
        PackedVector3Array at;   // in her frame, from the root
        PackedFloat32Array lean; // of the pieces against the modelled lock upright, degrees
        const Vector3 root = poses[lock.parent].xform(lock.root);
        Vector3 p = root;
        for (size_t i = 0; i < lock.at.size(); i++) {
            at.push_back(back.xform(lock.at[i] - root));
            lean.push_back(Math::rad_to_deg((float)back.xform(lock.at[i] - p).angle_to(lock.dirs[i])));
            p = lock.at[i];
        }
        d["bone"] = skeleton->get_bone_name(lock_bones[k][0]);
        d["at"] = at;
        d["lean"] = lean;
        d["gap"] = figure.gap(lock);
        locks.push_back(d);
    }
    seen["locks"] = locks;
    Dictionary soft; // degrees
    for (size_t k = 0; k < soft_bones.size(); k++) {
        const Quaternion &q = figure.softs[k].turn; // not get_angle(): acos of a hair over 1 is no number
        soft[skeleton->get_bone_name(soft_bones[k])] = Math::rad_to_deg(2.0f * std::atan2(Vector3(q.x, q.y, q.z).length(), std::abs(q.w)));
    }
    seen["soft"] = soft;
    return seen;
}

void VividBodySprings::_bind_methods() {
    ClassDB::bind_method(D_METHOD("setup", "numbers"), &VividBodySprings::setup);
    ClassDB::bind_method(D_METHOD("set_wind", "wind"), &VividBodySprings::set_wind);
    ClassDB::bind_method(D_METHOD("get_wind"), &VividBodySprings::get_wind);
    ClassDB::bind_method(D_METHOD("probe"), &VividBodySprings::probe);
    ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "wind"), "set_wind", "get_wind");
}

} // namespace godot
