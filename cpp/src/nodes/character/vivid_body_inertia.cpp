#include "vivid_body_inertia.h"

#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/skeleton3d.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;
using namespace vivid_inertia;

void VividBodyInertia::_bind_methods() {
    ClassDB::bind_method(D_METHOD("begin", "seconds"), &VividBodyInertia::begin);
    ClassDB::bind_method(D_METHOD("is_going_over"), &VividBodyInertia::is_going_over);
}

void VividBodyInertia::begin(float p_seconds) {
    if (p_seconds <= 0.0f) return;
    lasts = p_seconds;
    begins = true;
}

void VividBodyInertia::_process_modification() {
    VIVID_PROF_SCOPE(SPRINGS);
    Skeleton3D *skeleton = get_skeleton();
    if (!skeleton) return;
    const int count = skeleton->get_bone_count();
    if ((int)bones.size() != count) {
        bones.assign(count, Bone());
        known = 0;
    }
    const uint64_t now = Engine::get_singleton()->get_process_frames();
    const float delta = (float)get_process_delta_time();
    const bool passed = now != frame && delta > 0.0f; // the skeleton may ask twice in a frame: only the poses are written again then
    frame = now;
    const bool starts = begins && passed && known >= 2, second = passed && time == 0.0f && !starts;
    if (starts) time = 0.0f;
    if (passed) begins = false;
    const float y = stiffness(MAX(lasts, 0.01f));
    const bool on = starts || time < lasts;
    for (int i = 0; i < count; i++) {
        Bone &b = bones[i];
        const Quaternion turn = skeleton->get_bone_pose_rotation(i);
        const Vector3 at = skeleton->get_bone_pose_position(i);
        if (starts) {
            b.turns.v = to_vector(b.turn * b.turn_before.inverse()) / delta_before;
            b.moves.v = (b.at - b.at_before) / delta_before;
            // Where the old motion would be by now, against where the new one is.
            b.turns.x = to_vector(to_turn(b.turns.v * delta) * b.turn * turn.inverse());
            b.moves.x = b.at + b.moves.v * delta - at;
        } else if (on && passed) {
            if (second) { // only now it is seen how fast the new clip goes: that speed is no part of the difference
                b.turns.v -= to_vector(turn * b.clip_turn.inverse()) / delta;
                b.moves.v -= (at - b.clip_at) / delta;
            }
            b.turns.advance(y, delta);
            b.moves.advance(y, delta);
        }
        Quaternion shown = turn;
        Vector3 stands = at;
        if (on) {
            shown = (to_turn(b.turns.x) * turn).normalized();
            stands = at + b.moves.x;
            skeleton->set_bone_pose_rotation(i, shown);
            skeleton->set_bone_pose_position(i, stands);
        }
        if (!passed) continue;
        b.turn_before = b.turn;
        b.at_before = b.at;
        b.turn = shown;
        b.at = stands;
        b.clip_turn = turn;
        b.clip_at = at;
    }
    if (!passed) return;
    if (!starts) time += delta;
    delta_before = delta;
    known = MIN(known + 1, 2);
}
