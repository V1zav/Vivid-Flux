#ifndef VIVID_GAZE_H
#define VIVID_GAZE_H

#include <godot_cpp/variant/quaternion.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

// GAZE: where chest, head and eyes turn to look at a point. Pure numbers, the tests know the answers.
// Angles are degrees to her left and up; she looks along -Z.
//
// The eyes go first, the head joins when the target lies farther aside than the eyes like to turn (Stahl
// 1999), the chest when the neck comes to its end. Whatever head and body do by themselves (a step, a
// breath, a lean), the eyes take it back and stay on the target, as the inner ear makes them do in people.
// So every eye is aimed last, from its own place and in the pose the head really has.
//
// A drawn eye turns five times less than a living one. Aimed plainly it hits its end at once, stands there
// while the head turns and is brought to the point afterwards: a puppet (Pejsa, Mutlu, Gleicher 2013 call it
// OMR-block). Against that: the way to the end gets softer the nearer it is (eased), the eye is no faster than
// a living one (EYE_SPEED), the head goes along with a moving target instead of running after it
// (Follow::advance) and in the end takes nearly all of the angle, so the eyes come back to the middle.
namespace vivid_gaze {

constexpr float EYE_SIDE = 9.5f;   // the drawn eyes may turn so far, as in Blender ..
constexpr float EYE_UP = 4.5f;
constexpr float EYE_DOWN = 5.5f;
constexpr float EASY = 0.55f;      // so much of that they turn exactly and without the head ..
constexpr float REST = 0.2f;       // .. and so much is left to them when the head has come to a far target
constexpr float EYE_SPEED = 260.0f; // degrees/s, a jump of 5 .. 10 degrees in people
constexpr float MEET = 0.5f;       // of the angle between the eyes at a near point: a drawn iris sits 1.4 of its widths before the
                                   // middle of its eye, in people .9, and with all of the angle she squints
constexpr float HEAD_SIDE = 52.0f;
constexpr float HEAD_UP = 24.0f;
constexpr float HEAD_DOWN = 26.0f;
constexpr float NECK_EASY = 34.0f; // the chest helps from here ..
constexpr float CHEST_SIDE = 18.0f; // .. up to this
constexpr float REACH = HEAD_SIDE + CHEST_SIDE + EYE_SIDE; // farther aside she cannot look

godot::Vector2 angles_of(const godot::Vector3 &p_way);
godot::Vector3 way_of(const godot::Vector2 &p_angles);
godot::Quaternion turn_of(const godot::Vector2 &p_angles);

struct Share {
    godot::Vector2 chest, head; // head: neck and head together, on top of the chest
};
// p_near: degrees each eye already turns in to meet at the point, they are lost for looking aside
Share share_of(const godot::Vector2 &p_at, float p_near = 0.0f);

// The turn of one eye in the frame of the head. p_aside: its middle from the middle between the eyes; the target from there too.
godot::Vector2 eye_turn(const godot::Vector3 &p_target, const godot::Vector3 &p_aside);
godot::Vector2 within(const godot::Vector2 &p_turn); // what an eye can do of it
// The same with a soft end: exact up to EASY of the way, then ever less, the direction stays. For both eyes together.
godot::Vector2 eased(const godot::Vector2 &p_turn, float p_near = 0.0f);

// Goes to its goal with a soft start and a soft end and never past a goal that stands (critically damped,
// exact for any step). With a goal that moves it goes along: behind it by (1 - GO_ALONG) * 2 * speed / p_quick
// when that is slow, and as if it did not know where to when the goal jumps.
struct Follow {
    static constexpr float GO_ALONG = 0.8f, JUMPS_FROM = 300.0f; // degrees/s
    godot::Vector2 at, speed, goal;
    void advance(const godot::Vector2 &p_goal, float p_quick, float p_delta);
};

} // namespace vivid_gaze

#endif // VIVID_GAZE_H
