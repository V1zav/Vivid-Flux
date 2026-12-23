#include "vivid_blocks.h"

#include <algorithm>
#include <cmath>
#include <numeric>

using godot::Basis;
using godot::Vector3;

namespace vivid_blocks {
namespace {

constexpr float SEARCH = 1.5f, DEEP = 4.0f; // metres along the normal in which the other surface is looked for
constexpr float SLOP = 0.05f, EASE = 0.4f, LOOSE = 0.1f; // an overlap that should not be there goes at EASE m/s at most
constexpr float RESIDUAL = 0.85f;            // friction once it slides
constexpr float MOVED = 0.25f; constexpr int OLD = 20; // metres and steps after which a touch is looked up again
constexpr int ROUNDS = 14, EASE_ROUNDS = 5;
constexpr float BESIDE = 1.0f;               // metres past the reach of both, for a point that sticks out of `radius`
constexpr float SQUEEZE = 1.57f;             // ground held in all round bears (2 + pi) / 2 times what a free edge does (Prandtl)

struct State { Basis unturn; float unmass = 0.0f; Vector3 v, w, ev, ew; };
struct Contact {
    Block *a = nullptr, *b = nullptr; // b: null = the land
    int ia = -1, ib = -1;
    Touch *kept = nullptr;
    Vector3 ra, rb, n, t[2];          // n points at `a`
    float gap = 0.0f, over = 0.0f, most = 0.0f, friction = 0.0f;
    State *sa = nullptr, *sb = nullptr;
    Vector3 an[3], bn[3];             // what a unit impulse along n, t0, t1 does to the turning of each
    float mn = 0.0f, mt[2] = {}, push = 0.0f, drag[2] = {}, ease = 0.0f;
};

// Along the normal of the block's surface: metres to the other surface, negative if past it.
bool find(const Field &f, const Vector3 &p, const Vector3 &n, float &r_gap) {
    float was = f(p);
    if (was < -SEARCH - 0.1f) return false;
    const bool in = was >= 0.0f;
    const float end = in ? DEEP : SEARCH;
    for (float s = 0.5f; s <= end; s += 0.5f) {
        const float now = f(p + n * (in ? -s : s));
        if ((now >= 0.0f) != in) {
            r_gap = (in ? -1.0f : 1.0f) * (s - 0.5f + 0.5f * std::abs(was) / std::max(1e-4f, std::abs(was) + std::abs(now)));
            return true;
        }
        was = now;
    }
    return false;
}

// Out of the other body. A face says it better than an edge, whichever of the two has it.
// Zero if the surfaces do not face each other: the side of a block does not lean on the slope it stands on.
Vector3 normal_at(const Field &f, const Vector3 &q, const Vector3 &p_own, float p_flat) {
    const float h = f(q);
    Vector3 slope;
    float bent = 0.0f;
    for (int k = 0; k < 3; k++) {
        Vector3 e;
        e[k] = 1.0f;
        const float up = f(q + e), down = f(q - e);
        slope[k] = down - up;
        bent += std::abs(up + down - 2.0f * h);
    }
    const Vector3 theirs = slope.length_squared() > 1e-6f ? slope.normalized() : -p_own;
    if (theirs.dot(p_own) > -0.1f) return Vector3();
    if (bent < 0.6f) return theirs;
    return p_flat > 0.95f ? -p_own : (theirs - p_own).normalized();
}

Vector3 speed_at(const Vector3 &v, const Vector3 &w, const Vector3 &r) { return v + w.cross(r); }

} // namespace

void step(std::vector<Block *> &p_blocks, const Field &p_land, const std::function<Ground(const Vector3 &)> &p_kind, float p_dt, const Spread &p_spread) {
    const auto spread = [&](int p_count, const std::function<void(int)> &p_do) {
        if (p_spread && p_count > 1) p_spread(p_count, p_do);
        else for (int i = 0; i < p_count; i++) p_do(i);
    };
    std::vector<State> state(p_blocks.size());
    for (size_t i = 0; i < p_blocks.size(); i++) {
        Block &b = *p_blocks[i];
        b.land.resize(b.shape->points.size());
        b.other.resize(b.shape->points.size());
        if (b.fixed) { b.v = b.w = Vector3(); continue; }
        state[i].unmass = 1.0f / b.mass;
        const Basis r = b.at.basis;
        state[i].unturn = r * b.shape->unturn * r.transposed();
        for (int k = 0; k < 3; k++) state[i].unturn.rows[k] /= b.mass;
        b.v = (b.v + b.pull * p_dt) * std::max(0.0f, 1.0f - b.damp * p_dt);
        b.w *= std::max(0.0f, 1.0f - (b.damp + 0.02f) * p_dt);
    }

    // Whom a block can meet at all: a point asks only them.
    std::vector<std::vector<int>> beside(p_blocks.size());
    for (size_t i = 0; i < p_blocks.size(); i++)
        for (size_t k = i + 1; k < p_blocks.size(); k++) {
            const Block &a = *p_blocks[i], &b = *p_blocks[k];
            const float reach = a.radius + b.radius + SEARCH + BESIDE;
            if ((a.fixed && b.fixed) || a.at.origin.distance_squared_to(b.at.origin) > reach * reach) continue;
            beside[i].push_back((int)k);
            beside[k].push_back((int)i);
        }

    std::vector<std::vector<Contact>> found(p_blocks.size());
    spread((int)p_blocks.size(), [&](int p_index) {
        Block *a = p_blocks[(size_t)p_index];
        const std::vector<int> &others = beside[(size_t)p_index];
        std::vector<Contact> &all = found[(size_t)p_index];
        if (others.empty()) {
            if (a->beside) std::fill(a->other.begin(), a->other.end(), Touch());
            a->beside = false;
            if (a->fixed) return;
        } else a->beside = true;
        const float near = 0.1f + 2.0f * p_dt * (a->v.length() + a->w.length() * a->radius);
        for (size_t i = 0; i < a->shape->points.size(); i++) {
            const Point &pt = a->shape->points[i];
            const Vector3 r = a->at.basis.xform(pt.at), p = a->at.origin + r;
            const auto look = [&](Touch &t, const Field &f, const Vector3 &p_spot, const Vector3 &own, uint64_t with, const auto &made_of) {
                t.age = (int)(i % 8);
                t.spot = p_spot;
                float gap = 0.0f;
                t.on = find(f, p_spot, own, gap);
                const Vector3 facing = t.on ? normal_at(f, p_spot + own * gap, own, pt.flat) : Vector3();
                t.on = t.on && facing != Vector3();
                if (!t.on) { t.with = 0; t.push = t.sunk = 0.0f; t.drag = Vector3(); return; }
                t.n = facing;
                t.gap = gap * std::max(0.2f, -facing.dot(own));
                if (t.with != with) { t.with = with; t.allow = std::min(0.0f, t.gap); t.push = t.sunk = 0.0f; t.drag = Vector3(); }
                const Vector3 u = (std::abs(own.x) < 0.8f ? Vector3(1, 0, 0) : Vector3(0, 0, 1)).cross(own).normalized(), v = own.cross(u);
                const float wide = 0.4f * a->shape->grain;
                int on = 1;
                for (int k = 0; k < 8; k++) {
                    const float turn = (float)k * 0.7853982f;
                    on += f(p_spot + own * (gap + 0.8f) + (u * std::cos(turn) + v * std::sin(turn)) * wide) >= 0.0f;
                }
                t.cover = (float)on / 9.0f;
                t.made_of = made_of();
            };
            const auto meet = [&](Touch &t, int p_with, const Vector3 &p_spot) {
                Block *b = p_with < 0 ? nullptr : p_blocks[(size_t)p_with];
                if (!t.on) return;
                const float gap = t.gap + t.n.dot(p_spot - t.spot);
                t.allow = std::min(0.0f, std::max(t.allow, gap - LOOSE)); // it came up, or the ground gave way
                if (gap - t.allow > near + (b ? 2.0f * p_dt * (b->v.length() + b->w.length() * b->radius) : 0.0f)) { t.push = 0.0f; t.drag = Vector3(); return; }
                Contact c;
                c.a = a; c.b = b; c.kept = &t;
                c.ia = p_index; c.ib = p_with;
                c.n = b ? b->at.basis.xform(t.n) : t.n;
                c.ra = r;
                c.rb = b ? p - b->at.origin : Vector3();
                c.gap = gap;
                c.over = gap - t.allow;
                const float bears = std::min(a->ground.bears, t.made_of.bears);
                c.most = bears * pt.area * t.cover * (1.0f + SQUEEZE * t.cover) * (1.0f + t.sunk * std::max(0.0f, 2.0f * t.cover - 1.2f)) * p_dt; // held in, it packs
                c.friction = std::min(a->ground.friction, t.made_of.friction);
                c.push = std::min(t.push, c.most);
                all.push_back(c);
            };
            const auto old = [&](const Touch &t, const Vector3 &p_spot) { return t.age > OLD || t.spot.distance_squared_to(p_spot) > MOVED * MOVED; };
            if (!a->fixed) {
                Touch &t = a->land[i];
                t.age++;
                if (old(t, p)) look(t, p_land, p, a->at.basis.xform(pt.normal), LAND, [&] { return p_kind(p); });
                meet(t, -1, p);
            }
            if (others.empty()) continue;
            Touch &t = a->other[i];
            t.age++;
            Block *b = nullptr;
            int with = -1;
            if (t.on) for (const int k : others) if (p_blocks[(size_t)k]->id == t.with) { b = p_blocks[(size_t)k]; with = k; break; }
            if (!b || old(t, b->at.basis.xform_inv(p - b->at.origin))) {
                if (!b && !t.on && !old(t, p)) continue; // nobody was near, and it has hardly moved
                b = nullptr;
                float best = -SEARCH;
                for (const int k : others) {
                    Block *o = p_blocks[(size_t)k];
                    const float reach = o->radius + SEARCH;
                    if (o->at.origin.distance_squared_to(p) > reach * reach) continue;
                    const float f = o->inside(o->at.basis.xform_inv(p - o->at.origin));
                    if (f > best) { best = f; b = o; with = k; }
                }
                if (!b) {
                    t = Touch();
                    t.age = OLD - 6 + (int)(i % 6); // a block may come to it, too
                    t.spot = p;
                    continue;
                }
                look(t, b->inside, b->at.basis.xform_inv(p - b->at.origin), b->at.basis.xform_inv(a->at.basis.xform(pt.normal)), b->id, [b] { return b->ground; });
                if (!t.on) { t.spot = p; t.age = OLD - 6 + (int)(i % 6); }
            }
            meet(t, with, b->at.basis.xform_inv(p - b->at.origin));
        }
    });

    // Heaps: blocks that touch, one through the other. What does not move ties nobody together.
    std::vector<int> heap(p_blocks.size());
    std::iota(heap.begin(), heap.end(), 0);
    const auto root = [&](int i) { while (heap[(size_t)i] != i) i = heap[(size_t)i] = heap[(size_t)heap[(size_t)i]]; return i; };
    for (const std::vector<Contact> &of : found)
        for (const Contact &c : of) if (c.b && !c.a->fixed && !c.b->fixed) heap[(size_t)root(c.ia)] = root(c.ib);
    struct Heap { std::vector<Contact> all; State still; }; // still: the land, and blocks at rest
    std::vector<Heap> heaps;
    std::vector<int> heap_of(p_blocks.size(), -1);
    for (std::vector<Contact> &of : found)
        for (Contact &c : of) {
            int &h = heap_of[(size_t)root(c.a->fixed ? c.ib : c.ia)];
            if (h < 0) { h = (int)heaps.size(); heaps.emplace_back(); }
            heaps[(size_t)h].all.push_back(c);
        }
    for (size_t i = 0; i < p_blocks.size(); i++) { state[i].v = p_blocks[i]->v; state[i].w = p_blocks[i]->w; }
    const auto turning = [](Contact &c, int k, const Vector3 &d) { // returns the mass the contact feels along d
        c.an[k] = c.sa->unturn.xform(c.ra.cross(d));
        c.bn[k] = c.b ? c.sb->unturn.xform(c.rb.cross(d)) : Vector3();
        const float light = c.sa->unmass + c.sb->unmass + c.ra.cross(d).dot(c.an[k]) + c.rb.cross(d).dot(c.bn[k]);
        return light > 0.0f ? 1.0f / light : 0.0f;
    };
    const auto apply = [](Contact &c, int k, const Vector3 &d, float j) {
        c.sa->v += d * (j * c.sa->unmass);
        c.sa->w += c.an[k] * j;
        c.sb->v -= d * (j * c.sb->unmass);
        c.sb->w -= c.bn[k] * j;
    };
    const auto meets = [](const Contact &c) { return speed_at(c.sa->v, c.sa->w, c.ra) - speed_at(c.sb->v, c.sb->w, c.rb); };
    spread((int)heaps.size(), [&](int p_heap) {
    std::vector<Contact> &all = heaps[(size_t)p_heap].all;
    State &still = heaps[(size_t)p_heap].still;
    for (Contact &c : all) {
        c.sa = c.a->fixed ? &still : &state[(size_t)c.ia];
        c.sb = c.b && !c.b->fixed ? &state[(size_t)c.ib] : &still;
        c.t[0] = (std::abs(c.n.x) < 0.8f ? Vector3(1, 0, 0) : Vector3(0, 0, 1)).cross(c.n).normalized();
        c.t[1] = c.n.cross(c.t[0]);
        c.mn = turning(c, 0, c.n);
        for (int k = 0; k < 2; k++) { c.mt[k] = turning(c, k + 1, c.t[k]); c.drag[k] = c.kept->drag.dot(c.t[k]); }
        if (c.kept->slides) c.friction *= RESIDUAL;
    }
    for (Contact &c : all) {
        apply(c, 0, c.n, c.push);
        for (int k = 0; k < 2; k++) apply(c, k + 1, c.t[k], c.drag[k]);
    }
    for (int round = 0; round < ROUNDS; round++) {
        float changed = 0.0f; // m/s, the most any contact still asked for
        for (size_t k = 0; k < all.size(); k++) {
            Contact &c = all[round % 2 ? all.size() - 1 - k : k];
            const float push = std::clamp(c.push - c.mn * (meets(c).dot(c.n) + std::max(0.0f, c.over) / p_dt), 0.0f, c.most), more = push - c.push;
            if (more != 0.0f) {
                changed = std::max(changed, std::abs(more) * (c.sa->unmass + c.sb->unmass));
                apply(c, 0, c.n, more);
                c.push = push;
            }
            if (c.push <= 0.0f && c.drag[0] == 0.0f && c.drag[1] == 0.0f) continue;
            const Vector3 v = meets(c);
            float d0 = c.drag[0] - c.mt[0] * v.dot(c.t[0]), d1 = c.drag[1] - c.mt[1] * v.dot(c.t[1]);
            const float want = std::sqrt(d0 * d0 + d1 * d1), can = c.friction * c.push;
            if (want > can) { d0 *= can / want; d1 *= can / want; }
            changed = std::max(changed, (std::abs(d0 - c.drag[0]) + std::abs(d1 - c.drag[1])) * (c.sa->unmass + c.sb->unmass));
            apply(c, 1, c.t[0], d0 - c.drag[0]);
            apply(c, 2, c.t[1], d1 - c.drag[1]);
            c.drag[0] = d0;
            c.drag[1] = d1;
        }
        if (changed < 1e-4f) break;
    }
    // What overlaps and should not is eased apart without giving anybody speed.
    for (int round = 0; round < EASE_ROUNDS; round++)
        for (Contact &c : all) {
            if (c.over > -SLOP) continue;
            const float vn = (speed_at(c.sa->ev, c.sa->ew, c.ra) - speed_at(c.sb->ev, c.sb->ew, c.rb)).dot(c.n);
            const float ease = std::max(0.0f, c.ease + c.mn * (std::min(EASE, 0.1f * (-c.over - SLOP) / p_dt) - vn)), more = ease - c.ease;
            c.ease = ease;
            c.sa->ev += c.n * (more * c.sa->unmass);
            c.sa->ew += c.an[0] * more;
            c.sb->ev -= c.n * (more * c.sb->unmass);
            c.sb->ew -= c.bn[0] * more;
        }
    });
    for (size_t i = 0; i < p_blocks.size(); i++) if (!p_blocks[i]->fixed) { p_blocks[i]->v = state[i].v; p_blocks[i]->w = state[i].w; }
    for (Block *b : p_blocks) b->sinking = 0.0f;
    for (Heap &h : heaps) for (Contact &c : h.all) {
        Touch &t = *c.kept;
        const Vector3 v = meets(c);
        t.slides = (v - c.n * v.dot(c.n)).length_squared() > 0.01f;
        t.push = c.push;
        t.drag = c.t[0] * c.drag[0] + c.t[1] * c.drag[1];
        if (c.b && c.b->fixed) c.b->shoved += c.push;
        if (c.a->fixed) c.a->shoved += c.push;
        const float into = -meets(c).dot(c.n) * p_dt - std::max(0.0f, c.over);
        if (c.push < c.most * 0.999f || into <= 0.0f) continue;
        t.sunk += into; // CRUSH: the ground under this patch is powder now
        t.allow = std::min(t.allow, c.gap - into); // the plane goes down with it
        c.a->sinking = std::max(c.a->sinking, into);
    }
    for (size_t i = 0; i < p_blocks.size(); i++) {
        Block &b = *p_blocks[i];
        if (b.fixed) continue;
        b.crushed += b.sinking;
        b.v = b.v.limit_length(80.0f);
        b.w = b.w.limit_length(3.0f);
        b.at.origin += (b.v + state[i].ev) * p_dt;
        const Vector3 turn = (b.w + state[i].ew) * p_dt;
        if (turn.length() > 1e-9f) b.at.basis = (Basis(turn.normalized(), turn.length()) * b.at.basis).orthonormalized();
    }
}

} // namespace vivid_blocks
