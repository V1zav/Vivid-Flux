#ifndef VIVID_PHYSICS_LAYERS_H
#define VIVID_PHYSICS_LAYERS_H

// ===== COLLISION LAYERS (LAYERS, 2026-12-21) =====
// The ONE place collision bits are defined; code never writes raw numbers. Values are BIT
// MASKS: layer N in the editor is bit (N - 1). Names also appear in project.godot
// [layer_names] so the inspector shows them.
//
// This table records CURRENT behaviour. VISION.md lists Player=1, Terrain=2, Hitboxes=3,
// Enemies=4, Barriers=5 as layer numbers; the code has always put enemies on layer 3 and
// magic walls on the terrain layer, and the player scene adds the terrain layer to the
// player (TECH_STATUS #24/#30) — aligning that is a gameplay decision, not this table's.

#include <cstdint>

namespace godot {
namespace vivid_layers {

constexpr uint32_t NONE = 0;
constexpr uint32_t PLAYER = 1u << 0;  // layer 1
constexpr uint32_t TERRAIN = 1u << 1; // layer 2: heightmap + voxel colliders, magic walls (act as ground)
constexpr uint32_t ENEMY = 1u << 2;   // layer 3: enemy bodies; melee hitbox and beam look for it

} // namespace vivid_layers
} // namespace godot

#endif // VIVID_PHYSICS_LAYERS_H
