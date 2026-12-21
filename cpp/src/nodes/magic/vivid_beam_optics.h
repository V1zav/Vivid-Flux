#ifndef VIVID_BEAM_OPTICS_H
#define VIVID_BEAM_OPTICS_H

// ===== BEAM OPTICS (SPELL-OPTICS, 2026-12-22) =====
// SPELLCRAFT §2/§9: objects made by spells are optical media. A beam that reaches a
// VividMagicWall continues by the rule of the wall's element (VividElementData::optic_rule),
// so combos come from geometry, not from a combo table.
//
// Two layers: refract() is pure math (unit-tested); trace_beam() walks physics and only
// QUERIES: it returns segments and damage totals, the caller applies damage and emits VFX.
// Main thread only.

#include "../../data/elements/vivid_element_data.h"

#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <vector>

namespace godot {
namespace vivid_optics {

constexpr int MAX_OUT = 3;       // most beams one medium can send out (SPLIT)
constexpr int MAX_SEGMENTS = 16; // per cast: bounds mirror corridors and split chains
constexpr int MAX_PIERCE = 8;    // enemies one straight segment can pass through

// Directions leaving a medium. p_dir and p_normal are unit vectors, p_up is the medium's
// vertical axis, p_offset is where the beam entered across the medium as seen by the beam
// (-1 left edge .. 0 centre .. +1 right edge). Returns how many entries of r_out are set.
int refract(int p_rule, const Vector3 &p_dir, const Vector3 &p_normal, const Vector3 &p_up,
            float p_offset, float p_angle_rad, Vector3 r_out[MAX_OUT]);

struct Segment {
    Vector3 from, to;
    Ref<VividElementData> element;
    enum End { END_RANGE, END_MEDIUM, END_TERRAIN } end = END_RANGE; // what stopped it
};
struct Hit {
    uint64_t target; // ObjectID; damage summed over every segment that crossed the target
    float damage;
};
struct Trace {
    std::vector<Segment> segments; // [0] starts at the caster
    std::vector<Hit> hits;
};

// Direction of beam p_index out of p_count, fanned around p_up with p_spread_rad between
// neighbours; the fan is centred on p_dir.
Vector3 fan(const Vector3 &p_dir, const Vector3 &p_up, int p_index, int p_count, float p_spread_rad);

// p_range is the length of the whole optical path: a bounce does not extend it.
Trace trace_beam(PhysicsDirectSpaceState3D *p_space, const RID &p_caster, const Vector3 &p_from,
                 const Vector3 &p_dir, float p_range, float p_damage,
                 const Ref<VividElementData> &p_element);

} // namespace vivid_optics
} // namespace godot

#endif // VIVID_BEAM_OPTICS_H
