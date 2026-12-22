#ifndef VIVID_SPELL_FILTER_H
#define VIVID_SPELL_FILTER_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/typed_array.hpp>

namespace godot {

// A spell part that changes how the beam behaves (SPELLCRAFT §2 "Filter") as DATA: a new filter is
// a new .tres in res://resources/filters/. Defaults are the plain beam.
class VividSpellFilter : public Resource {
    GDCLASS(VividSpellFilter, Resource)

private:
    String filter_name;
    int beam_count = 1;          // beams leaving the caster, fanned horizontally
    float beam_spread = 0.0f;    // degrees between neighbours
    float damage_scale = 1.0f;   // of EACH beam
    float range_scale = 1.0f;
    float overload_scale = 1.0f; // cost of the cast
    float burn_radius = 0.0f;    // metres carved where the beam ends in terrain; 0 = none

protected:
    static void _bind_methods();

public:
    // One filter that acts like all of p_parts together: beams and factors multiply, burn radii add
    // up, the widest spread wins. The order of the parts does not matter; no parts = the plain beam.
    static Ref<VividSpellFilter> combine(const TypedArray<VividSpellFilter> &p_parts);
    String describe() const; // what differs from the plain beam: "3 beams, damage x0.5"

    void set_filter_name(const String &p_name) { filter_name = p_name; }
    String get_filter_name() const { return filter_name; }
    void set_beam_count(int p_count) { beam_count = CLAMP(p_count, 1, 9); }
    int get_beam_count() const { return beam_count; }
    void set_beam_spread(float p_degrees) { beam_spread = p_degrees; }
    float get_beam_spread() const { return beam_spread; }
    void set_damage_scale(float p_scale) { damage_scale = p_scale; }
    float get_damage_scale() const { return damage_scale; }
    void set_range_scale(float p_scale) { range_scale = p_scale; }
    float get_range_scale() const { return range_scale; }
    void set_overload_scale(float p_scale) { overload_scale = p_scale; }
    float get_overload_scale() const { return overload_scale; }
    void set_burn_radius(float p_radius) { burn_radius = p_radius; }
    float get_burn_radius() const { return burn_radius; }
};

} // namespace godot

#endif // VIVID_SPELL_FILTER_H
