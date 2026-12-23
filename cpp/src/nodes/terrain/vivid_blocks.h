#ifndef VIVID_BLOCKS_H
#define VIVID_BLOCKS_H

#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <functional>
#include <vector>

// BLOCKS: how a block of thousands of tonnes lies, slides, tips over and crushes what bears it.
//
// A game engine cannot do it: its shapes are metres off the real faces, so a block born in its own
// socket overlaps the land and is lifted out of it, and it asks nothing about how strong an edge is.
// Here points of the block's own surface meet the voxels of the land and of other blocks:
//  - an overlap that is there from the start is no force (`allow`): nothing is ever lifted;
//  - it slides where the slope beats friction, tips over where the middle of its mass is past the
//    last point that bears it; both come out of the contact forces, nothing decides them;
//  - a contact bears no more than the strength of the ground times its area. A block on a thin edge
//    crushes it and comes down until enough of it lies on the ground.
//
// No nodes, no physics server: runs in unit tests against the textbook answers.
namespace vivid_blocks {

// Metres inside something solid; negative outside. Only its zero has to be exact.
using Field = std::function<float(const godot::Vector3 &)>;

struct Point { // a patch of the surface; frame of the block, from the middle of its mass
    godot::Vector3 at, normal;
    float area = 1.0f;
    float flat = 1.0f; // 1 = a face, less = an edge or a corner
};
struct Shape {
    std::vector<Point> points;
    godot::Basis unturn;    // inverse inertia of one kilogram
    float grain = 1.0f;     // metres a point stands for
};
struct Ground { float friction = 0.7f, bears = 1e7f; }; // bears: Pa a free-standing piece of it is crushed at

// One point against one partner, kept from step to step. What it touches is looked up again only when
// it has moved or a while has passed; in between it is a plane. So a block at rest costs next to
// nothing, and its forces have the time to find their balance instead of trembling.
struct Touch {
    uint64_t with = 0;      // 0 = nothing, LAND, or the id of a block
    bool on = false;        // there is a surface near
    bool slides = false;
    int age = 1 << 20;      // steps since it was looked up
    godot::Vector3 spot, n; // the point and the normal towards it then, in the frame of the partner
    float gap = 0.0f;       // to the plane, then
    float allow = 0.0f;     // overlap that is as it should be: born there, or crushed; never above 0
    float sunk = 0.0f;      // metres crushed
    float cover = 0.0f;     // how much of the patch has ground under it, 0..1
    Ground made_of;
    float push = 0.0f;      // last impulses: the next step starts from them
    godot::Vector3 drag;
};
constexpr uint64_t LAND = 1;

struct Block {
    uint64_t id = 0;
    const Shape *shape = nullptr;
    godot::Transform3D at;
    godot::Vector3 v, w, pull;
    float mass = 1.0f;
    Ground ground;
    float damp = 0.0f;
    bool fixed = false;
    Field inside;           // of its own frame
    float radius = 1.0f;
    std::vector<Touch> land, other;
    bool beside = false;    // `other` may hold something
    float crushed = 0.0f;   // metres it sank into what bears it since somebody asked
    float sinking = 0.0f;   // of it, in the last step
    float shoved = 0.0f;    // impulse a moving block gave to this fixed one
};

// Runs p_do(0 .. p_count - 1), in any order and on any threads, and returns when all are done.
using Spread = std::function<void(int p_count, const std::function<void(int)> &p_do)>;

// One step of p_dt seconds. p_land in the world; p_kind: what the land is made of at a point.
// p_spread: several threads at once; both fields and p_kind are then called from them. The answer
// does not depend on it: a block looks for its contacts alone, and heaps that do not touch each
// other are solved apart.
void step(std::vector<Block *> &p_blocks, const Field &p_land, const std::function<Ground(const godot::Vector3 &)> &p_kind, float p_dt,
          const Spread &p_spread = nullptr);

} // namespace vivid_blocks

#endif // VIVID_BLOCKS_H
