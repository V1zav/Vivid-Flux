#ifndef VIVID_LIFE_H
#define VIVID_LIFE_H

#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>

// LIFE: what a body does by itself, whatever clip it plays. Pure numbers, no nodes: the tests know the answers.
//
// BREATH: 14.6 a minute standing, 42 % of it the way in (Quirk 2013), 50 a minute and deeper in a run,
// where it keeps time with the legs: a whole number of strides for one breath, mostly two (Bramble and
// Carrier 1983). It follows the work slowly and stays for a while after it; people need about a minute,
// here it is shortened on purpose, or nobody would see it.
// BLINKS: 17 a minute at uneven intervals, a quarter of that while the eyes are busy (Bentivoglio 1997);
// the lid falls fast and rises slowly, a third of a second in all (VanderWerf 2003).
// LEAN: the force of the ground must point at the middle of the body, so the body stands along gravity
// plus acceleration: atan(a / g), for a start, a stop and a turn alike (there a is v squared / r).
namespace vivid_life {

constexpr float REST_RATE = 14.6f / 60.0f; // breaths a second ..
constexpr float HARD_RATE = 50.0f / 60.0f;
constexpr float REST_DEPTH = 0.25f;        // .. and how deep, 1 = the slider of the breath in Blender at its end
constexpr float HARD_DEPTH = 0.9f;
constexpr float TIRES = 9.0f;              // seconds in which the breath goes 63 % of the way to the work ..
constexpr float RESTS = 14.0f;             // .. and back
constexpr float IN_STEP = 0.35f;           // effort from which the breath keeps time with the legs
constexpr float LONGEST_IN_STEP = 1.0f;    // seconds: a breath in step is no shorter than this

constexpr float BLINK_EVERY = 60.0f / 17.0f;
constexpr float BLINK_CLOSE = 0.09f;
constexpr float BLINK_OPEN = 0.24f;
constexpr float BLINK_APART = 0.7f;        // two blinks are never nearer than this

constexpr float MOST_LEAN = 0.21f;         // radians, 12 degrees: this game starts far harder than people can

struct Chance { // small and repeatable
    uint32_t state = 0x9E3779B9u;
    float next(); // 0 .. 1
};

struct Breath {
    float effort = 0.0f; // 0 rest, 1 a run
    float phase = 0.0f;  // 0 begins to breathe in
    float depth = REST_DEPTH;
    float strides = 0.0f; // counted while in step
    int ratio = 0;        // strides for a breath, 0: free
    Chance chance;

    // p_work: what she does now, 0 .. 1. p_stride: how far the stride is, 0 .. 1, below 0 when there is none; p_seconds: its length.
    void advance(float p_work, float p_stride, float p_seconds, float p_delta);
    float air() const; // 0 breathed out .. 1 as deep as it goes
};

float breath_rate(float p_effort);
float breath_in_share(float p_effort);
int strides_for_breath(float p_stride_seconds);

struct Blink {
    float wait = 1.5f;   // until the next one
    float since = 10.0f; // since the last one began
    Chance chance;

    void advance(float p_often, float p_delta); // p_often: 1 at rest, less when busy, 0 never
    void start();                               // the eyes jump far: the lids go along
    float shut() const { return shut_at(since); }
    static float shut_at(float p_seconds);
};

// Which way and how far a body tilts that is pushed so, radians
godot::Vector3 lean_for(const godot::Vector3 &p_push, float p_gravity);

struct Lean {
    godot::Vector3 at;    // in the world, across `up`: where the head goes, radians
    godot::Vector3 speed;
    godot::Vector3 known; // the velocity a moment ago
    bool fresh = true;

    void advance(const godot::Vector3 &p_velocity, const godot::Vector3 &p_up, float p_gravity, float p_delta);
};

} // namespace vivid_life

#endif // VIVID_LIFE_H
