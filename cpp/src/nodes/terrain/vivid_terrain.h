#ifndef VIVID_TERRAIN_H
#define VIVID_TERRAIN_H

#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/material.hpp>
#include "../../data/resources/vivid_biome_data.h"

namespace godot {

// PROFESSIONAL NOTE (Phase 2.3): DEPRECATED — legacy single-mesh terrain.
// Replaced by VividTerrainManager + VividTerrainChunk. Kept only for
// backward compatibility with any saved scenes; do not use in new code.
class VividTerrain : public StaticBody3D {
    GDCLASS(VividTerrain, StaticBody3D)

private:
    int chunk_size = 64;
    float mesh_size = 64.0f;
    
    Ref<VividBiomeData> biome_data;
    Ref<Material> terrain_material; // Теперь Ref будет знать, что такое Material
    MeshInstance3D *mesh_instance = nullptr;

    void generate_terrain();

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividTerrain();
    ~VividTerrain();

    void set_biome_data(const Ref<VividBiomeData> p_data);
    Ref<VividBiomeData> get_biome_data() const { return biome_data; }

    void set_terrain_material(const Ref<Material> p_material);
    Ref<Material> get_terrain_material() const { return terrain_material; }
};

}

#endif