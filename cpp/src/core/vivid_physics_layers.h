#ifndef VIVID_PHYSICS_LAYERS_H
#define VIVID_PHYSICS_LAYERS_H

// ===== COLLISION LAYERS (LAYERS, 2026-12-21) =====
// The ONE place collision bits are defined; code never writes raw numbers. Values are BIT
// MASKS: layer N in the editor is bit (N - 1). Names also appear in project.godot
// [layer_names] so the inspector shows them.
//
// Numbering is the VISION.md §3.6 contract (aligned 2026-12-22). Layer 3 holds what
// a blow is looked for in when the body has a shape of its own; bodies without one are hit as they are.

#include <cstdint>

namespace godot {
namespace vivid_layers {

constexpr uint32_t NONE = 0;
constexpr uint32_t PLAYER = 1u << 0;  // layer 1
constexpr uint32_t TERRAIN = 1u << 1; // layer 2: heightmap + voxel colliders
constexpr uint32_t HITBOX = 1u << 2;  // layer 3: areas in the shape of a body, for blows (LIMB-PATH)
constexpr uint32_t ENEMY = 1u << 3;   // layer 4: enemy bodies; melee hitbox and beam look for it
constexpr uint32_t BARRIER = 1u << 4; // layer 5: conjured walls; solid for bodies, optical for beams
constexpr uint32_t DEBRIS = 1u << 5;  // layer 6: pieces that broke off the terrain
constexpr uint32_t FAR_GROUND = 1u << 6; // layer 7: the land under debris where chunks have no collider

} // namespace vivid_layers
} // namespace godot

#endif // VIVID_PHYSICS_LAYERS_H
