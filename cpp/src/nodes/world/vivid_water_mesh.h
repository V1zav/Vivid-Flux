#ifndef VIVID_WATER_MESH_H
#define VIVID_WATER_MESH_H

#include "../../data/resources/vivid_hydrology.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image.hpp>

namespace godot {

// The surface of all the water of one hydrology domain as one mesh, for water.gdshader. Vertices are
// relative to the domain's corner. Worker-safe: reads a finished domain, returns a mesh nobody else
// has seen. Null when the domain is dry.
//   UV      current, m/s                       UV2   -1..1 across a river, 1 on a lake
//   COLOR   light from the depth x 2, clarity  CUSTOM0  metres across, seconds along, fall 0..1, white water 0..1
//   CUSTOM1  vivid_hydrology::Move (from, begin, lasts), phase of the standing waves
// "Seconds along" is the time the water has been on its way: a pattern drawn at (seconds - clock) is
// carried exactly at the speed of the current everywhere, drawn out where it hurries, and never pulses.
Ref<ArrayMesh> build_water_mesh(const vivid_hydrology::Domain &p_domain);

// Tileable ripples: RG slope, B height, A foam (cells). Baked once, a few ms.
Ref<Image> bake_ripples(int p_size);
// Tileable hollows of the ground, 0 deepest .. 1 top: what a flood of rain fills first.
Ref<Image> bake_hollows(int p_size);

} // namespace godot

#endif // VIVID_WATER_MESH_H
