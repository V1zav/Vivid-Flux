#include "vivid_blocks.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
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
constexpr int JUDGED = 4;                    // steps from one look at the bending to the next
constexpr float NEAR_ENOUGH = 0.06f;         // metres of air the ground closes by giving way, for the bending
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

struct Force { Vector3 r, f, n; float push = 0.0f, area = 0.0f; }; // on a block; f: friction

// How a body leans on many points nobody can tell from the forces alone, and the solver's answer is as
// good as any other for the motion, not for the bending. A sheet lies down on its ground: every part is
// borne by what is right under it, what hangs over by the nearest edge. Only the turning this leaves over
// is spread over all of the support, evenly from side to side. The total stays the solver's.
void lean(std::vector<Force> &p_all, const std::vector<Lump> &p_lumps, const Vector3 &p_pull, float p_mass) {
    const Vector3 down = p_pull.normalized();
    std::vector<Force *> under;
    double want[6] = {};
    float all = 0.0f;
    for (Force &f : p_all) {
        if (f.n.dot(down) > -0.1f) continue;
        under.push_back(&f);
        const Vector3 t = f.r.cross(f.n);
        for (int k = 0; k < 3; k++) { want[k] += (double)f.n[k] * f.push; want[k + 3] += (double)t[k] * f.push; }
        all += f.push;
    }
    if (under.empty() || all <= 0.0f) return;
    for (Force *f : under) f->push = 0.0f;
    const auto carry = [&](const Vector3 &p_at, float p_weight) {
        float best = 1e18f;
        Force *to = under[0];
        for (Force *f : under) {
            const Vector3 d = f->r - p_at;
            const float far = (d - down * d.dot(down)).length_squared();
            if (far < best) { best = far; to = f; }
        }
        to->push += p_weight / -to->n.dot(down);
    };
    for (const Lump &l : p_lumps) carry(l.at, l.share * p_mass * p_pull.length());
    for (const Force &f : p_all) if (f.n.dot(down) > 0.1f) carry(f.r, f.push * f.n.dot(down)); // what lies on it
    for (const Force *f : under) {
        const Vector3 t = f->r.cross(f->n);
        for (int k = 0; k < 3; k++) { want[k] -= (double)f->n[k] * f->push; want[k + 3] -= (double)t[k] * f->push; }
    }
    double x[6] = {};
    const auto along = [&](const Force &f) {
        const Vector3 t = f.r.cross(f.n);
        return f.n.x * x[0] + f.n.y * x[1] + f.n.z * x[2] + t.x * x[3] + t.y * x[4] + t.z * x[5];
    };
    for (int round = 0; round < 6; round++) { // a point never pulls: those that would are let go
        double a[6][7] = {}, trace = 0.0;
        for (int i = 0; i < 6; i++) a[i][6] = want[i];
        for (const Force *f : under) {
            const Vector3 t = f->r.cross(f->n);
            const double j[6] = { f->n.x, f->n.y, f->n.z, t.x, t.y, t.z };
            if (round > 0 && f->push + f->area * along(*f) <= 0.0) { for (int i = 0; i < 6; i++) a[i][6] += j[i] * f->push; continue; }
            for (int i = 0; i < 6; i++) for (int k = 0; k < 6; k++) a[i][k] += f->area * j[i] * j[k];
        }
        for (int i = 0; i < 6; i++) trace += a[i][i];
        if (trace <= 0.0) break;
        for (int i = 0; i < 6; i++) a[i][i] += 1e-7 * trace;
        for (int i = 0; i < 6; i++) // Gauss, the matrix is positive
            for (int k = i + 1; k < 6; k++) {
                const double m = a[k][i] / a[i][i];
                for (int l = i; l < 7; l++) a[k][l] -= m * a[i][l];
            }
        for (int i = 5; i >= 0; i--) {
            x[i] = a[i][6];
            for (int k = i + 1; k < 6; k++) x[i] -= a[i][k] * x[k];
            x[i] /= a[i][i];
        }
    }
    for (Force *f : under) f->push = std::max(0.0f, f->push + f->area * (float)along(*f));
}

// Longest and shortest axis of a cloud, from its second moments (Jacobi).
void axes_of(double (&m)[3][3], Vector3 (&r_axis)[3]) {
    double v[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    for (int sweep = 0; sweep < 12; sweep++)
        for (int p = 0; p < 2; p++)
            for (int q = p + 1; q < 3; q++) {
                if (std::abs(m[p][q]) < 1e-9) continue;
                const double a = 0.5 * std::atan2(2.0 * m[p][q], m[q][q] - m[p][p]), c = std::cos(a), s = std::sin(a);
                for (int k = 0; k < 3; k++) { const double x = m[k][p], y = m[k][q]; m[k][p] = c * x - s * y; m[k][q] = s * x + c * y; }
                for (int k = 0; k < 3; k++) { const double x = m[p][k], y = m[q][k]; m[p][k] = c * x - s * y; m[q][k] = s * x + c * y; }
                for (int k = 0; k < 3; k++) { const double x = v[k][p], y = v[k][q]; v[k][p] = c * x - s * y; v[k][q] = s * x + c * y; }
            }
    int order[3] = { 0, 1, 2 };
    std::sort(order, order + 3, [&](int a, int b) { return m[a][a] > m[b][b]; });
    for (int k = 0; k < 3; k++) r_axis[k] = Vector3((float)v[0][order[k]], (float)v[1][order[k]], (float)v[2][order[k]]).normalized();
}

} // namespace

void cut_up(const std::vector<Vector3> &p_cubes, Shape &r_shape) {
    r_shape.lumps.clear();
    r_shape.sections.clear();
    if (p_cubes.empty()) return;
    double m[3][3] = {};
    float radius = 0.0f;
    for (const Vector3 &p : p_cubes) {
        for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) m[i][k] += (double)p[i] * p[k];
        radius = std::max(radius, p.length());
    }
    Vector3 axis[3];
    axes_of(m, axis);
    const float cell = std::max(1.5f, radius / 7.0f), one = 1.0f / (float)p_cubes.size();
    std::map<std::array<int, 3>, Lump> lumps;
    for (const Vector3 &p : p_cubes) {
        Lump &l = lumps[{ (int)std::floor(p.x / cell), (int)std::floor(p.y / cell), (int)std::floor(p.z / cell) }];
        l.at += p * one;
        l.share += one;
    }
    for (const auto &l : lumps) r_shape.lumps.push_back({ l.second.at / l.second.share, l.second.share });
    // Across the sheet, in four directions, seven places each.
    for (int turn = 0; turn < 4; turn++) {
        const float a = 0.7853982f * (float)turn;
        const Vector3 n = (axis[0] * std::cos(a) + axis[1] * std::sin(a)).normalized();
        float lo = 1e9f, hi = -1e9f;
        for (const Vector3 &p : p_cubes) { const float d = n.dot(p); lo = std::min(lo, d); hi = std::max(hi, d); }
        constexpr int PLACES = 7;
        struct Sum { double n = 0, u = 0, v = 0, uu = 0, vv = 0; float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f; Vector3 p; } sum[PLACES];
        const float apart = (hi - lo) / (float)(PLACES + 1);
        const Vector3 u = axis[2], v = n.cross(u);
        for (const Vector3 &p : p_cubes) {
            const float d = (n.dot(p) - lo) / apart - 1.0f;
            const int k = (int)std::lround(d);
            if (k < 0 || k >= PLACES || std::abs(d - (float)k) * apart > 0.5f) continue;
            Sum &s = sum[k];
            const float pu = p.dot(u), pv = p.dot(v);
            s.n += 1; s.u += pu; s.v += pv; s.uu += (double)pu * pu; s.vv += (double)pv * pv; s.p += p;
            s.u0 = std::min(s.u0, pu); s.u1 = std::max(s.u1, pu); s.v0 = std::min(s.v0, pv); s.v1 = std::max(s.v1, pv);
        }
        for (int k = 0; k < PLACES; k++) {
            const Sum &s = sum[k];
            if (s.n < 2) continue;
            Section c;
            c.n = n;
            c.at = lo + apart * (float)(k + 1);
            c.middle = s.p / (float)s.n;
            c.area = (float)s.n;
            c.axis[0] = u;
            c.axis[1] = v;
            const double mu = s.u / s.n, mv = s.v / s.n;
            c.bears[0] = (float)((s.uu - s.n * mu * mu + s.n / 12.0) / (std::max(s.u1 - mu, mu - s.u0) + 0.5));
            c.bears[1] = (float)((s.vv - s.n * mv * mv + s.n / 12.0) / (std::max(s.v1 - mv, mv - s.v0) + 0.5));
            c.thick = 6.0f * c.bears[0] / c.area;
            // It bends like a beam only if what is cut off is longer than it is deep: a corner does not.
            const float length = std::min(c.at - lo, hi - c.at);
            if (length < s.u1 - s.u0 + 1.0f) c.bears[0] = 1e9f;
            if (length < s.v1 - s.v0 + 1.0f) c.bears[1] = 1e9f;
            if (c.bears[0] < 1e9f || c.bears[1] < 1e9f) r_shape.sections.push_back(c);
        }
    }
}

void step(std::vector<Block *> &p_blocks, const Field &p_land, const std::function<Ground(const Vector3 &)> &p_kind, float p_dt, const Spread &p_spread) {
    const auto spread = [&](int p_count, const std::function<void(int)> &p_do) {
        if (p_spread && p_count > 1) p_spread(p_count, p_do);
        else for (int i = 0; i < p_count; i++) p_do(i);
    };
    std::vector<State> state(p_blocks.size());
    std::vector<std::pair<Vector3, Vector3>> was(p_blocks.size()); // speed and spin before the step
    for (size_t i = 0; i < p_blocks.size(); i++) {
        Block &b = *p_blocks[i];
        b.land.resize(b.shape->points.size());
        b.other.resize(b.shape->points.size());
        if (b.fixed) { b.v = b.w = Vector3(); continue; }
        was[i] = { b.v, b.w };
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
    // BEND
    std::vector<std::vector<Force>> forces(p_blocks.size());
    for (const Heap &h : heaps)
        for (const Contact &c : h.all) {
            if (c.push <= 0.0f && c.over > NEAR_ENOUGH) continue;
            const Vector3 f = (c.t[0] * c.drag[0] + c.t[1] * c.drag[1]) / p_dt;
            const float area = std::max(0.05f, c.kept->cover) * c.a->shape->points[(size_t)(c.kept - (c.b ? c.a->other.data() : c.a->land.data()))].area;
            if (!c.a->fixed && c.a->strength > 0.0f && (c.a->steps + 1) % JUDGED == 0) forces[(size_t)c.ia].push_back({ c.a->at.basis.xform_inv(c.ra), c.a->at.basis.xform_inv(f), c.a->at.basis.xform_inv(c.n), c.push / p_dt, area });
            if (c.b && !c.b->fixed && c.b->strength > 0.0f && (c.b->steps + 1) % JUDGED == 0) forces[(size_t)c.ib].push_back({ c.b->at.basis.xform_inv(c.rb), c.b->at.basis.xform_inv(-f), c.b->at.basis.xform_inv(-c.n), c.push / p_dt, area });
        }
    spread((int)p_blocks.size(), [&](int p_index) {
        Block &b = *p_blocks[(size_t)p_index];
        const std::vector<Section> &sections = b.shape->sections;
        b.snapped = -1;
        if (b.fixed || b.strength <= 0.0f || sections.empty() || ++b.steps % JUDGED != 0) return;
        b.bend.resize(sections.size());
        const Basis &r = b.at.basis;
        // Weight and inertia: what every kilogram pulls with, in the frame of the block.
        const Vector3 pull = r.xform_inv(b.pull - (b.v - was[(size_t)p_index].first) / p_dt), spin = r.xform_inv((b.w - was[(size_t)p_index].second) / p_dt);
        lean(forces[(size_t)p_index], b.shape->lumps, pull, b.mass);
        float worst = 1.0f;
        for (size_t k = 0; k < sections.size(); k++) {
            const Section &s = sections[k];
            // Both sides must give the same with opposite signs. The forces never balance quite, and on the
            // long side that error has a long arm: the smaller answer is the true one.
            Vector3 side[2];
            for (const Force &f : forces[(size_t)p_index]) side[s.n.dot(f.r) > s.at] += (f.r - s.middle).cross(f.f + f.n * f.push);
            for (const Lump &l : b.shape->lumps) side[s.n.dot(l.at) > s.at] += (l.at - s.middle).cross((pull - spin.cross(l.at)) * (l.share * b.mass));
            const Vector3 bend = side[1].length_squared() < side[0].length_squared() ? side[1] : -side[0];
            b.bend[k] += (bend - b.bend[k]) * 0.5f;
            const float load = (std::abs(b.bend[k].dot(s.axis[1])) / s.bears[0] + std::abs(b.bend[k].dot(s.axis[0])) / s.bears[1]) / b.strength;
            if (load > worst) { worst = load; b.snapped = (int)k; }
        }
    });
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
