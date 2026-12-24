#ifndef VIVID_HISTORY_H
#define VIVID_HISTORY_H

#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

// HISTORY: what has to be remembered to take a stretch of the past back. No engine here, tests: history.*.
//
// Friction and collisions cannot be computed backwards: many pasts lead to one present, and stepping a
// solver with a negative time looks wrong (Twigg & James, "Backward Steps in Rigid Body Simulation",
// 2008). So nothing is stepped back. A few moments are remembered and the way between them is worked
// out, which is easy once both ends are known. What lies still costs nothing, so there is no limit in
// seconds, only one in bytes, and past it details go first, never the moments themselves.
namespace vivid_history {

// The flight of one body as a few keys. Between two keys a cubic through both places with both speeds
// (Hermite): for free flight that is the exact parabola, so a fall of any length is two keys, and every
// bounce adds one or two. A key is written when the cubic would miss a sample by more than the eye sees.
class Track {
public:
    struct Key {
        double t = 0.0; // world clock
        godot::Vector3 at, v;
        godot::Quaternion turn;
    };
    static constexpr int MAX_KEYS = 192; // past it the older half loses every second one
    static constexpr int WINDOW = 24;    // samples the cubic is held against

    // One step of a moving body. p_radius: of the body, says how much a turn moves its rim.
    void add(double p_time, const godot::Transform3D &p_at, const godot::Vector3 &p_v, float p_radius);
    // It stands here and stands still: born, let go, come to rest, woken.
    void stop(double p_time, const godot::Transform3D &p_at);
    // Was here before everything known of it; the way from here to there is made up.
    void before(double p_time, const godot::Transform3D &p_at);

    bool empty() const { return keys.empty(); }
    double first() const { return keys.empty() ? 0.0 : keys.front().t; }
    double last() const { return window.empty() ? (keys.empty() ? 0.0 : keys.back().t) : window.back().t; }
    godot::Transform3D at(double p_time) const;
    godot::Vector3 speed(double p_time) const;
    godot::Vector3 spin(double p_time) const; // rad/s
    bool moved_after(double p_time) const;
    void reach(double p_time, godot::Vector3 &r_lo, godot::Vector3 &r_hi) const; // box of its places after p_time
    // Stretches after p_time in which it moved, newest first.
    void moving(double p_time, std::vector<std::pair<double, double>> &r_spans) const;
    // Forgets everything after p_time; it goes on from there at p_now.
    void cut(double p_time, double p_now);
    int key_count() const { return (int)(keys.size() + window.size()); }
    size_t bytes() const { return keys.capacity() * sizeof(Key) + window.capacity() * sizeof(Key); }

private:
    std::vector<Key> keys, window; // window: since the last key, not judged yet
    bool _find(double p_time, Key &r_a, Key &r_b) const;
    void _push(const Key &p_key);
};

// The blows of a world and what each has touched. A blow is everything one brush did, down to the dent
// a stone it set free made a minute later (CAUSE in vivid_voxel_edits.h).
struct Blow {
    uint32_t id = 0;
    double start = 0.0, last = 0.0;  // world clock; of its last mark on the land
    godot::Vector2i lo{ INT32_MAX, INT32_MAX }, hi{ INT32_MIN, INT32_MIN }; // columns it reached
    std::vector<uint32_t> after;     // struck something these had set free: cannot stay without them
};

class Journal {
public:
    uint32_t begin(double p_time); // a new blow
    // The same, for something done at a place: what goes on there without a pause (a beam carves every
    // tick, a spell in five cuts at once) is one blow.
    uint32_t begin(double p_time, const godot::Vector2i &p_lo, const godot::Vector2i &p_hi);
    void touch(uint32_t p_id, double p_time, const godot::Vector2i &p_lo, const godot::Vector2i &p_hi);
    void link(uint32_t p_later, uint32_t p_earlier);
    const Blow *find(uint32_t p_id) const;
    size_t size() const { return blows.size(); }
    // The same blows and those that cannot stay without them, sorted.
    std::vector<uint32_t> with_followers(std::vector<uint32_t> p_ids, double p_after) const;
    void forget(uint32_t p_id);
    void back_to(uint32_t p_id, double p_time); // what it did after p_time is undone
    // A number met in the land and not known here (the land was saved after the journal).
    bool knows(uint32_t p_id) const { return p_id < next; }
    void meet(uint32_t p_id, double p_time, const godot::Vector2i &p_lo, const godot::Vector2i &p_hi);
    void clear() { *this = Journal(); }

    // Appended to the file: only what changed since the last call, the later record counts. An end cut
    // off by a crash is ignored.
    std::vector<uint8_t> take_changes();
    std::vector<uint8_t> everything();
    // True if the file holds much more than it has to.
    bool read(const uint8_t *p_data, size_t p_size);

private:
    std::map<uint32_t, Blow> blows;
    std::vector<uint32_t> changed, gone;
    uint32_t next = 1;
    static constexpr double PAUSE = 0.25;   // seconds; a longer one ends a blow
    static constexpr double LONGEST = 10.0; // and so does this: a beam held for minutes is several
    struct Going { uint32_t id = 0; double start = 0.0, last = -1e300; godot::Vector2i lo, hi; };
    Going going[8]; // what is being done right now; several at once in a fight
    void _changed(uint32_t p_id);
    static void _write(std::vector<uint8_t> &r_out, const Blow &p_blow, bool p_gone);
};

// PACE: the time on screen for a stretch of the past. What moved gets its share, idle hours get none.
class Pace {
public:
    static constexpr double QUICKER = 1.6; // than it happened
    static constexpr double LONG = 3.5;    // seconds; past it more past means a quicker pace, not a longer show
    Pace() = default;
    // Back from p_from to p_to; p_busy: stretches in which something happened, in any order.
    Pace(double p_from, double p_to, std::vector<std::pair<double, double>> p_busy);
    double lasts() const { return seconds; }
    double at(double p_seconds) const; // the moment on screen; never goes forward

private:
    double from = 0.0, to = 0.0, seconds = 0.0, total = 0.0;
    std::vector<std::pair<double, double>> busy; // newest first, apart: later end, earlier end
};

} // namespace vivid_history

#endif // VIVID_HISTORY_H
