#include "vivid_spellcaster.h"
#include "vivid_beam_optics.h"
#include "vivid_magic_wall.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/object.hpp>

using namespace godot;

void VividSpellcaster::setup(Camera3D *p_eye) {
    eye = p_eye;

    // ELEMENT-DATA: the scene may set `elements`; otherwise the spectrum set from disk.
    if (elements.is_empty()) {
        static const char *const DEFAULT_ELEMENTS[] = {
            "res://resources/elements/spectrum/0_light.tres",
            "res://resources/elements/spectrum/1_inferno.tres",
            "res://resources/elements/spectrum/2_tide.tres",
            "res://resources/elements/spectrum/3_squall.tres",
            "res://resources/elements/spectrum/4_monolith.tres",
        };
        for (const char *path : DEFAULT_ELEMENTS) {
            Ref<VividElementData> e = ResourceLoader::get_singleton()->load(path);
            if (e.is_valid()) elements.push_back(e);
            else VIVID_ERR("[MAGIC] missing element resource ", path);
        }
    }

    if (filters.is_empty()) {
        static const char *const DEFAULT_FILTERS[] = {
            "res://resources/filters/1_shatter.tres",
            "res://resources/filters/2_focus.tres",
            "res://resources/filters/3_burn.tres",
        };
        for (const char *path : DEFAULT_FILTERS) {
            Ref<VividSpellFilter> f = ResourceLoader::get_singleton()->load(path);
            if (f.is_valid()) filters.push_back(f);
            else VIVID_ERR("[MAGIC] missing filter resource ", path);
        }
    }
}

void VividSpellcaster::update(double delta) {
    if (cast_cd_timer > 0.0f) cast_cd_timer -= (float)delta;
    if (overheat_timer > 0.0f) overheat_timer -= (float)delta;
    if (overload > 0.0f) {
        overload -= overload_vent * (float)delta;
        if (overload < 0.0f) overload = 0.0f;
    }
}

// ========================================================================
// ELEMENT AND SCHEME
// ========================================================================

void VividSpellcaster::cycle_element() {
    if (!elements.is_empty()) cast_element = (cast_element + 1) % (int)elements.size();
}

Ref<VividElementData> VividSpellcaster::get_element_data(int p_index) const {
    if (elements.is_empty()) return Ref<VividElementData>();
    const int n = (int)elements.size();
    return elements[((p_index % n) + n) % n];
}

bool VividSpellcaster::equip_filter(const Ref<VividSpellFilter> &p_filter) {
    if (p_filter.is_null()) return false;
    if (equipped_filters.has(p_filter)) return true;
    if (equipped_filters.size() >= scheme_capacity) return false;
    equipped_filters.push_back(p_filter);
    return true;
}

void VividSpellcaster::unequip_filter(const Ref<VividSpellFilter> &p_filter) {
    equipped_filters.erase(p_filter);
}

void VividSpellcaster::set_equipped_filters(const TypedArray<VividSpellFilter> &p_filters) {
    equipped_filters = TypedArray<VividSpellFilter>(); // not clear(): the array may be shared
    for (int64_t i = 0; i < p_filters.size(); i++) equip_filter(p_filters[i]);
}

void VividSpellcaster::set_scheme_capacity(int p_capacity) {
    scheme_capacity = MAX(p_capacity, 0);
    if (equipped_filters.size() > scheme_capacity) equipped_filters.resize(scheme_capacity);
}

// ========================================================================
// CASTS
// ========================================================================

PhysicsDirectSpaceState3D *VividSpellcaster::_space_to_cast() const {
    if (overheat_timer > 0.0f) return nullptr; // overheated → locked out
    if (cast_cd_timer > 0.0f) return nullptr;  // per-cast cadence
    if (!eye) return nullptr;
    const Ref<World3D> world = body.get_world_3d();
    return world.is_valid() ? world->get_direct_space_state() : nullptr;
}

bool VividSpellcaster::cast_beam() {
    PhysicsDirectSpaceState3D *space = _space_to_cast();
    if (!space) return false;

    const Ref<VividSpellFilter> filter = get_scheme();

    const Basis view = eye->get_global_transform().basis;
    const Vector3 from = eye->get_global_position();
    const Ref<VividElementData> element = get_element_data(cast_element);
    int segments = 0, targets = 0;
    for (int b = 0; b < filter->get_beam_count(); b++) {
        const Vector3 dir = vivid_optics::fan(-view.get_column(2), view.get_column(1), b, filter->get_beam_count(),
                                              Math::deg_to_rad(filter->get_beam_spread()));
        const vivid_optics::Trace trace = vivid_optics::trace_beam(
                space, body.get_rid(), from, dir, beam_range * filter->get_range_scale(),
                beam_damage * filter->get_damage_scale(), element);
        for (const vivid_optics::Hit &h : trace.hits) {
            // Re-resolve: a target's damage handler may have freed another one.
            if (Object *target = ObjectDB::get_instance(h.target)) target->call("take_damage", h.damage, &body);
        }
        for (size_t i = 0; i < trace.segments.size(); i++) {
            const vivid_optics::Segment &seg = trace.segments[i];
            // A wall may carry an element that is not in the caster's list: keep the cast's look.
            const int found = (int)elements.find(seg.element);
            body.emit_signal("magic_beam", seg.from, seg.to, found >= 0 ? found : cast_element, (int)i,
                             seg.end != vivid_optics::Segment::END_RANGE);
            if (seg.end == vivid_optics::Segment::END_TERRAIN) _burn_terrain(seg.to, filter->get_burn_radius());
        }
        segments += (int)trace.segments.size();
        targets += (int)trace.hits.size();
    }
    _add_overload(beam_overload_cost * filter->get_overload_scale());
    VIVID_LOG("[MAGIC] ", filter->get_filter_name(), " beam: ", segments, " segment(s), ",
        targets, " hit(s). Overload ", (int)overload, "/", (int)overload_max);
    return true;
}

// Conjure a short-lived wall ahead of the caster. It takes the current element, which decides what
// it does to beams.
bool VividSpellcaster::cast_wall() {
    PhysicsDirectSpaceState3D *space = _space_to_cast();
    if (!space) return false;

    Vector3 fwd = -eye->get_global_transform().basis.get_column(2);
    fwd.y = 0.0f;
    if (fwd.length() < 0.01f) return false;
    fwd = fwd.normalized();

    Vector3 base = body.get_global_position() + fwd * wall_distance;
    // Drop the wall onto the ground under the target point.
    Ref<PhysicsRayQueryParameters3D> gq =
        PhysicsRayQueryParameters3D::create(base + Vector3(0, 5, 0), base - Vector3(0, 30, 0));
    gq->set_collision_mask(vivid_layers::TERRAIN);
    TypedArray<RID> excl; excl.push_back(body.get_rid());
    gq->set_exclude(excl);
    Dictionary ghit = space->intersect_ray(gq);
    float ground_y = base.y;
    if (!ghit.is_empty()) { Vector3 gp = ghit["position"]; ground_y = gp.y; }

    SceneTree *st = body.get_tree();
    Node *scene = st ? st->get_current_scene() : nullptr;
    if (!scene) return false;

    VividMagicWall *wall = memnew(VividMagicWall);
    wall->set_wall_size(wall_size);
    wall->set_lifetime(wall_lifetime);
    wall->set_element(get_element_data(cast_element));
    // Placed BEFORE entering the tree: a body added at the origin and moved afterwards spends a
    // physics step there and shoves whoever stands near (0, 0, 0). Thin axis blocks `fwd`.
    Transform3D xf(Basis(Vector3(0.0f, 1.0f, 0.0f), body.get_rotation().y),
                   Vector3(base.x, ground_y + wall_size.y * 0.5f, base.z));
    if (const Node3D *root3d = Object::cast_to<Node3D>(scene)) xf = root3d->get_global_transform().affine_inverse() * xf;
    wall->set_transform(xf);
    scene->add_child(wall);

    _add_overload(wall_overload_cost);
    VIVID_LOG("[MAGIC] Conjured wall. Overload ", (int)overload, "/", (int)overload_max);
    return true;
}

// "Cutting mountains" as a property of the build (SPELLCRAFT §2): the hotter the caster already is,
// the bigger the bite, up to twice the filter's radius at the cap.
void VividSpellcaster::_burn_terrain(const Vector3 &p_at, float p_radius) {
    if (p_radius <= 0.0f) return;
    VividTerrainManager *terrain = Object::cast_to<VividTerrainManager>(body.get_tree()->get_first_node_in_group("terrain_manager"));
    if (terrain) terrain->deform_sphere(p_at, p_radius * (1.0f + overload / overload_max));
}

// Every cast ends here: heat, cadence, and the lockout when the cap is reached.
void VividSpellcaster::_add_overload(float p_cost) {
    overload += p_cost;
    cast_cd_timer = cast_cooldown;
    if (overload < overload_max) return;
    overload = overload_max;
    overheat_timer = overheat_lockout;
    body.emit_signal("overheated");
    VIVID_LOG("[MAGIC] OVERHEAT — locked out ", overheat_lockout, "s");
}
