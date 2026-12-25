#include "vivid_player_debug.h"
#include "vivid_crosshair.h"
#include "vivid_minimap.h"
#include "vivid_player.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../world/vivid_gravity_zone.h"
#include "../world/vivid_weather.h"
#include "../../core/vivid_input.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_settings.h"
#include "../../data/resources/vivid_biome_data.h"

#include "../enemy/vivid_enemy.h"

#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <cmath>

using namespace godot;
using vivid_input::key_label;

static const float HUD_PERIOD = 0.1f;
static const float TARGET_PERIOD = 0.05f; // the beam is traced this often for the crosshair

// Terraform debug brush constants. Sized from the brief: a 4-unit blast and a 6 x 2 x 0.6 slab.
// Reach is generous because the camera sits well above the ground.
static const float DEBUG_SPHERE_RADIUS = 4.0f;
// Cut planes must be at least ~1.6 m thick: the world is sampled every metre, and a thinner slab
// slips between the samples in places, which is what made the old blade cut ragged.
static const Vector2 DEBUG_BLADE_HALF = Vector2(45.0f, 40.0f); // along, deep
static const float DEBUG_BLADE_MOMENTUM = 2.0e7f;
static const Vector2 DEBUG_FELL_HALF = Vector2(75.0f, 75.0f);
static const float DEBUG_FELL_MOMENTUM = 3.0e8f; // kg m/s: 2 m/s to a hilltop of 150 000 t
static const float DEBUG_FELL_SLANT_DEG = 24.0f;
static const float DEBUG_REWIND_RADIUS = 12.0f;
static const float DEBUG_FELL_REACH = 300.0f;
static const float DEBUG_DEFORM_REACH = 80.0f;

void VividPlayerDebug::setup() {
    fps_label = Object::cast_to<Label>(player.get_node_or_null("FPSLabel/Display"));

    CanvasLayer *map_layer = memnew(CanvasLayer);
    map_layer->set_name("Minimap");
    player.add_child(map_layer);
    minimap = memnew(VividMinimap);
    map_layer->add_child(minimap);
    minimap->set_visible(hud_mode != HUD_OFF);
    crosshair = memnew(VividCrosshair);
    crosshair->set_name("Crosshair");
    map_layer->add_child(crosshair);
}

void VividPlayerDebug::handle_input(const Ref<InputEvent> &p_event) {
    namespace act = vivid_input;
    if (p_event->is_action_pressed(act::DEBUG_WEATHER)) _next_weather();
    else if (p_event->is_action_pressed(act::DEBUG_GRAVITY)) _spawn_gravity_zone();
    else if (p_event->is_action_pressed(act::DEBUG_DUMMY)) _place_dummy();
    else if (p_event->is_action_pressed(act::DEBUG_HUD)) set_hud_mode((hud_mode + 1) % HUD_MODE_COUNT);
    else if (p_event->is_action_pressed(act::DEBUG_TP_PLAINS)) _teleport_to_nearest_biome(0);
    else if (p_event->is_action_pressed(act::DEBUG_TP_HILLS)) _teleport_to_nearest_biome(1);
    else if (p_event->is_action_pressed(act::DEBUG_TP_MOUNTAINS)) _teleport_to_nearest_biome(2);
    else if (p_event->is_action_pressed(act::DEBUG_TP_ORIGIN)) _teleport_to_origin();
    else if (p_event->is_action_pressed(act::DEBUG_UNSTUCK)) _unstuck();
    else if (p_event->is_action_pressed(act::DEBUG_CARVE)) _deform(CUT_SPHERE);
    else if (p_event->is_action_pressed(act::DEBUG_CUT)) _deform(CUT_BLADE);
    else if (p_event->is_action_pressed(act::DEBUG_FELL_FLAT)) _deform(CUT_FLAT);
    else if (p_event->is_action_pressed(act::DEBUG_FELL_SLANT)) _deform(CUT_SLANT);
    else if (p_event->is_action_pressed(act::DEBUG_REWIND)) _rewind(Input::get_singleton()->is_action_pressed(act::SPRINT));
}

VividTerrainManager *VividPlayerDebug::_terrain() const {
    return Object::cast_to<VividTerrainManager>(player.get_tree()->get_first_node_in_group("terrain_manager"));
}

// ========================================================================
// HUD
// ========================================================================

void VividPlayerDebug::load_hud_mode() {
    hud_mode = CLAMP((int)vivid_settings::get("display", "hud_mode", hud_mode), 0, HUD_MODE_COUNT - 1);
}

void VividPlayerDebug::set_hud_mode(int p_mode) {
    hud_mode = CLAMP(p_mode, 0, HUD_MODE_COUNT - 1);
    hud_timer = 0.0f;
    if (minimap) minimap->set_visible(hud_mode != HUD_OFF);
    vivid_settings::set("display", "hud_mode", hud_mode);
    vivid_settings::save();
}

void VividPlayerDebug::_update_crosshair(double delta) {
    if (!crosshair) return;
    crosshair->set_visible(hud_mode != HUD_OFF && !player.is_ui_open());
    if (!crosshair->is_visible()) return;
    const VividSpellcaster &magic = player.get_magic();
    target_timer -= (float)delta;
    if (target_timer <= 0.0f) {
        target_timer = TARGET_PERIOD;
        on_target = magic.aims_at_target();
    }
    const Ref<VividElementData> element = magic.get_element_data(magic.get_cast_element());
    crosshair->show_state(element.is_valid() ? element->get_albedo_color() : Color(1, 1, 1), magic.is_ready(), on_target);
}

void VividPlayerDebug::update(double delta) {
    _update_crosshair(delta);
    if (!fps_label) return;
    // Building and shaping the text every tick costs more than anyone can read.
    hud_timer -= (float)delta;
    if (hud_timer > 0.0f) return;
    hud_timer = HUD_PERIOD;

    fps_label->set_visible(hud_mode != HUD_OFF);
    if (hud_mode == HUD_OFF) return;

    const VividSpellcaster &magic = player.get_magic();
    const PackedStringArray loot = player.get_run_loot();
    const Ref<VividElementData> el = magic.get_element_data(magic.get_cast_element());
    const String spell = (el.is_valid() ? el->get_element_name() : String("-"))
          + " [" + key_label(vivid_input::CYCLE_ELEMENT) + "]   Beam: " + magic.get_scheme()->get_filter_name()
          + " [" + key_label(vivid_input::WORKBENCH) + "]";
    if (hud_mode == HUD_PLAY) {
        String text = "HP " + String::num_int64((int)player.get_hp()) + "    Overload " + String::num_int64((int)magic.get_overload())
              + (magic.is_overheated() ? "  OVERHEAT" : "") + "\n" + spell;
        if (loot.size() > 0) text += "\nCarrying: " + String::num_int64(loot.size());
        if (player.is_observer()) text += "\nObserver [" + key_label(vivid_input::DEBUG_FLY) + "]";
        if (magic.is_aiming())
            text += "\nWall: [" + key_label(vivid_input::PLACE_UP) + "/" + key_label(vivid_input::PLACE_DOWN) + "] turn, with ["
                  + key_label(vivid_input::SPRINT) + "] nearer/farther, [" + key_label(vivid_input::CAST) + "] cancel, let go to cast";
        fps_label->set_text(text);
        return;
    }

    String text = "FPS: " + String::num_int64((int)Engine::get_singleton()->get_frames_per_second());
    {
        Vector3 p = player.get_global_position();
        text += "\nPos: " + String::num(p.x, 1) + ", " + String::num(p.y, 1) + ", " + String::num(p.z, 1);
        if (const VividTerrainManager *terrain = _terrain()) {
            int cs = (int)terrain->get_chunk_size();
            if (cs < 1) cs = 1;
            int ccx = (int)std::floor(p.x / (float)cs);
            int ccz = (int)std::floor(p.z / (float)cs);
            text += "\nChunk: (" + String::num_int64(ccx) + ", " + String::num_int64(ccz) + ")";
            Ref<VividBiomeData> biome = terrain->get_biome_data();
            if (biome.is_valid()) {
                Dictionary info = biome->get_terrain_info(p.x, p.z);
                text += "\n" + String(info["biome_name"]) + " | " + String(info["region"])
                      + " | ground=" + String::num((float)info["height"], 1);
            }
        }
        const VividMelee::Phase swing = player.get_attack_phase();
        const char *atk = swing == VividMelee::STARTUP ? " ATK:startup"
                        : swing == VividMelee::ACTIVE  ? " ATK:ACTIVE"
                        : swing == VividMelee::RECOVERY ? " ATK:recovery" : "";
        text += "\nHP: " + String::num((int)player.get_hp()) + "/" + String::num((int)player.get_max_hp())
              + (player.get_is_dashing() ? "  [DASH i-frames]" : player.is_guarding() ? "  [GUARD]" : "") + atk;
        text += "\nOverload: " + String::num((int)magic.get_overload()) + "/" + String::num((int)magic.get_overload_max())
              + (magic.is_overheated() ? "  [OVERHEAT]" : "")
              + "   Element: " + spell;
        if (const VividWeather *weather = Object::cast_to<VividWeather>(player.get_tree()->get_first_node_in_group("weather")))
            text += "\nWeather: " + weather->get_kind_name() + (weather->get_forced() >= 0 ? " (forced)" : "")
                  + "  wet " + String::num(weather->get_wetness(), 1) + "  snow " + String::num(weather->get_snow_cover(), 1)
                  + "   Gravity: " + String::num(player.get_gravity().length(), 1);
        text += "\nCarrying: " + String::num_int64(loot.size()) + " (run loot)";
        // Key hints follow the current bindings (INPUT-ACTIONS), not literals.
        namespace act = vivid_input;
        text += "\n[" + key_label(act::ATTACK) + "]Hand [" + key_label(act::KICK) + "]Leg, hold = heavy, WASD = which  [" + key_label(act::SHOVE) + "]Shove ["
              + key_label(act::BLOCK) + "]Block/parry [" + key_label(act::DASH) + "]Dodge, hold = sprint";
        text += "\n[" + key_label(act::CAST) + "]Beam ["
              + key_label(act::CAST_WALL) + "]Wall [" + key_label(act::INTERACT) + "]Interact ["
              + key_label(act::EXTRACT) + "]Extract [" + key_label(act::ABORT_RUN) + "]Fail";
        text += "\n[" + key_label(act::DEBUG_TP_PLAINS) + "]Plains [" + key_label(act::DEBUG_TP_HILLS) + "]Hills ["
              + key_label(act::DEBUG_TP_MOUNTAINS) + "]Mtn [" + key_label(act::DEBUG_TP_ORIGIN) + "]Origin ["
              + key_label(act::DEBUG_UNSTUCK) + "]Unstuck [" + key_label(act::DEBUG_HUD) + "]HUD";
        text += "\n[" + key_label(act::DEBUG_CARVE) + "]Carve sphere r4  [" + key_label(act::DEBUG_CUT) + "]Blade cut  [" + key_label(act::DEBUG_FELL_FLAT) + "]Fell flat  [" + key_label(act::DEBUG_FELL_SLANT) + "]Fell slanted  [" + key_label(act::DEBUG_REWIND) + "]Rewind the last blow (+" + key_label(act::SPRINT) + ": all)";
        text += "\n[" + key_label(act::DEBUG_FLY) + "]Observer" + (player.is_observer() ? " ON, wheel = speed " + String::num(player.get_observer_speed(), 0) : String(""))
              + "  [" + key_label(act::DEBUG_DUMMY) + "]Dummy beast, again: it attacks  [" + key_label(act::DEBUG_GRAVITY) + "]Gravity bubble  [" + key_label(act::DEBUG_WEATHER) + "]Weather  ["
              + key_label(act::TOGGLE_FULLSCREEN) + "]Fullscreen  [" + key_label(act::TOGGLE_MOUSE) + "]Settings";
    }

    fps_label->set_text(text);
}

// ========================================================================
// WORLD
// ========================================================================

// A bubble that gently lifts whoever is inside, a few metres ahead.
void VividPlayerDebug::_spawn_gravity_zone() {
    Node *scene = player.get_tree()->get_current_scene();
    if (!scene) return;
    VividGravityZone *zone = memnew(VividGravityZone);
    zone->set_lifetime(12.0f);
    zone->set_position(player.get_global_position() - player.get_global_transform().basis.get_column(2) * 10.0f);
    scene->add_child(zone);
}

// A beast that only stands and takes blows, two metres ahead with its face to the player. The next press lets it
// attack (it bites weakly), the third takes it away.
void VividPlayerDebug::_place_dummy() {
    Node *scene = player.get_parent();
    if (!scene) return;
    if (VividEnemy *old = Object::cast_to<VividEnemy>(ObjectDB::get_instance(dummy_id))) {
        if (old->get_enable_attack()) {
            old->queue_free();
            dummy_id = 0;
        } else {
            old->set_enable_attack(true);
        }
        return;
    }
    VividEnemy *dummy = memnew(VividEnemy);
    dummy->set_data(ResourceLoader::get_singleton()->load("res://resources/enemies/inugami.tres"));
    dummy->set_enable_attack(false);
    dummy->set_attack_damage(1.0f);
    dummy->set_max_hp(100000.0f);
    const Transform3D at = player.get_global_transform();
    const Vector3 up = player.get_up_direction(), ahead = -at.basis.get_column(2);
    dummy->set_transform(Transform3D(Basis::looking_at(-ahead, up), at.origin + ahead * 2.0f + up * 0.3f));
    scene->add_child(dummy);
    dummy_id = dummy->get_instance_id();
}

// By the clock → clear → rain → snow → by the clock.
void VividPlayerDebug::_next_weather() {
    VividWeather *weather = Object::cast_to<VividWeather>(player.get_tree()->get_first_node_in_group("weather"));
    if (weather) weather->force_now(weather->get_forced() + 1); // clock -> clear -> rain -> snow -> clock
}

bool VividPlayerDebug::_aim_terrain_point(const VividTerrainManager &p_terrain, Vector3 &r_point) const {
    // Ray from the camera along its forward axis. Godot cameras look down LOCAL -Z, so the
    // forward vector is the negated third basis column.
    if (const Camera3D *camera = player.get_camera()) {
        const Transform3D cam = camera->get_global_transform();
        const Vector3 from = cam.origin;
        const Vector3 to = from - cam.basis.get_column(2) * DEBUG_DEFORM_REACH;

        if (World3D *w = player.get_world_3d().ptr()) {
            if (PhysicsDirectSpaceState3D *space = w->get_direct_space_state()) {
                Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(from, to);
                q->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::DEBRIS); // ignore enemies and pickups
                TypedArray<RID> exclude;
                exclude.push_back(player.get_rid());
                q->set_exclude(exclude);
                Dictionary hit = space->intersect_ray(q);
                // Only chunks around the player have a collider: beyond them the ray flies through
                // the near slope and may hit a farther one. The ground itself has the last word.
                Vector3 seen;
                const bool sees = p_terrain.aim_ground(from, (to - from).normalized(), DEBUG_FELL_REACH, seen);
                if (!hit.is_empty()) {
                    r_point = hit["position"];
                    if (sees && from.distance_to(seen) < from.distance_to(r_point) - 2.0f) r_point = seen;
                    return true;
                }
                if (sees) {
                    r_point = seen;
                    return true;
                }
            }
        }
    }

    // Fallback: the analytic surface directly under the player. The ray misses more often than
    // it looks like it should, because generate_heightmap_collisions is off and only FULL_VOXEL
    // chunks carry a collider — aim past that ring and there is physically nothing to hit.
    if (p_terrain.get_biome_data().is_valid()) {
        const Vector3 p = player.get_global_position();
        r_point = Vector3(p.x, p_terrain.get_biome_data()->calculate_height(p.x, p.z), p.z);
        return true;
    }
    return false;
}

void VividPlayerDebug::_rewind(bool p_all) {
    VividTerrainManager *terrain = _terrain();
    Vector3 point;
    if (!terrain || !_aim_terrain_point(*terrain, point)) return;
    const PackedFloat64Array moments = terrain->rewind_moments(point, DEBUG_REWIND_RADIUS);
    if (moments.is_empty()) { VIVID_LOG("[REWIND] nothing has happened at ", point); return; }
    terrain->rewind_to(point, DEBUG_REWIND_RADIUS, moments[p_all ? moments.size() - 1 : 0]);
}

void VividPlayerDebug::_deform(Cut p_cut) {
    VividTerrainManager *terrain = _terrain();
    if (!terrain) {
        VIVID_LOG("[DEFORM] no VividTerrainManager in scene");
        return;
    }

    Vector3 point;
    if (!_aim_terrain_point(*terrain, point)) {
        VIVID_LOG("[DEFORM] no aim point (no collider hit and no biome data)");
        return;
    }

    if (p_cut != CUT_SPHERE) {
        const Camera3D *camera = player.get_camera();
        const Basis view = camera ? camera->get_global_transform().basis : player.get_global_transform().basis;
        const Vector3 up = player.get_up_direction();
        Vector3 forward = -view.get_column(2);
        forward = forward - up * forward.dot(up);
        forward = forward.length_squared() > 1e-4f ? forward.normalized() : -player.get_global_transform().basis.get_column(2);
        Vector3 right = forward.cross(up).normalized();
        if (p_cut == CUT_BLADE) { // straight down, away from the one who strikes
            terrain->deform_blade(point + forward * (DEBUG_BLADE_HALF.x - 4.0f), DEBUG_BLADE_HALF,
                                  Basis(forward, right, forward.cross(right)), forward * DEBUG_BLADE_MOMENTUM);
        } else {
            // A wide sheet through the hill, level or tilted to one side like a sword stroke, so
            // that what is above it slides off.
            if (p_cut == CUT_SLANT) right = right.rotated(forward, Math::deg_to_rad(DEBUG_FELL_SLANT_DEG));
            // A hill bulges towards the player on both sides of the point aimed at: start before
            // it, or the flanks stay attached.
            terrain->deform_blade(point + forward * (DEBUG_FELL_HALF.y - 25.0f), DEBUG_FELL_HALF,
                                  Basis(right, right.cross(forward), -forward), forward * DEBUG_FELL_MOMENTUM);
        }
        VIVID_LOG("[DEFORM] cut ", (int)p_cut, " at ", point);
    } else {
        terrain->deform_sphere(point, DEBUG_SPHERE_RADIUS);
        VIVID_LOG("[DEFORM] sphere carve r=", DEBUG_SPHERE_RADIUS, " at ", point);
    }
}

// ========================================================================
// TELEPORTS
// ========================================================================

void VividPlayerDebug::_teleport_to_origin() {
    float h = 20.0f;
    const VividTerrainManager *terrain = _terrain();
    if (terrain && terrain->get_biome_data().is_valid())
        h = terrain->get_biome_data()->calculate_height(0.0f, 0.0f) + 3.0f;
    player.set_global_position(Vector3(0.0f, h, 0.0f));
}

// Pop to a safe height above current XZ.
void VividPlayerDebug::_unstuck() {
    const VividTerrainManager *terrain = _terrain();
    if (!terrain || terrain->get_biome_data().is_null()) return;
    const Vector3 p = player.get_global_position();
    player.set_global_position(Vector3(p.x, terrain->get_biome_data()->calculate_height(p.x, p.z) + 3.0f, p.z));
}

void VividPlayerDebug::_teleport_to_nearest_biome(int p_biome) {
    const VividTerrainManager *terrain = _terrain();
    if (!terrain) return;
    Ref<VividBiomeData> biome = terrain->get_biome_data();
    if (biome.is_null()) return;

    int cs = (int)terrain->get_chunk_size();
    if (cs < 1) cs = 1;
    Vector3 p = player.get_global_position();
    int ccx = (int)std::floor(p.x / (float)cs);
    int ccz = (int)std::floor(p.z / (float)cs);

    // Deterministic outward ring search (pure math — no streaming dependency).
    const int max_r = 96;
    for (int r = 0; r <= max_r; r++) {
        for (int dz = -r; dz <= r; dz++) {
            for (int dx = -r; dx <= r; dx++) {
                if (std::max(std::abs(dx), std::abs(dz)) != r) continue; // ring perimeter only
                float wx = (ccx + dx) * (float)cs + cs * 0.5f;
                float wz = (ccz + dz) * (float)cs + cs * 0.5f;
                Dictionary info = biome->get_terrain_info(wx, wz);
                if ((int)info["biome"] == p_biome) {
                    float h = (float)info["height"];
                    player.set_global_position(Vector3(wx, h + 3.0f, wz));
                    return;
                }
            }
        }
    }
}
