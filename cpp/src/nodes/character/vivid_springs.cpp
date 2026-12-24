#include "vivid_springs.h"

#include <algorithm>
#include <cmath>

using namespace godot;

namespace vivid_springs {
namespace {

constexpr float SMOOTH = 0.06f; // seconds her speed is smoothed over

// Exact at any small angle: Godot's own takes a turn below 0.03 deg for none, and a lock that hardly swings froze.
Quaternion between_ways(const Vector3 &p_from, const Vector3 &p_to) {
    const float d = p_from.dot(p_to);
    if (d < -0.9999f) return Quaternion(p_from, p_to);
    const Vector3 c = p_from.cross(p_to);
    return Quaternion(c.x, c.y, c.z, 1.0f + d).normalized();
}

Vector3 no_more_than(const Vector3 &p_v, float p_most) {
    const float l = p_v.length();
    return l > p_most ? p_v * (p_most / l) : p_v;
}

} // namespace

void lengths(std::vector<Vector3> &r_at, const Vector3 &p_root, const std::vector<float> &p_length) {
    constexpr int MOST = 16;
    const int n = std::min((int)r_at.size(), MOST);
    Vector3 d[MOST];
    float c[MOST], y[MOST];
    for (int turn = 0; turn < 2; turn++) {
        Vector3 p = p_root;
        float worst = 0.0f;
        for (int i = 0; i < n; i++) {
            d[i] = r_at[i] - p;
            p = r_at[i];
            const float l = std::max(1e-6f, (float)d[i].length());
            d[i] /= l;
            y[i] = l - p_length[i];
            worst = std::max(worst, std::abs(y[i]));
        }
        if (worst < 1e-6f) return;
        for (int i = 0; i < n; i++) {
            const float o = i > 0 ? -d[i].dot(d[i - 1]) : 0.0f;
            const float m = i > 0 ? 2.0f - o * c[i - 1] : 1.0f;
            c[i] = i + 1 < n ? -d[i].dot(d[i + 1]) / m : 0.0f;
            y[i] = (y[i] - (i > 0 ? o * y[i - 1] : 0.0f)) / m;
        }
        for (int i = n - 2; i >= 0; i--) y[i] -= c[i] * y[i + 1];
        for (int i = 0; i < n; i++) {
            if (i + 1 < n) r_at[i] += d[i + 1] * y[i + 1];
            r_at[i] -= d[i] * y[i];
        }
    }
}

void hang(Lock &r_lock, const Transform3D &p_above) {
    const size_t n = r_lock.dirs.size();
    r_lock.felt.assign(n, Vector3());
    r_lock.at.resize(n);
    r_lock.turn.resize(n);
    const Quaternion turned = p_above.basis.get_rotation_quaternion() * r_lock.above.inverse();
    Vector3 p = p_above.xform(r_lock.root);
    for (size_t i = 0; i < n; i++) {
        p += turned.xform(r_lock.dirs[i]) * r_lock.length[i];
        r_lock.at[i] = p;
        r_lock.turn[i] = (i > 0 ? r_lock.rest[i - 1] : r_lock.above).inverse() * r_lock.rest[i];
    }
    r_lock.before = r_lock.at;
    r_lock.turn_before = r_lock.turn;
}

void step_lock(Lock &r_lock, const Air &p_air, const Transform3D &p_above, const Transform3D &p_carry, const Blow &p_blow, const std::vector<Rod> &p_rods) {
    Lock &k = r_lock;
    const int n = (int)k.dirs.size();
    const Vector3 up = p_blow.up;
    const Quaternion head = p_above.basis.get_rotation_quaternion() * k.above.inverse(); // its turn since rest
    const Quaternion hanging = between_ways(head.xform(Vector3(0, 1, 0)), up) * head;
    const Vector3 root = p_above.xform(k.root);
    static thread_local std::vector<Vector3> next, was; // was: where its points were, carried along
    next.resize(n);
    was.resize(n);
    // gusts, and a wave that runs down the lock
    const float force = p_blow.wind.length();
    const Vector3 aside = p_blow.wind.cross(up).normalized() * (force * 0.30f);
    const Vector3 lift = up * (force * 0.16f);
    const Vector3 gust = p_blow.wind * (0.78f + 0.22f * std::sin(p_blow.wave * 0.23f + k.phase) * std::sin(p_blow.wave * 0.11f + 1.3f));
    const float drag = p_air.gravity / (p_air.terminal * p_air.terminal);
    Vector3 pull = hanging.xform(k.dirs[0]);
    for (int i = 0; i < n; i++) { // the weight of all that hangs below pulls along the lock: in the modelled shape no force is left over
        // a jolt of the chest harder than `jolt` carries the lock along unfelt
        const Vector3 ride = p_carry.xform(k.at[i]) - k.at[i];
        k.felt[i] += no_more_than(ride / STEP - k.felt[i], p_air.jolt * STEP);
        const Vector3 p = k.at[i] + ride - k.felt[i] * STEP;
        const Vector3 v = (k.at[i] - k.before[i]) / STEP;
        was[i] = p;
        const Vector3 w = gust + aside * std::sin(p_blow.wave - i + k.phase) + lift * std::sin(p_blow.wave * 0.73f - 0.8f * i + 2.0f * k.phase) - v;
        Vector3 a = pull * (p_air.gravity * (n - i)) + w * (w.length() * drag) - v * p_air.damp + p_blow.push;
        if (i + 1 < n) {
            pull = hanging.xform(k.dirs[i + 1]);
            a -= pull * (p_air.gravity * (n - i - 1));
        }
        next[i] = p + v * STEP + a * (STEP * STEP);
    }
    lengths(next, root, k.length);
    Quaternion turned = head;
    Vector3 p = root;
    for (int i = 0; i < n; i++) { // bending
        const Vector3 goal = turned.xform(k.dirs[i]);
        next[i] += (p + goal * k.length[i] - next[i]) * k.bend[i];
        turned = between_ways(goal, (next[i] - p).normalized()) * turned;
        p = next[i];
    }
    lengths(next, root, k.length);
    for (int turn = 0; turn < 2; turn++) { // pushed out, brought back to its length, pushed out again
        bool met = false;
        for (int i = 0; i < n; i++) {
            for (size_t j = 0; j < k.near.size() && !p_rods.empty(); j++) {
                const Rod &rod = p_rods[k.near[j]];
                const float least = k.least[i][j];
                const Vector3 from = next[i] - rod.a;
                const float along = from.dot(rod.way) * rod.share;
                Vector3 off = from - rod.way * std::clamp(along, 0.0f, 1.0f);
                if (rod.trunk && along > 0.0f && along < 1.0f) {
                    const float deep = off.dot(rod.out);
                    if (deep < 0.0f) { // behind the axis of a rod of the trunk is inside the trunk: out on its own side
                        off -= rod.out * deep;
                        const float room = least * least - off.length_squared();
                        if (deep > -(rod.deep.x + (rod.deep.y - rod.deep.x) * along) && room > 0.0f) {
                            next[i] += rod.out * (std::sqrt(room) - deep);
                            was[i] = was[i].lerp(next[i], 0.3f);
                            met = true;
                        }
                        continue;
                    }
                }
                if (off.length_squared() < least * least) {
                    const Vector3 on = next[i] - off;
                    const Vector3 came = was[i] - on;
                    next[i] = on + (off.dot(came) < 0.0f && !rod.trunk ? came : off).normalized() * least; // through the axis in one step: back to the side it came from
                    was[i] = was[i].lerp(next[i], 0.3f); // rubs on it
                    met = true;
                }
            }
        }
        if (!met) break;
        if (turn == 0) lengths(next, root, k.length);
    }
    turned = head;
    p = root;
    k.turn_before = k.turn;
    for (int i = 0; i < n; i++) { // exact lengths, no joint past its limit; the points turn the bones
        const Vector3 goal = turned.xform(k.dirs[i]);
        Vector3 along = (next[i] - p).normalized();
        Quaternion bent = between_ways(goal, along);
        if (goal.dot(along) < std::cos(k.limit[i])) {
            bent = Quaternion(goal.cross(along).normalized(), k.limit[i]);
            along = bent.xform(goal);
        }
        p += along * k.length[i];
        const Quaternion upper = turned * (i > 0 ? k.rest[i - 1] : k.above);
        turned = (bent * turned).normalized();
        k.turn[i] = (upper.inverse() * turned * k.rest[i]).normalized();
        k.before[i] = was[i];
        k.at[i] = p;
    }
}

void settle(Soft &r_soft, const Transform3D &p_above) {
    const Transform3D rest = p_above * r_soft.rest;
    r_soft.tip = rest.origin + rest.basis.get_column(1).normalized() * r_soft.length;
    r_soft.off = Vector3();
    r_soft.speed = Vector3();
    r_soft.turn = Quaternion();
}

void step_soft(Soft &r_soft, const Air &p_air, const Transform3D &p_above, const Vector3 &p_up, const Vector3 &p_push, float p_delta) {
    Soft &s = r_soft;
    const float h = std::max(p_delta, 1e-5f);
    const Transform3D rest = p_above * s.rest;
    const Quaternion straight = rest.basis.get_rotation_quaternion();
    const Vector3 along = rest.basis.get_column(1).normalized();
    const Vector3 tip = rest.origin + along * s.length;
    // The place at rest moves evenly through the frame. Seen from it the spring is free, and `speed` is that of the tip in the world.
    const Vector3 ride = (tip - s.tip) / h;
    s.tip = tip;
    // the weight, less what the modelled shape already bears
    const Vector3 pull = p_push + ((straight * s.level.inverse()).xform(Vector3(0, 1, 0)) - p_up) * (p_air.gravity * s.sag);
    const float w = (float)Math_TAU * s.hertz;
    const float fade = s.damping * w;
    const float round = w * std::sqrt(std::max(1e-4f, 1.0f - s.damping * s.damping));
    const float e = std::exp(-fade * h), co = std::cos(round * h), si = std::sin(round * h) / round;
    const Vector3 middle = pull / (w * w);
    const Vector3 x = s.off - middle, u = s.speed - ride;
    s.off = middle + (x * co + (u + x * fade) * si) * e;
    s.speed = ride + (u * co - (u * fade + x * (w * w)) * si) * e;
    const Vector3 across = s.off - along * along.dot(s.off);
    const float far = across.length();
    if (far < 1e-6f) {
        s.turn = Quaternion();
        return;
    }
    const float angle = s.limit * std::tanh(far / (s.length * s.limit)); // softer and softer towards its limit, no stop is seen
    s.turn = straight.inverse() * Quaternion(along.cross(across / far).normalized(), angle) * straight;
}

int Figure::number_of(int p_bone) {
    const auto found = std::find(bones.begin(), bones.end(), p_bone);
    if (found != bones.end()) return (int)(found - bones.begin());
    bones.push_back(p_bone);
    return (int)bones.size() - 1;
}

void Figure::start(const std::vector<Transform3D> &p_poses) {
    was = here = p_poses;
    chest_was = p_poses[chest];
    time = 0.0f;
    between = 0.0f;
    speed = way = Vector3();
    for (Lock &k : locks) hang(k, p_poses[k.parent]);
    for (Soft &s : softs) settle(s, p_poses[s.parent]);
    rods.assign(bodies.size(), Rod());
}

void Figure::advance(const std::vector<Transform3D> &p_poses, const Vector3 &p_speed, const Vector3 &p_wind, const Vector3 &p_up, float p_delta) {
    const float delta = std::max(p_delta, 1e-5f);
    const Vector3 before = speed;
    speed = speed.lerp(p_speed, 1.0f - std::exp(-delta / SMOOTH));
    const Vector3 push = no_more_than((before - speed) / delta, air.soft_jolt);
    for (Soft &s : softs) step_soft(s, air, p_poses[s.parent], p_up, push, delta);

    // Steps of the hair fall somewhere inside the frame: the poses are taken where they fall, or the bones would jerk at any rate but 60
    const float early = time;
    time += delta;
    int steps = (int)(time / STEP);
    time -= steps * STEP;
    const bool late = steps > MOST_STEPS;
    steps = std::min(steps, MOST_STEPS);
    for (int k = 0; k < steps; k++) {
        const float part = late ? float(k + 1) / steps : std::clamp(((k + 1) * STEP - early) / delta, 0.0f, 1.0f);
        for (size_t i = 0; i < p_poses.size(); i++) here[i] = was[i].interpolate_with(p_poses[i], part);
        _step(speed, p_wind, p_up);
    }
    was = p_poses;
    between = time / STEP;
}

void Figure::_step(const Vector3 &p_speed, const Vector3 &p_wind, const Vector3 &p_up) {
    const float pace = p_speed.length();
    const Vector3 last = way;
    way = pace > 1e-3f ? p_speed * (std::tanh(pace / air.felt) * air.felt / pace) : Vector3();
    Blow blow;
    blow.push = no_more_than((last - way) / STEP, air.jolt);
    blow.wind = p_wind - way;
    blow.up = p_up;
    wave = std::fmod(wave + STEP * (float)Math_TAU * (0.9f + 0.35f * blow.wind.length()), (float)Math_TAU * 100.0f);
    blow.wave = wave;
    for (size_t i = 0; i < bodies.size(); i++) {
        const Body &b = bodies[i];
        const Transform3D &there = here[b.bone];
        Rod &rod = rods[i];
        rod.a = there.xform(b.a);
        rod.way = there.xform(b.b) - rod.a;
        rod.share = 1.0f / std::max(1e-9f, (float)rod.way.length_squared());
        rod.trunk = b.out != Vector3();
        rod.out = there.basis.xform(b.out).normalized();
        rod.deep = b.deep;
    }
    const Transform3D carry = here[chest] * chest_was.affine_inverse();
    chest_was = here[chest];
    for (Lock &k : locks) step_lock(k, air, here[k.parent], carry, blow, rods);
}

float Figure::gap(const Lock &p_lock) const {
    float nearest = 1e9f;
    for (size_t i = 0; i < p_lock.at.size(); i++) {
        for (size_t j = 0; j < p_lock.near.size(); j++) {
            const Rod &rod = rods[p_lock.near[j]];
            const Vector3 from = p_lock.at[i] - rod.a;
            const float along = from.dot(rod.way) * rod.share;
            const Vector3 off = from - rod.way * std::clamp(along, 0.0f, 1.0f);
            // behind the back is out of the trunk: the same rule as in step_lock
            if (rod.trunk && along > 0.0f && along < 1.0f && off.dot(rod.out) <= -(rod.deep.x + (rod.deep.y - rod.deep.x) * along)) continue;
            nearest = std::min(nearest, (float)off.length() - p_lock.least[i][j]);
        }
    }
    return nearest;
}

} // namespace vivid_springs
