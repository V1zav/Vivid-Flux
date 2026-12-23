#ifndef VIVID_SPELLCASTER_H
#define VIVID_SPELLCASTER_H

#include "../../data/elements/vivid_element_data.h"
#include "../../data/elements/vivid_spell_filter.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/character_body3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/typed_array.hpp>

namespace godot {
class MeshInstance3D;
class PhysicsDirectSpaceState3D;
namespace vivid_optics { struct Trace; }

// The magic of one body (refraction): what it can cast, the scheme it is put together from and the
// price it pays. Not a mana bar: the resource is a single OVERLOAD meter that fills per cast and
// vents over time; hitting the cap triggers a short OVERHEAT lockout (the greedy-cast tension).
//
// A part of its owner, not a node: the owner ticks update() in its own order, before anything that
// waits for the cadence. The body is the source of the damage and emits the signals `magic_beam`
// and `overheated`; no VFX here. The workbench edits this object directly.
class VividSpellcaster {
public:
    explicit VividSpellcaster(CharacterBody3D &p_body) : body(p_body) {}

    // Spells leave from the eye; nothing can be cast before this. Lists the scene left empty get
    // the default parts from disk.
    void setup(Camera3D *p_eye);
    void update(double delta);

    // False when it cannot happen right now (overheat, cadence): the input buffer relies on it.
    bool cast_beam();
    bool cast_wall(); // where it was placed last
    bool is_ready() const { return overheat_timer <= 0.0f && cast_cd_timer <= 0.0f; }
    // Would the beam hurt anybody if cast now? By the same path as the cast, walls included.
    bool aims_at_target() const;

    // PLACING: a spell that stays in the world is shown before it is cast. Hold the key: a ghost
    // stands where the wall will, the look sets the place, turn_wall() / push_wall() adjust it. Let
    // go: end_aim(), then cast_wall(). A tap leaves the distance and the turn of the last wall.
    void aim_wall();
    void turn_wall(int p_steps);
    void push_wall(int p_steps); // away from the caster
    void update_aim(double delta); // every drawn frame
    void end_aim();                // what is seen becomes the place
    void cancel_aim();
    bool is_aiming() const { return aiming; }

    void set_cast_element(int p_index) { cast_element = p_index < 0 ? 0 : p_index; }
    int get_cast_element() const { return cast_element; }
    void cycle_element();
    void set_elements(const TypedArray<VividElementData> &p_elements) { elements = p_elements; }
    TypedArray<VividElementData> get_elements() const { return elements; }
    // Element at index (wraps); null if the list is empty.
    Ref<VividElementData> get_element_data(int p_index) const;

    void set_filters(const TypedArray<VividSpellFilter> &p_filters) { filters = p_filters; }
    TypedArray<VividSpellFilter> get_filters() const { return filters; }
    // False if the scheme is full (or the part is null); equipping twice is a no-op.
    bool equip_filter(const Ref<VividSpellFilter> &p_filter);
    void unequip_filter(const Ref<VividSpellFilter> &p_filter);
    void set_equipped_filters(const TypedArray<VividSpellFilter> &p_filters);
    TypedArray<VividSpellFilter> get_equipped_filters() const { return equipped_filters; }
    void set_scheme_capacity(int p_capacity);
    int get_scheme_capacity() const { return scheme_capacity; }
    Ref<VividSpellFilter> get_scheme() const { return VividSpellFilter::combine(equipped_filters); }

    float get_beam_damage() const { return beam_damage; }
    float get_beam_range() const { return beam_range; }
    float get_beam_overload() const { return beam_overload_cost; }
    float get_overload() const { return overload; }
    float get_overload_max() const { return overload_max; }
    bool is_overheated() const { return overheat_timer > 0.0f; }

private:
    CharacterBody3D &body;
    Camera3D *eye = nullptr; // child of the body, set once

    float overload = 0.0f;
    float overload_max = 100.0f;
    float overload_vent = 22.0f;      // per second
    float overheat_lockout = 1.5f;
    float overheat_timer = 0.0f;      // >0 = locked out
    float cast_cooldown = 0.25f;
    float cast_cd_timer = 0.0f;

    int cast_element = 0;                          // index into `elements`
    TypedArray<VividElementData> elements;         // ELEMENT-DATA
    // Filter parts of the beam spell (SPELLCRAFT §2), put together in the workbench.
    TypedArray<VividSpellFilter> filters;          // parts the caster has
    TypedArray<VividSpellFilter> equipped_filters; // parts in the scheme: distinct, at most scheme_capacity
    int scheme_capacity = 2;                       // later: from the Prism's purity (SPELLCRAFT §5)

    // Form 1 — a piercing light beam.
    float beam_range = 30.0f;
    float beam_damage = 18.0f;
    float beam_overload_cost = 34.0f;

    // Form 2 — conjured wall (space control). Costs more overload than the beam.
    float wall_overload_cost = 55.0f;
    Vector3 wall_size = Vector3(4.0f, 3.0f, 0.5f);
    float wall_lifetime = 6.0f;
    float wall_range = 12.0f;           // metres from the caster
    struct Place {
        float distance = 3.5f; // from the body along the look
        float turn = 0.0f;     // radians around the body's up; 0 = faces the caster
        float probe = 5.0f;    // the ground is looked for from this height over the body
    };
    Place wall_place; // of the last wall: a tap repeats it
    Place wall_aim;   // being chosen
    bool aiming = false;
    float aim_time = 0.0f;
    float aim_push = 0.0f;
    MeshInstance3D *ghost = nullptr;    // child of the body, made on the first aim
    Ref<StandardMaterial3D> ghost_material;
    void _follow_look();
    Transform3D _wall_transform(const Place &p_place) const; // global; for the ghost and the cast
    float _reach(const Place &p_place) const; // distance the wall can really have
    Dictionary _ground_ray(const Vector3 &p_from, const Vector3 &p_to) const;

    PhysicsDirectSpaceState3D *_space() const; // null = there is no world or eye yet
    vivid_optics::Trace _trace_beam(PhysicsDirectSpaceState3D *p_space, const Ref<VividSpellFilter> &p_filter, int p_beam) const;
    void _add_overload(float p_cost);
    void _burn_terrain(const Vector3 &p_at, float p_radius);
};

} // namespace godot

#endif // VIVID_SPELLCASTER_H
