#include "vivid_history.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace godot;

namespace vivid_history {

// ===== TRACK =====

static Vector3 place_between(const Track::Key &a, const Track::Key &b, double p_time) {
    const float h = (float)(b.t - a.t);
    if (h <= 0.0f) return b.at;
    const float s = std::clamp((float)((p_time - a.t) / (b.t - a.t)), 0.0f, 1.0f), s2 = s * s, s3 = s2 * s;
    return a.at * (2.0f * s3 - 3.0f * s2 + 1.0f) + a.v * (h * (s3 - 2.0f * s2 + s)) + b.at * (3.0f * s2 - 2.0f * s3) + b.v * (h * (s3 - s2));
}

static Quaternion turn_between(const Track::Key &a, const Track::Key &b, double p_time) {
    if (b.t <= a.t) return b.turn;
    return a.turn.slerp(b.turn, std::clamp((float)((p_time - a.t) / (b.t - a.t)), 0.0f, 1.0f));
}

// Radians, for small angles. Quaternion::angle_to gives NaN for two that are the same but for rounding.
static float apart(const Quaternion &a, const Quaternion &b) { return 2.0f * std::sqrt(std::max(0.0f, 2.0f - 2.0f * std::abs((float)a.dot(b)))); }

static bool still(const Track::Key &a, const Track::Key &b) {
    return a.v == Vector3() && b.v == Vector3() && a.at.distance_squared_to(b.at) < 1e-6f && std::abs(a.turn.dot(b.turn)) > 0.99999f;
}

void Track::_push(const Key &p_key) {
    keys.push_back(p_key);
    if ((int)keys.size() <= MAX_KEYS) return;
    size_t kept = 1; // the first one is where it came from
    for (size_t i = 1; i < keys.size(); i++) if (i >= keys.size() / 2 || i % 2 == 0) keys[kept++] = keys[i];
    keys.resize(kept);
}

void Track::add(double p_time, const Transform3D &p_at, const Vector3 &p_v, float p_radius) {
    Key k;
    k.t = p_time;
    k.at = p_at.origin;
    k.v = p_v;
    k.turn = p_at.basis.get_rotation_quaternion();
    if (keys.empty()) { _push(k); return; }
    if (p_time <= last()) return;
    const float miss = 0.05f + 0.01f * p_radius;
    const Key &from = keys.back();
    const bool fits = std::all_of(window.begin(), window.end(), [&](const Key &w) {
        return place_between(from, k, w.t).distance_squared_to(w.at) < miss * miss && apart(turn_between(from, k, w.t), w.turn) * p_radius < 2.0f * miss;
    });
    if (!fits) {
        const Key end = window.back();
        _push(end);
        window.clear();
    }
    window.push_back(k);
    if ((int)window.size() > WINDOW) { // held against fewer, wider apart
        size_t kept = 0;
        for (size_t i = 1; i < window.size(); i += 2) window[kept++] = window[i];
        if (window.size() % 2 == 1) window[kept++] = window.back();
        window.resize(kept);
    }
}

void Track::stop(double p_time, const Transform3D &p_at) {
    if (!window.empty()) _push(window.back());
    window.clear();
    Key k;
    k.t = p_time;
    k.at = p_at.origin;
    k.turn = p_at.basis.get_rotation_quaternion();
    if (!keys.empty() && still(keys.back(), k)) { // lies on: the second of the two keys moves along
        if (keys.size() > 1 && still(keys[keys.size() - 2], keys.back())) { keys.back().t = std::max(keys.back().t, p_time); return; }
    }
    if (!keys.empty() && p_time <= keys.back().t) k.t = std::nextafter(keys.back().t, 1e300);
    _push(k);
}

void Track::before(double p_time, const Transform3D &p_at) {
    Key k;
    k.t = p_time;
    k.at = p_at.origin;
    k.turn = p_at.basis.get_rotation_quaternion();
    if (keys.empty() || p_time < keys.front().t) keys.insert(keys.begin(), k);
}

bool Track::_find(double p_time, Key &r_a, Key &r_b) const {
    if (keys.empty()) return false;
    if (p_time >= keys.back().t) {
        r_a = keys.back();
        r_b = window.empty() ? keys.back() : window.back();
        return true;
    }
    const auto b = std::upper_bound(keys.begin(), keys.end(), p_time, [](double t, const Key &k) { return t < k.t; });
    r_b = *b;
    r_a = b == keys.begin() ? *b : *(b - 1);
    return true;
}

Transform3D Track::at(double p_time) const {
    Key a, b;
    if (!_find(p_time, a, b)) return Transform3D();
    return Transform3D(Basis(turn_between(a, b, p_time)), place_between(a, b, p_time));
}

Vector3 Track::speed(double p_time) const {
    Key a, b;
    if (!_find(p_time, a, b) || b.t <= a.t || p_time > b.t || p_time < a.t) return Vector3();
    const float h = (float)(b.t - a.t), s = (float)((p_time - a.t) / (b.t - a.t)), s2 = s * s;
    return (a.at - b.at) * ((6.0f * s2 - 6.0f * s) / h) + a.v * (3.0f * s2 - 4.0f * s + 1.0f) + b.v * (3.0f * s2 - 2.0f * s);
}

Vector3 Track::spin(double p_time) const {
    Key a, b;
    if (!_find(p_time, a, b) || b.t <= a.t || p_time > b.t || p_time < a.t) return Vector3();
    Quaternion turn = b.turn * a.turn.inverse();
    if (turn.w < 0.0f) turn = -turn;
    const Vector3 way(turn.x, turn.y, turn.z);
    const float sine = way.length();
    return sine < 1e-5f ? Vector3() : way * (2.0f * std::atan2(sine, (float)turn.w) / sine / (float)(b.t - a.t));
}

void Track::reach(double p_time, Vector3 &r_lo, Vector3 &r_hi) const {
    r_lo = r_hi = at(p_time).origin;
    for (const std::vector<Key> *list : { &keys, &window })
        for (const Key &k : *list) if (k.t > p_time) { r_lo = r_lo.min(k.at); r_hi = r_hi.max(k.at); }
}

bool Track::moved_after(double p_time) const {
    std::vector<std::pair<double, double>> spans;
    moving(p_time, spans);
    return !spans.empty();
}

void Track::moving(double p_time, std::vector<std::pair<double, double>> &r_spans) const {
    const auto look = [&](const Key &a, const Key &b) {
        if (b.t <= p_time || still(a, b)) return;
        const double begin = std::max(a.t, p_time);
        if (!r_spans.empty() && r_spans.back().first == b.t) r_spans.back().first = begin;
        else r_spans.push_back({ begin, b.t });
    };
    if (!window.empty()) look(keys.back(), window.back());
    for (size_t i = keys.size(); i-- > 1;) {
        if (keys[i].t <= p_time) break;
        look(keys[i - 1], keys[i]);
    }
}

void Track::cut(double p_time, double p_now) {
    if (keys.empty()) return;
    const Transform3D here = at(p_time);
    window.clear();
    while (keys.size() > 1 && keys.back().t > p_time) keys.pop_back();
    Key k;
    k.t = std::max(p_time, keys.back().t);
    k.at = here.origin;
    k.turn = here.basis.get_rotation_quaternion();
    if (k.t > keys.back().t) _push(k);
    stop(std::max(p_now, k.t), here);
}

// ===== JOURNAL =====

void Journal::_changed(uint32_t p_id) {
    if (changed.empty() || changed.back() != p_id) changed.push_back(p_id);
}

uint32_t Journal::begin(double p_time) {
    Blow b;
    b.id = next++;
    b.start = b.last = p_time;
    blows[b.id] = b;
    _changed(b.id);
    return b.id;
}

uint32_t Journal::begin(double p_time, const Vector2i &p_lo, const Vector2i &p_hi) {
    for (Going &g : going) {
        if (g.id == 0 || p_time - g.last > PAUSE || p_time < g.last || p_time - g.start > LONGEST) continue;
        if (p_lo.x > g.hi.x + 1 || p_hi.x < g.lo.x - 1 || p_lo.y > g.hi.y + 1 || p_hi.y < g.lo.y - 1 || !blows.count(g.id)) continue;
        g.last = p_time;
        g.lo = p_lo;
        g.hi = p_hi;
        return g.id;
    }
    Going &oldest = *std::min_element(std::begin(going), std::end(going), [](const Going &a, const Going &b) { return a.last < b.last; });
    oldest = Going{ begin(p_time), p_time, p_time, p_lo, p_hi };
    return oldest.id;
}

void Journal::touch(uint32_t p_id, double p_time, const Vector2i &p_lo, const Vector2i &p_hi) {
    const auto it = blows.find(p_id);
    if (it == blows.end()) return;
    Blow &b = it->second;
    b.last = std::max(b.last, p_time);
    b.lo = b.lo.min(p_lo);
    b.hi = b.hi.max(p_hi);
    _changed(p_id);
}

void Journal::link(uint32_t p_later, uint32_t p_earlier) {
    if (p_later == p_earlier || p_earlier == 0) return;
    const auto it = blows.find(p_later);
    if (it == blows.end() || std::find(it->second.after.begin(), it->second.after.end(), p_earlier) != it->second.after.end()) return;
    it->second.after.push_back(p_earlier);
    _changed(p_later);
}

const Blow *Journal::find(uint32_t p_id) const {
    const auto it = blows.find(p_id);
    return it == blows.end() ? nullptr : &it->second;
}

std::vector<uint32_t> Journal::with_followers(std::vector<uint32_t> p_ids, double p_after) const {
    std::sort(p_ids.begin(), p_ids.end());
    // Whoever leans on a blow came after it or was still at work after it: two rounds settle nearly all.
    for (bool more = !p_ids.empty(); more;) {
        more = false;
        for (const auto &e : blows) {
            const Blow &b = e.second;
            if (b.last <= p_after || b.after.empty() || std::binary_search(p_ids.begin(), p_ids.end(), b.id)) continue;
            if (std::none_of(b.after.begin(), b.after.end(), [&](uint32_t a) { return std::binary_search(p_ids.begin(), p_ids.end(), a); })) continue;
            p_ids.insert(std::upper_bound(p_ids.begin(), p_ids.end(), b.id), b.id);
            more = true;
        }
    }
    return p_ids;
}

void Journal::forget(uint32_t p_id) {
    if (blows.erase(p_id)) gone.push_back(p_id);
}

void Journal::back_to(uint32_t p_id, double p_time) {
    const auto it = blows.find(p_id);
    if (it == blows.end()) return;
    it->second.last = std::min(it->second.last, p_time);
    _changed(p_id);
}

void Journal::meet(uint32_t p_id, double p_time, const Vector2i &p_lo, const Vector2i &p_hi) {
    if (p_id == 0) return;
    next = std::max(next, p_id + 1);
    Blow &b = blows[p_id];
    if (b.id == 0) { b.id = p_id; b.start = b.last = p_time; }
    b.start = std::min(b.start, p_time);
    b.last = std::max(b.last, p_time);
    b.lo = b.lo.min(p_lo);
    b.hi = b.hi.max(p_hi);
    _changed(p_id);
}

static constexpr size_t RECORD = 4 + 8 + 8 + 4 * 4 + 4; // and the followed ones
static constexpr uint32_t GONE_MARK = 0xffffffffu;

template <typename T>
static void put(std::vector<uint8_t> &r_out, T p_v) {
    const size_t n = r_out.size();
    r_out.resize(n + sizeof(T));
    std::memcpy(r_out.data() + n, &p_v, sizeof(T));
}

void Journal::_write(std::vector<uint8_t> &r_out, const Blow &b, bool p_gone) {
    put<uint32_t>(r_out, b.id);
    put<double>(r_out, b.start);
    put<double>(r_out, b.last);
    for (const int32_t v : { b.lo.x, b.lo.y, b.hi.x, b.hi.y }) put<int32_t>(r_out, v);
    put<uint32_t>(r_out, p_gone ? GONE_MARK : (uint32_t)b.after.size());
    if (!p_gone) for (const uint32_t a : b.after) put<uint32_t>(r_out, a);
}

std::vector<uint8_t> Journal::take_changes() {
    std::vector<uint8_t> out;
    std::sort(changed.begin(), changed.end());
    changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
    for (const uint32_t id : changed) if (const Blow *b = find(id); b && b->lo.x <= b->hi.x) _write(out, *b, false);
    for (const uint32_t id : gone) { Blow b; b.id = id; _write(out, b, true); }
    changed.clear();
    gone.clear();
    return out;
}

std::vector<uint8_t> Journal::everything() {
    std::vector<uint8_t> out;
    for (const auto &e : blows) if (e.second.lo.x <= e.second.hi.x) _write(out, e.second, false);
    changed.clear();
    gone.clear();
    return out;
}

bool Journal::read(const uint8_t *p_data, size_t p_size) {
    size_t records = 0, at = 0;
    const auto get = [&](auto &r_v) { std::memcpy(&r_v, p_data + at, sizeof(r_v)); at += sizeof(r_v); };
    while (p_data && at + RECORD <= p_size) {
        Blow b;
        uint32_t followed = 0;
        get(b.id); get(b.start); get(b.last);
        get(b.lo.x); get(b.lo.y); get(b.hi.x); get(b.hi.y);
        get(followed);
        if (b.id == 0 || !std::isfinite(b.start) || !std::isfinite(b.last)) break;
        next = std::max(next, b.id + 1);
        records++;
        if (followed == GONE_MARK) { blows.erase(b.id); continue; }
        if (followed > (p_size - at) / 4) break;
        b.after.resize(followed);
        for (uint32_t &a : b.after) get(a);
        blows[b.id] = b;
    }
    return records > 64 && records > 2 * blows.size();
}

// ===== PACE =====

Pace::Pace(double p_from, double p_to, std::vector<std::pair<double, double>> p_busy) : from(p_from), to(std::min(p_to, p_from)) {
    for (auto &b : p_busy) { b.first = std::clamp(b.first, to, from); b.second = std::clamp(b.second, to, from); }
    std::sort(p_busy.begin(), p_busy.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    for (const auto &b : p_busy) {
        if (b.second <= b.first) continue;
        if (!busy.empty() && b.second >= busy.back().second) busy.back().second = std::min(busy.back().second, b.first);
        else busy.push_back({ b.second, b.first });
    }
    for (const auto &b : busy) total += b.first - b.second;
    seconds = total / QUICKER;
    if (seconds > LONG) seconds = LONG * (1.0 + 0.5 * std::log(seconds / LONG));
    if (total > 0.0) seconds = std::max(seconds, 0.5);
}

double Pace::at(double p_seconds) const {
    if (seconds <= 0.0 || p_seconds >= seconds) return to;
    const double s = std::max(p_seconds, 0.0) / seconds;
    double left = total * s * s * (3.0 - 2.0 * s); // gathers speed and comes to rest
    if (left <= 0.0) return from;
    for (const auto &b : busy) {
        if (left <= b.first - b.second) return b.first - left;
        left -= b.first - b.second;
    }
    return to;
}

} // namespace vivid_history
