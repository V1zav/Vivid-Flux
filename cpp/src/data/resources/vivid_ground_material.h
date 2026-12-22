#ifndef VIVID_GROUND_MATERIAL_H
#define VIVID_GROUND_MATERIAL_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/string.hpp>

namespace godot {

// What a piece of the world is made of, as DATA (GROUND-MATERIAL, 2026-12-22). One resource per
// kind in res://resources/ground/, listed on VividTerrainManager.ground_materials in the order
// of Kind. Which kind lies at a point: VividBiomeData::ground_kind_at.
class VividGroundMaterial : public Resource {
    GDCLASS(VividGroundMaterial, Resource)

public:
    enum Kind { SOIL, ROCK, BASALT, ICE, CRYSTAL, DUST, KIND_COUNT };

private:
    String material_name;
    float density = 2600.0f;       // kg per m3: mass of a piece that breaks off
    float repose_angle = 90.0f;    // degrees; the steepest slope it holds. 90 = solid. Below
                                   // LOOSE_BELOW a crater slumps and a broken piece crumbles.
    float friction = 0.7f;
    float bounce = 0.05f;
    // Share of gravity a broken piece feels: 0 floats, < 0 rises. Above 1 because a hill that
    // falls at 9.8 m/s2 looks slow: the eye judges by its size.
    float gravity_scale = 1.5f;
    float softness = 0.0f;         // how deep a falling boulder presses into it; 0 = not at all
    bool merges = false;           // a piece that came to rest becomes part of the land again
    float shard_size = 0.0f;       // metres; a blow breaks a piece into shards this big. 0 = it does
                                   // not break, only loses what the blow took. Blades never shatter.
    float strength = 1.0f;         // MPa it bears in bending (vivid_statics). Rock with its cracks: about 1,
                                   // a plate 3 m thick then hangs out 6 m. Moist soil: 0.03. 0 = any load.

protected:
    static void _bind_methods();

public:
    static constexpr float LOOSE_BELOW = 60.0f;

    void set_material_name(const String &p_v) { material_name = p_v; }
    String get_material_name() const { return material_name; }
    void set_density(float p_v) { density = p_v < 1.0f ? 1.0f : p_v; }
    float get_density() const { return density; }
    void set_repose_angle(float p_v) { repose_angle = p_v < 5.0f ? 5.0f : (p_v > 90.0f ? 90.0f : p_v); }
    float get_repose_angle() const { return repose_angle; }
    void set_friction(float p_v) { friction = p_v < 0.0f ? 0.0f : p_v; }
    float get_friction() const { return friction; }
    void set_bounce(float p_v) { bounce = p_v < 0.0f ? 0.0f : (p_v > 1.0f ? 1.0f : p_v); }
    float get_bounce() const { return bounce; }
    void set_gravity_scale(float p_v) { gravity_scale = p_v; }
    float get_gravity_scale() const { return gravity_scale; }
    void set_softness(float p_v) { softness = p_v < 0.0f ? 0.0f : (p_v > 1.0f ? 1.0f : p_v); }
    float get_softness() const { return softness; }
    void set_merges(bool p_v) { merges = p_v; }
    bool get_merges() const { return merges; }
    void set_shard_size(float p_v) { shard_size = p_v < 0.0f ? 0.0f : p_v; }
    float get_shard_size() const { return shard_size; }
    void set_strength(float p_v) { strength = p_v < 0.0f ? 0.0f : p_v; }
    float get_strength() const { return strength; }
};

} // namespace godot

#endif // VIVID_GROUND_MATERIAL_H
