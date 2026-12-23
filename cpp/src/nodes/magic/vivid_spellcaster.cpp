#include "vivid_spellcaster.h"
#include "vivid_beam_optics.h"
#include "vivid_magic_wall.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/object.hpp>

using namespace godot;

static const float HOLD_DELAY = 0.15f;      // seconds: shorter is a tap
static const float TURN_STEP = 15.0f;       // degrees
static const float PUSH_STEP = 0.5f;        // metres
static const float PLACE_LOOK_REACH = 60.0f; // the look may land beyond the range; the wall stops at it
static const float PLACE_CLEARANCE = 0.6f;  // from the caster's middle to the nearest edge of the wall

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

PhysicsDirectSpaceState3D *VividSpellcaster::_space() const {
    if (!eye) return nullptr;
    const Ref<World3D> world = body.get_world_3d();
    return world.is_valid() ? world->get_direct_space_state() : nullptr;
}

vivid_optics::Trace VividSpellcaster::_trace_beam(PhysicsDirectSpaceState3D *p_space, const Ref<VividSpellFilter> &p_filter, int p_beam) const {
    const Basis view = eye->get_global_transform().basis;
    const Vector3 dir = vivid_optics::fan(-view.get_column(2), view.get_column(1), p_beam, p_filter->get_beam_count(),
                                          Math::deg_to_rad(p_filter->get_beam_spread()));
    return vivid_optics::trace_beam(p_space, body.get_rid(), eye->get_global_position(), dir,
                                    beam_range * p_filter->get_range_scale(), beam_damage * p_filter->get_damage_scale(),
                                    get_element_data(cast_element));
}

bool VividSpellcaster::aims_at_target() const {
    PhysicsDirectSpaceState3D *space = _space();
    if (!space) return false;
    const Ref<VividSpellFilter> filter = get_scheme();
    for (int b = 0; b < filter->get_beam_count(); b++)
        if (!_trace_beam(space, filter, b).hits.empty()) return true;
    return false;
}

bool VividSpellcaster::cast_beam() {
    PhysicsDirectSpaceState3D *space = is_ready() ? _space() : nullptr;
    if (!space) return false;

    const Ref<VividSpellFilter> filter = get_scheme();

    int segments = 0, targets = 0;
    for (int b = 0; b < filter->get_beam_count(); b++) {
        const vivid_optics::Trace trace = _trace_beam(space, filter, b);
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
    if (!is_ready() || !_space()) return false;
    SceneTree *st = body.get_tree();
    Node *scene = st ? st->get_current_scene() : nullptr;
    if (!scene) return false;

    VividMagicWall *wall = memnew(VividMagicWall);
    wall->set_wall_size(wall_size);
    wall->set_lifetime(wall_lifetime);
    wall->set_element(get_element_data(cast_element));
    // Placed BEFORE entering the tree: a body added at the origin and moved afterwards spends a
    // physics step there and shoves whoever stands near (0, 0, 0).
    Transform3D xf = _wall_transform(wall_place);
    if (const Node3D *root3d = Object::cast_to<Node3D>(scene)) xf = root3d->get_global_transform().affine_inverse() * xf;
    wall->set_transform(xf);
    scene->add_child(wall);

    _add_overload(wall_overload_cost);
    VIVID_LOG("[MAGIC] Conjured wall. Overload ", (int)overload, "/", (int)overload_max);
    return true;
}

// ========================================================================
// PLACING
// ========================================================================

void VividSpellcaster::aim_wall() {
    wall_place.probe = Place().probe; // the last look is over; its distance and turn are kept
    wall_aim = wall_place;
    aiming = true;
    aim_time = 0.0f;
    aim_push = 0.0f;
}

void VividSpellcaster::turn_wall(int p_steps) {
    if (!aiming) return;
    aim_time = HOLD_DELAY; // whoever turns it wants to see it
    wall_aim.turn = Math::wrapf(wall_aim.turn + Math::deg_to_rad(TURN_STEP) * (float)p_steps, -(float)Math_PI, (float)Math_PI);
}

void VividSpellcaster::push_wall(int p_steps) {
    if (!aiming) return;
    aim_time = HOLD_DELAY;
    _follow_look();
    const float before = wall_aim.distance;
    const float after = CLAMP(before + PUSH_STEP * (float)p_steps, 0.0f, wall_range);
    aim_push += after - before; // nothing piles up at the ends of the range
}

void VividSpellcaster::update_aim(double delta) {
    if (!aiming) return;
    aim_time += (float)delta;
    if (aim_time < HOLD_DELAY || !_space()) return;
    _follow_look();
    if (!ghost) {
        ghost_material.instantiate();
        ghost_material->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
        ghost_material->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
        Ref<BoxMesh> box;
        box.instantiate();
        box->set_size(wall_size);
        ghost = memnew(MeshInstance3D);
        ghost->set_name("WallGhost");
        ghost->set_mesh(box);
        ghost->set_material_override(ghost_material);
        ghost->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
        ghost->set_as_top_level(true);
        body.add_child(ghost);
    }
    const Ref<VividElementData> element = get_element_data(cast_element);
    Color tint = element.is_valid() ? element->get_albedo_color() : Color(1, 1, 1);
    if (!is_ready()) tint = Color(0.5f, 0.5f, 0.5f);
    tint.a = 0.3f;
    ghost_material->set_albedo(tint);
    ghost->set_global_transform(_wall_transform(wall_aim));
    ghost->set_visible(true);
}

void VividSpellcaster::end_aim() {
    if (!aiming) return;
    if (aim_time >= HOLD_DELAY) {
        _follow_look();
        wall_place = wall_aim;
        wall_place.distance = _reach(wall_aim);
    }
    cancel_aim();
}

void VividSpellcaster::cancel_aim() {
    aiming = false;
    if (ghost) ghost->set_visible(false);
}

Dictionary VividSpellcaster::_ground_ray(const Vector3 &p_from, const Vector3 &p_to) const {
    Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(p_from, p_to);
    q->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::DEBRIS);
    TypedArray<RID> exclude;
    exclude.push_back(body.get_rid());
    q->set_exclude(exclude);
    return _space()->intersect_ray(q);
}

// The place looked at, as a distance from the body: the wall stays on the line of the look.
void VividSpellcaster::_follow_look() {
    const Vector3 up = body.get_up_direction();
    const Vector3 from = eye->get_global_position();
    const Dictionary hit = _ground_ray(from, from - eye->get_global_transform().basis.get_column(2) * PLACE_LOOK_REACH);
    float seen = wall_range;
    wall_aim.probe = Place().probe;
    if (!hit.is_empty()) {
        const Vector3 way = Vector3(hit["position"]) - body.get_global_position();
        const float rise = way.dot(up);
        seen = (way - up * rise).length();
        // A steep face: stand at its foot, not inside it.
        if (Vector3(hit["normal"]).dot(up) < 0.5f) seen -= wall_size.z;
        // Look for the ground from just over the point seen, or a wall under a ledge lands on top.
        if (seen <= wall_range && Math::is_zero_approx(aim_push)) wall_aim.probe = rise + 1.0f;
    }
    wall_aim.distance = CLAMP(MIN(seen, wall_range) + aim_push, 0.0f, wall_range);
}

// A turned wall reaches back towards the caster: it never stands in them.
float VividSpellcaster::_reach(const Place &p_place) const {
    const float half = Math::abs(Math::sin(p_place.turn)) * wall_size.x * 0.5f + Math::abs(Math::cos(p_place.turn)) * wall_size.z * 0.5f;
    return MAX(p_place.distance, half + PLACE_CLEARANCE);
}

Transform3D VividSpellcaster::_wall_transform(const Place &p_place) const {
    const Vector3 up = body.get_up_direction(); // gravity may point anywhere
    Vector3 look = -eye->get_global_transform().basis.get_column(2);
    look -= up * look.dot(up);
    if (look.length_squared() < 1e-4f) { // straight up or down
        look = -body.get_global_transform().basis.get_column(2);
        look -= up * look.dot(up);
    }
    look = look.normalized();

    const Vector3 base = body.get_global_position() + look * _reach(p_place);
    const Dictionary ground = _ground_ray(base + up * p_place.probe, base - up * 30.0f);
    const Vector3 foot = ground.is_empty() ? base : Vector3(ground["position"]);
    const Vector3 face = look.rotated(up, p_place.turn); // the thin axis blocks this way
    return Transform3D(Basis(face.cross(up), up, -face), foot + up * (wall_size.y * 0.5f));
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
