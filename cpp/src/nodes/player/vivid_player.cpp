#include "vivid_player.h"
#include "../../core/vivid_physics_layers.h"
#include "data/resources/vivid_biome_data.h"
#include "../terrain/vivid_world_save_system.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../magic/vivid_magic_wall.h"
#include "../magic/vivid_beam_optics.h"
#include "../magic/vivid_workbench.h"
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>
#include "../../core/vivid_log.h"
#include "../../core/vivid_input.h"
#include "../../core/vivid_settings.h"
#include <godot_cpp/classes/resource_loader.hpp>

using namespace godot;

// Terraform debug brush constants. Sized from the brief: a 4-unit blast and a 6 x 2 x 0.6 slab.
// Reach is generous because the camera sits well above the ground.
static const float DEBUG_SPHERE_RADIUS = 4.0f;
static const Vector3 DEBUG_SLAB_HALF_EXTENTS = Vector3(6.0f, 2.0f, 0.6f);
static const float DEBUG_DEFORM_REACH = 80.0f;

// Camera ceiling clearance. Eye height matches the value _ready() installs; the probe starts
// well inside the capsule so the ray never begins inside terrain, and the margin keeps the near
// plane out of the rock rather than exactly on it.
static const float CAMERA_EYE_HEIGHT = 1.8f;
static const float CAMERA_PROBE_BASE = 0.3f;
static const float CAMERA_CEILING_MARGIN = 0.25f;
static const float CAMERA_MIN_EYE_HEIGHT = 0.45f;
static const float CAMERA_CLEARANCE_SPEED = 12.0f;

static const float INPUT_BUFFER_TIME = 0.2f; // 12 frames at 60 (VISION §3.6: 10-15)
static const float HUD_PERIOD = 0.1f;

VividPlayer::VividPlayer() {
    // Дефолтные настройки
    speed = 15.0f;
    jump_velocity = 4.5f;
    gravity = 9.8f;
    sensitivity = 0.1f;
    camera_rotation_x = 0.0f;
    fps_label = nullptr;

    set_collision_layer(vivid_layers::PLAYER);
    set_collision_mask(vivid_layers::TERRAIN | vivid_layers::BARRIER);
}

VividPlayer::~VividPlayer() {}

void VividPlayer::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_speed", "p_speed"), &VividPlayer::set_speed);
    ClassDB::bind_method(D_METHOD("get_speed"), &VividPlayer::get_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "speed", PROPERTY_HINT_RANGE, "1.0,20.0,0.1"), "set_speed", "get_speed");

    ClassDB::bind_method(D_METHOD("set_jump_velocity", "p_jump_velocity"), &VividPlayer::set_jump_velocity);
    ClassDB::bind_method(D_METHOD("get_jump_velocity"), &VividPlayer::get_jump_velocity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "jump_velocity", PROPERTY_HINT_RANGE, "1.0,15.0,0.1"), "set_jump_velocity", "get_jump_velocity");

    ClassDB::bind_method(D_METHOD("set_sensitivity", "p_sensitivity"), &VividPlayer::set_sensitivity);
    ClassDB::bind_method(D_METHOD("get_sensitivity"), &VividPlayer::get_sensitivity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "sensitivity", PROPERTY_HINT_RANGE, "0.01,1.0,0.01"), "set_sensitivity", "get_sensitivity");

    ClassDB::bind_method(D_METHOD("set_gravity", "p_gravity"), &VividPlayer::set_gravity);
    ClassDB::bind_method(D_METHOD("get_gravity"), &VividPlayer::get_gravity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "gravity", PROPERTY_HINT_RANGE, "0.0,50.0,0.1"), "set_gravity", "get_gravity");

    ClassDB::bind_method(D_METHOD("set_sprint_multiplier", "v"), &VividPlayer::set_sprint_multiplier);
    ClassDB::bind_method(D_METHOD("get_sprint_multiplier"), &VividPlayer::get_sprint_multiplier);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "sprint_multiplier", PROPERTY_HINT_RANGE, "1.0,3.0,0.05"), "set_sprint_multiplier", "get_sprint_multiplier");

    ClassDB::bind_method(D_METHOD("start_dash"), &VividPlayer::start_dash);
    ClassDB::bind_method(D_METHOD("get_is_dashing"), &VividPlayer::get_is_dashing);
    ClassDB::bind_method(D_METHOD("is_invulnerable"), &VividPlayer::is_invulnerable);

    ClassDB::bind_method(D_METHOD("start_attack"), &VividPlayer::start_attack);
    ClassDB::bind_method(D_METHOD("take_damage", "amount", "source"), &VividPlayer::take_damage);
    ClassDB::bind_method(D_METHOD("get_hp"), &VividPlayer::get_hp);
    ClassDB::bind_method(D_METHOD("get_max_hp"), &VividPlayer::get_max_hp);
    ADD_SIGNAL(MethodInfo("player_damaged", PropertyInfo(Variant::FLOAT, "amount"), PropertyInfo(Variant::FLOAT, "hp")));
    ADD_SIGNAL(MethodInfo("player_died"));

    ClassDB::bind_method(D_METHOD("cast_magic"), &VividPlayer::cast_magic);
    ClassDB::bind_method(D_METHOD("cast_wall"), &VividPlayer::cast_wall);
    ClassDB::bind_method(D_METHOD("set_cast_element", "e"), &VividPlayer::set_cast_element);
    ClassDB::bind_method(D_METHOD("get_cast_element"), &VividPlayer::get_cast_element);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "cast_element"), "set_cast_element", "get_cast_element");
    ClassDB::bind_method(D_METHOD("set_elements", "p_elements"), &VividPlayer::set_elements);
    ClassDB::bind_method(D_METHOD("get_elements"), &VividPlayer::get_elements);
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "elements", PROPERTY_HINT_ARRAY_TYPE, "VividElementData"), "set_elements", "get_elements");
    ClassDB::bind_method(D_METHOD("set_scheme_capacity", "p_capacity"), &VividPlayer::set_scheme_capacity);
    ClassDB::bind_method(D_METHOD("get_scheme_capacity"), &VividPlayer::get_scheme_capacity);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "scheme_capacity", PROPERTY_HINT_RANGE, "0,8,1"), "set_scheme_capacity", "get_scheme_capacity");
    ClassDB::bind_method(D_METHOD("set_equipped_filters", "p_filters"), &VividPlayer::set_equipped_filters);
    ClassDB::bind_method(D_METHOD("get_equipped_filters"), &VividPlayer::get_equipped_filters);
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "equipped_filters", PROPERTY_HINT_ARRAY_TYPE, "VividSpellFilter"), "set_equipped_filters", "get_equipped_filters");
    ClassDB::bind_method(D_METHOD("equip_filter", "p_filter"), &VividPlayer::equip_filter);
    ClassDB::bind_method(D_METHOD("unequip_filter", "p_filter"), &VividPlayer::unequip_filter);
    ClassDB::bind_method(D_METHOD("get_scheme"), &VividPlayer::get_scheme);
    ClassDB::bind_method(D_METHOD("set_filters", "p_filters"), &VividPlayer::set_filters);
    ClassDB::bind_method(D_METHOD("get_filters"), &VividPlayer::get_filters);
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "filters", PROPERTY_HINT_ARRAY_TYPE, "VividSpellFilter"), "set_filters", "get_filters");
    ClassDB::bind_method(D_METHOD("get_element_data", "p_index"), &VividPlayer::get_element_data);
    ClassDB::bind_method(D_METHOD("get_overload"), &VividPlayer::get_overload);
    ClassDB::bind_method(D_METHOD("get_overload_max"), &VividPlayer::get_overload_max);
    ClassDB::bind_method(D_METHOD("is_overheated"), &VividPlayer::is_overheated);
    // Presentation hook: a GDScript VFX node draws the beam from these endpoints + element (GPU
    // particles / shader). C++ carries no VFX. One emission per straight segment of the path;
    // segment 0 leaves the caster, the rest leave walls (SPELL-OPTICS). impact = false: the beam ran
    // out of range in the air.
    ADD_SIGNAL(MethodInfo("magic_beam", PropertyInfo(Variant::VECTOR3, "from"), PropertyInfo(Variant::VECTOR3, "to"), PropertyInfo(Variant::INT, "element"), PropertyInfo(Variant::INT, "segment"), PropertyInfo(Variant::BOOL, "impact")));
    ADD_SIGNAL(MethodInfo("overheated"));

    ClassDB::bind_method(D_METHOD("spawn_at_safe_height", "biome_data"), &VividPlayer::spawn_at_safe_height);
    ClassDB::bind_method(D_METHOD("update_camera", "delta"), &VividPlayer::update_camera);

    // ===== RUN LAYER (extraction) =====
    ClassDB::bind_method(D_METHOD("pickup_run_item", "item_id"), &VividPlayer::pickup_run_item);
    ClassDB::bind_method(D_METHOD("get_run_loot"), &VividPlayer::get_run_loot);
    ClassDB::bind_method(D_METHOD("get_run_loot_count"), &VividPlayer::get_run_loot_count);
    ClassDB::bind_method(D_METHOD("extract_run"), &VividPlayer::extract_run);
    ClassDB::bind_method(D_METHOD("abort_run"), &VividPlayer::abort_run);

    // Signals a future Hub connects to (player stays Hub-agnostic).
    ADD_SIGNAL(MethodInfo("run_item_picked", PropertyInfo(Variant::STRING, "item_id")));
    ADD_SIGNAL(MethodInfo("run_extracted", PropertyInfo(Variant::PACKED_STRING_ARRAY, "loot")));
    ADD_SIGNAL(MethodInfo("run_failed", PropertyInfo(Variant::PACKED_STRING_ARRAY, "loot_lost")));
    ADD_SIGNAL(MethodInfo("interacted", PropertyInfo(Variant::OBJECT, "target")));
}

void VividPlayer::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) return;

    // INPUT-ACTIONS / SETTINGS-CFG: gameplay actions + user bindings, then user control
    // settings over the inspector values (the inspector value is the default).
    vivid_input::setup();
    if (!vivid_settings::has("controls", "mouse_sensitivity")) {
        // First run: put the current values in the file so they are visible and editable.
        vivid_settings::set("controls", "mouse_sensitivity", sensitivity);
        vivid_settings::set("controls", "look_stick_speed", look_stick_speed);
        vivid_settings::save();
    }
    sensitivity = (float)vivid_settings::get("controls", "mouse_sensitivity", sensitivity);
    look_stick_speed = (float)vivid_settings::get("controls", "look_stick_speed", look_stick_speed);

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
            else VIVID_ERR("[PLAYER] missing element resource ", path);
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
            else VIVID_ERR("[PLAYER] missing filter resource ", path);
        }
    }

    add_to_group("player"); // how enemies and VFX find the player

    camera = memnew(Camera3D);
    camera->set_name("PlayerCamera");
    add_child(camera);
    camera->set_position(Vector3(0, CAMERA_EYE_HEIGHT, 0));
    // Camera Z-Far: Increase far plane to make sure terrain is visible
    camera->set_far(2000.0f);

    collision_shape = memnew(CollisionShape3D);
    add_child(collision_shape);

    // Теперь это работает, так как capsule_shape теперь Ref<>
    capsule_shape.instantiate(); 
    capsule_shape->set_radius(0.5f);
    capsule_shape->set_height(1.8f);
    collision_shape->set_shape(capsule_shape);

    // Правильный каст узла в C++
    fps_label = Object::cast_to<Label>(get_node_or_null("FPSLabel/Display"));

    // Melee hitbox: a sensor Area3D in front of the player (chest height). It only DEALS damage
    // during the active window; it monitors the enemy layer.
    hitbox = memnew(Area3D);
    hitbox->set_name("MeleeHitbox");
    hitbox->set_collision_layer(vivid_layers::NONE);      // не является телом-целью
    hitbox->set_collision_mask(vivid_layers::ENEMY); // sees enemies
    hitbox->set_monitoring(true);
    add_child(hitbox);
    hitbox->set_position(Vector3(0.0f, 1.0f, -1.2f)); // forward is -Z
    {
        Ref<BoxShape3D> box;
        box.instantiate();
        box->set_size(Vector3(1.4f, 1.4f, 1.8f));
        CollisionShape3D *cs = memnew(CollisionShape3D);
        cs->set_shape(box);
        hitbox->add_child(cs);
    }

    workbench = memnew(VividWorkbench);
    workbench->set_name("Workbench");
    add_child(workbench);

    Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
}

void VividPlayer::_input(const Ref<InputEvent> &event) {
    if (event.is_null()) return;

    namespace act = vivid_input;

    // The workbench takes over the input: the world goes on, the character stands still. The key
    // is consumed, or Tab would also move the UI focus.
    if (event->is_action_pressed(act::WORKBENCH) || (workbench->is_visible() && event->is_action_pressed(act::TOGGLE_MOUSE))) {
        buffered_command = CMD_NONE;
        workbench->toggle();
        get_viewport()->set_input_as_handled();
        return;
    }
    if (workbench->is_visible()) return;

    // A click on a released mouse takes it back; it is not an attack.
    Input *i = Input::get_singleton();
    const Ref<InputEventMouseButton> click = event;
    if (click.is_valid() && click->is_pressed() && i->get_mouse_mode() == Input::MOUSE_MODE_VISIBLE) {
        i->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
        return;
    }

    // Toggle mouse capture (Esc / Start).
    if (event->is_action_pressed(act::TOGGLE_MOUSE)) {
        i->set_mouse_mode(i->get_mouse_mode() == Input::MOUSE_MODE_CAPTURED ? 
                          Input::MOUSE_MODE_VISIBLE : Input::MOUSE_MODE_CAPTURED);
    }

    // Вращение камеры
    Ref<InputEventMouseMotion> mouse_motion = event;
    if (mouse_motion.is_valid() && Input::get_singleton()->get_mouse_mode() == Input::MOUSE_MODE_CAPTURED) {
        Vector2 delta = mouse_motion->get_relative();

        rotate_y(-delta.x * sensitivity * 0.002f);

        camera_rotation_x -= delta.y * sensitivity * 0.002f;
        camera_rotation_x = CLAMP(camera_rotation_x, -Math_PI / 2.1f, Math_PI / 2.1f);
    }

    // Edge-triggered actions (is_action_pressed without echo: one fire per press).
    if (event->is_action_pressed(act::ATTACK)) _press_command(CMD_ATTACK);
    else if (event->is_action_pressed(act::CAST)) _press_command(CMD_CAST);
    else if (event->is_action_pressed(act::INTERACT)) _try_interact();          // pick up loot / POI
    else if (event->is_action_pressed(act::CAST_WALL)) _press_command(CMD_WALL); // magic form 2
    else if (event->is_action_pressed(act::CYCLE_ELEMENT) && !elements.is_empty())
        cast_element = (cast_element + 1) % (int)elements.size();
    else if (event->is_action_pressed(act::DASH)) _press_command(CMD_DASH);      // i-frames while dashing
    else if (event->is_action_pressed(act::EXTRACT)) extract_run();             // TEMP stub (no Hub yet)
    else if (event->is_action_pressed(act::ABORT_RUN)) abort_run();             // TEMP fail-run stub
    else if (event->is_action_pressed(act::DEBUG_HUD)) show_debug_hud = !show_debug_hud;
    else if (event->is_action_pressed(act::DEBUG_TP_PLAINS)) _teleport_to_nearest_biome(0);
    else if (event->is_action_pressed(act::DEBUG_TP_HILLS)) _teleport_to_nearest_biome(1);
    else if (event->is_action_pressed(act::DEBUG_TP_MOUNTAINS)) _teleport_to_nearest_biome(2);
    else if (event->is_action_pressed(act::DEBUG_CARVE)) _debug_deform(false);  // sphere (explosion)
    else if (event->is_action_pressed(act::DEBUG_CUT)) _debug_deform(true);     // slab (blade cut)
    else if (event->is_action_pressed(act::DEBUG_TP_ORIGIN)) {
        // Teleport to world origin at a safe height.
        _ensure_terrain_manager();
        float h = 20.0f;
        if (terrain_manager && terrain_manager->get_biome_data().is_valid())
            h = terrain_manager->get_biome_data()->calculate_height(0.0f, 0.0f) + 3.0f;
        set_global_position(Vector3(0.0f, h, 0.0f));
    } else if (event->is_action_pressed(act::DEBUG_UNSTUCK)) {
        // Unstuck: pop to a safe height above current XZ.
        _ensure_terrain_manager();
        Vector3 p = get_global_position();
        if (terrain_manager && terrain_manager->get_biome_data().is_valid()) {
            float h = terrain_manager->get_biome_data()->calculate_height(p.x, p.z) + 3.0f;
            set_global_position(Vector3(p.x, h, p.z));
        }
    }
}

void VividPlayer::_physics_process(double delta) {
    if (Engine::get_singleton()->is_editor_hint()) return;

    Input* input = Input::get_singleton();
    Vector3 velocity = get_velocity();
    
    // Movement / look through gameplay actions (INPUT-ACTIONS), never ui_* or raw keys.
    namespace act = vivid_input;
    const bool busy = workbench->is_visible();
    Vector2 input_dir, look;
    if (!busy) {
        input_dir = input->get_vector(act::MOVE_LEFT, act::MOVE_RIGHT, act::MOVE_FORWARD, act::MOVE_BACK);
        look = input->get_vector(act::LOOK_LEFT, act::LOOK_RIGHT, act::LOOK_UP, act::LOOK_DOWN);
    }
    if (look.length_squared() > 0.0f) {
        rotate_y(-look.x * look_stick_speed * (float)delta);
        camera_rotation_x = CLAMP(camera_rotation_x - look.y * look_stick_speed * (float)delta,
                                  -Math_PI / 2.1f, Math_PI / 2.1f);
    }
    Vector3 direction = (get_transform().basis.xform(Vector3(input_dir.x, 0, input_dir.y))).normalized();

    // Гравитация и Прыжок
    if (!is_on_floor()) {
        velocity.y -= gravity * (float)delta;
    } else {
        if (!busy && input->is_action_just_pressed(act::JUMP)) {
            velocity.y = jump_velocity;
        } else {
            velocity.y = -0.1f; // Прижим к полу
        }
    }

    // Dash timers.
    if (dash_cd_timer > 0.0f) dash_cd_timer -= (float)delta;
    if (dash_timer > 0.0f) {
        dash_timer -= (float)delta;
        is_dashing = dash_timer > 0.0f;
    } else {
        is_dashing = false;
    }

    if (is_dashing) {
        // Dash overrides horizontal control with a fixed burst (gravity/jump still apply via velocity.y).
        velocity.x = dash_dir.x * dash_speed;
        velocity.z = dash_dir.z * dash_speed;
    } else {
        // Sprint: hold Shift for a faster ground speed (a run-pacing knob, not a new system).
        bool sprinting = input->is_action_pressed(act::SPRINT) && input_dir.length() > 0.01f;
        float move_speed = speed * (sprinting ? sprint_multiplier : 1.0f);

        // Интерполяция движения (Lerp)
        float accel = is_on_floor() ? 10.0f : 3.0f;
        velocity.x = Math::lerp(velocity.x, direction.x * move_speed, accel * (float)delta);
        velocity.z = Math::lerp(velocity.z, direction.z * move_speed, accel * (float)delta);
    }

    set_velocity(velocity);
    move_and_slide();

    _update_attack(delta);
    _update_magic(delta);
    _update_buffer(delta); // after the timers it waits for

    // Debug HUD (FPS + world/chunk/biome readout) on the existing FPSLabel/Display.
    _update_debug_hud(delta);

    update_camera(delta);
}

// ========================================================================
// DEBUG HUD + TELEPORT (extends the existing FPSLabel/Display; no new framework)
// ========================================================================


// ========================================================================
// TERRAFORM DEBUG (hotkeys G / J)
// ========================================================================

bool VividPlayer::_aim_terrain_point(Vector3 &r_point) const {
    // Ray from the camera along its forward axis. Godot cameras look down LOCAL -Z, so the
    // forward vector is the negated third basis column.
    if (camera) {
        const Transform3D cam = camera->get_global_transform();
        const Vector3 from = cam.origin;
        const Vector3 to = from - cam.basis.get_column(2) * DEBUG_DEFORM_REACH;

        if (World3D *w = get_world_3d().ptr()) {
            if (PhysicsDirectSpaceState3D *space = w->get_direct_space_state()) {
                Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(from, to);
                q->set_collision_mask(vivid_layers::TERRAIN); // ignore enemies and pickups
                TypedArray<RID> exclude;
                exclude.push_back(get_rid());
                q->set_exclude(exclude);
                Dictionary hit = space->intersect_ray(q);
                if (!hit.is_empty()) {
                    r_point = hit["position"];
                    return true;
                }
            }
        }
    }

    // Fallback: the analytic surface directly under the player. The ray misses more often than
    // it looks like it should, because generate_heightmap_collisions is off and only FULL_VOXEL
    // chunks carry a collider — aim past that ring and there is physically nothing to hit.
    if (terrain_manager && terrain_manager->get_biome_data().is_valid()) {
        const Vector3 p = get_global_position();
        r_point = Vector3(p.x, terrain_manager->get_biome_data()->calculate_height(p.x, p.z), p.z);
        return true;
    }
    return false;
}

void VividPlayer::_debug_deform(bool p_box) {
    _ensure_terrain_manager();
    if (!terrain_manager) {
        VIVID_LOG("[DEFORM] no VividTerrainManager in scene");
        return;
    }

    Vector3 point;
    if (!_aim_terrain_point(point)) {
        VIVID_LOG("[DEFORM] no aim point (no collider hit and no biome data)");
        return;
    }

    if (p_box) {
        // Blade slab, oriented to the camera: wide and tall across the view, thin along it, so
        // it reads as a cut THROUGH the rock rather than a box removed from it. Without the
        // orientation the slab would always be world-axis-aligned and could not be aimed at a
        // face, which is the whole point of the test.
        Basis basis = camera ? camera->get_global_transform().basis : get_global_transform().basis;
        terrain_manager->deform_box(point, DEBUG_SLAB_HALF_EXTENTS, basis);
        VIVID_LOG("[DEFORM] slab cut at ", point);
    } else {
        terrain_manager->deform_sphere(point, DEBUG_SPHERE_RADIUS);
        VIVID_LOG("[DEFORM] sphere carve r=", DEBUG_SPHERE_RADIUS, " at ", point);
    }
}

void VividPlayer::_ensure_terrain_manager() {
    terrain_manager = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
}

String VividPlayer::_key_label(const char *p_action) { return vivid_input::key_label(p_action); }

Ref<VividElementData> VividPlayer::get_element_data(int p_index) const {
    if (elements.is_empty()) return Ref<VividElementData>();
    const int n = (int)elements.size();
    return elements[((p_index % n) + n) % n];
}

void VividPlayer::_update_debug_hud(double delta) {
    if (!fps_label) return;
    // Building and shaping the text every tick costs more than anyone can read.
    hud_timer -= (float)delta;
    if (hud_timer > 0.0f) return;
    hud_timer = HUD_PERIOD;

    int fps = (int)Engine::get_singleton()->get_frames_per_second();
    String text = "FPS: " + String::num_int64(fps);

    if (show_debug_hud) {
        _ensure_terrain_manager();
        Vector3 p = get_global_position();
        text += "\nPos: " + String::num(p.x, 1) + ", " + String::num(p.y, 1) + ", " + String::num(p.z, 1);
        if (terrain_manager) {
            int cs = (int)terrain_manager->get_chunk_size();
            if (cs < 1) cs = 1;
            int ccx = (int)std::floor(p.x / (float)cs);
            int ccz = (int)std::floor(p.z / (float)cs);
            text += "\nChunk: (" + String::num_int64(ccx) + ", " + String::num_int64(ccz) + ")";
            Ref<VividBiomeData> biome = terrain_manager->get_biome_data();
            if (biome.is_valid()) {
                Dictionary info = biome->get_terrain_info(p.x, p.z);
                text += "\n" + String(info["biome_name"]) + " | " + String(info["region"])
                      + " | ground=" + String::num((float)info["height"], 1);
            }
        }
        const char *atk = attack_state == ATK_STARTUP ? " ATK:startup"
                        : attack_state == ATK_ACTIVE  ? " ATK:ACTIVE"
                        : attack_state == ATK_RECOVERY ? " ATK:recovery" : "";
        text += "\nHP: " + String::num((int)hp) + "/" + String::num((int)max_hp)
              + (is_dashing ? "  [DASH i-frames]" : "") + atk;
        const Ref<VividElementData> el = get_element_data(cast_element);
        text += "\nOverload: " + String::num((int)overload) + "/" + String::num((int)overload_max)
              + (overheat_timer > 0.0f ? "  [OVERHEAT]" : "")
              + "   Element: " + (el.is_valid() ? el->get_element_name() : String("-"))
              + " [" + _key_label(vivid_input::CYCLE_ELEMENT) + "]";
        text += "   Beam: " + get_scheme()->get_filter_name() + " [" + _key_label(vivid_input::WORKBENCH) + "]";
        text += "\nCarrying: " + String::num_int64(run_loot.size()) + " (run loot)";
        // Key hints follow the current bindings (INPUT-ACTIONS), not literals.
        namespace act = vivid_input;
        text += "\n[" + _key_label(act::ATTACK) + "]Attack [" + _key_label(act::CAST) + "]Beam ["
              + _key_label(act::CAST_WALL) + "]Wall [" + _key_label(act::DASH) + "]Dash ["
              + _key_label(act::SPRINT) + "]Sprint [" + _key_label(act::INTERACT) + "]Interact ["
              + _key_label(act::EXTRACT) + "]Extract [" + _key_label(act::ABORT_RUN) + "]Fail";
        text += "\n[" + _key_label(act::DEBUG_TP_PLAINS) + "]Plains [" + _key_label(act::DEBUG_TP_HILLS) + "]Hills ["
              + _key_label(act::DEBUG_TP_MOUNTAINS) + "]Mtn [" + _key_label(act::DEBUG_TP_ORIGIN) + "]Origin ["
              + _key_label(act::DEBUG_UNSTUCK) + "]Unstuck [" + _key_label(act::DEBUG_HUD) + "]HUD";
        text += "\n[" + _key_label(act::DEBUG_CARVE) + "]Carve sphere r4  [" + _key_label(act::DEBUG_CUT) + "]Blade cut 6x2x0.6";
    }

    fps_label->set_text(text);
}

void VividPlayer::_teleport_to_nearest_biome(int target_biome) {
    _ensure_terrain_manager();
    if (!terrain_manager) return;
    Ref<VividBiomeData> biome = terrain_manager->get_biome_data();
    if (biome.is_null()) return;

    int cs = (int)terrain_manager->get_chunk_size();
    if (cs < 1) cs = 1;
    Vector3 p = get_global_position();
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
                if ((int)info["biome"] == target_biome) {
                    float h = (float)info["height"];
                    set_global_position(Vector3(wx, h + 3.0f, wz));
                    return;
                }
            }
        }
    }
}

void VividPlayer::update_camera(double delta) {
    if (!camera) return;
    camera->set_rotation(Vector3(camera_rotation_x, 0, 0));

    // ===== CEILING CLEARANCE (X-ray fix) =====
    // The capsule stops at a tunnel ceiling, but the eye sits EYE_HEIGHT above the origin and
    // can end up on the far side of that ceiling — the camera is inside the rock and renders
    // the world from within it, so the player sees straight through the terrain.
    //
    // Nothing about the capsule can fix this: the eye is simply higher than the body's contact
    // point. The camera has to check its own clearance. Cast from a point safely inside the
    // capsule up to where the eye wants to be; if rock is in the way, sit just under it.
    //
    // Scales with nothing hard-coded to chunk_size — it is a property of the character, not the
    // terrain grid — but the minimum keeps the eye above the feet at any ceiling height, so a
    // crawl-space clamps instead of dropping the view into the floor.
    float target_eye = CAMERA_EYE_HEIGHT;

    if (World3D *w = get_world_3d().ptr()) {
        if (PhysicsDirectSpaceState3D *space = w->get_direct_space_state()) {
            const Vector3 base = get_global_position() + Vector3(0.0f, CAMERA_PROBE_BASE, 0.0f);
            const Vector3 top = get_global_position() + Vector3(0.0f, CAMERA_EYE_HEIGHT, 0.0f);

            Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(base, top);
            q->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::BARRIER);
            TypedArray<RID> exclude;
            exclude.push_back(get_rid());
            q->set_exclude(exclude);

            Dictionary hit = space->intersect_ray(q);
            if (!hit.is_empty()) {
                const Vector3 hp = hit["position"];
                const float clearance = hp.y - get_global_position().y - CAMERA_CEILING_MARGIN;
                target_eye = Math::max(CAMERA_MIN_EYE_HEIGHT, Math::min(CAMERA_EYE_HEIGHT, clearance));
            }
        }
    }

    // Eased, not snapped: a hard jump every time the ray flickers on a voxel edge reads as
    // camera stutter, which is worse than the brief clip it prevents.
    const float current = camera->get_position().y;
    const float t = Math::min(1.0f, (float)delta * CAMERA_CLEARANCE_SPEED);
    camera->set_position(Vector3(0.0f, current + (target_eye - current) * t, 0.0f));
}

// Геттеры и сеттеры
void VividPlayer::set_speed(float p_speed) { speed = p_speed; }
float VividPlayer::get_speed() const { return speed; }
void VividPlayer::set_jump_velocity(float p_jump_velocity) { jump_velocity = p_jump_velocity; }
float VividPlayer::get_jump_velocity() const { return jump_velocity; }
void VividPlayer::set_sensitivity(float p_sensitivity) { sensitivity = p_sensitivity; }
float VividPlayer::get_sensitivity() const { return sensitivity; }
void VividPlayer::set_gravity(float p_gravity) { gravity = p_gravity; }
float VividPlayer::get_gravity() const { return gravity; }
void VividPlayer::set_sprint_multiplier(float v) { sprint_multiplier = v < 1.0f ? 1.0f : v; }
float VividPlayer::get_sprint_multiplier() const { return sprint_multiplier; }

bool VividPlayer::start_dash() {
    if (dash_cd_timer > 0.0f || dash_timer > 0.0f) return false; // on cooldown / already dashing
    Input *input = Input::get_singleton();
    Vector2 idir = input->get_vector(vivid_input::MOVE_LEFT, vivid_input::MOVE_RIGHT,
                                     vivid_input::MOVE_FORWARD, vivid_input::MOVE_BACK);
    Vector3 d = get_transform().basis.xform(Vector3(idir.x, 0.0f, idir.y));
    if (d.length() < 0.01f) {
        d = -get_transform().basis.get_column(2); // no input → dash where we face (forward, -Z)
    }
    d.y = 0.0f;
    if (d.length() < 0.01f) return false;
    dash_dir = d.normalized();
    dash_timer = dash_time;
    dash_cd_timer = dash_cooldown;
    is_dashing = true;
    return true;
}

// ========================================================================
// INPUT BUFFER
// ========================================================================

bool VividPlayer::_try_command(int p_command) {
    switch (p_command) {
        case CMD_ATTACK: return start_attack();
        case CMD_CAST: return cast_magic();
        case CMD_WALL: return cast_wall();
        case CMD_DASH: return start_dash();
        default: return true;
    }
}

void VividPlayer::_press_command(int p_command) {
    buffered_command = _try_command(p_command) ? CMD_NONE : p_command;
    buffer_timer = INPUT_BUFFER_TIME;
}

void VividPlayer::_update_buffer(double delta) {
    if (buffered_command == CMD_NONE) return;
    buffer_timer -= (float)delta;
    if (_try_command(buffered_command) || buffer_timer <= 0.0f) buffered_command = CMD_NONE;
}

// ========================================================================
// COMBAT (primitives): one melee swing with startup → active → recovery windows.
// ========================================================================

bool VividPlayer::start_attack() {
    if (attack_state != ATK_IDLE) return false; // no cancels for now; the input buffer queues it
    attack_state = ATK_STARTUP;
    attack_timer = attack_startup;
    return true;
}

void VividPlayer::_apply_hitbox_damage() {
    if (!hitbox) return;
    TypedArray<Node3D> bodies = hitbox->get_overlapping_bodies();
    for (int i = 0; i < bodies.size(); i++) {
        Object *b = bodies[i]; // Variant → Object*
        if (!b) continue;
        uint64_t id = b->get_instance_id();
        if (attack_hits.find(id) != attack_hits.end()) continue; // once per target per swing
        if (b->has_method("take_damage")) {
            b->call("take_damage", attack_damage, this);
            attack_hits.insert(id);
        }
    }
}

void VividPlayer::_update_attack(double delta) {
    if (attack_state == ATK_IDLE) return;
    attack_timer -= (float)delta;
    switch (attack_state) {
        case ATK_STARTUP:
            if (attack_timer <= 0.0f) { attack_state = ATK_ACTIVE; attack_timer = attack_active_time; attack_hits.clear(); }
            break;
        case ATK_ACTIVE:
            _apply_hitbox_damage();
            if (attack_timer <= 0.0f) { attack_state = ATK_RECOVERY; attack_timer = attack_recovery; }
            break;
        case ATK_RECOVERY:
            if (attack_timer <= 0.0f) { attack_state = ATK_IDLE; }
            break;
        default: break;
    }
}

void VividPlayer::take_damage(float amount, Object *source) {
    (void)source;
    if (is_invulnerable()) return; // dash i-frames negate the hit
    if (amount <= 0.0f) return;
    hp -= amount;
    emit_signal("player_damaged", amount, hp);
    VIVID_LOG("[PLAYER] Took ", amount, " dmg → HP ", hp);
    if (hp <= 0.0f) _die();
}

void VividPlayer::_die() {
    // Death == failed run: run loot is lost (meta untouched). For testing we reset HP and pop to a
    // safe spot so the loop keeps going; a real death flow lands with the Hub.
    VIVID_LOG("[PLAYER] Died — failing run.");
    emit_signal("player_died");
    abort_run();
    hp = max_hp;
    attack_state = ATK_IDLE;
    buffered_command = CMD_NONE;
    _ensure_terrain_manager();
    Vector3 p = get_global_position();
    if (terrain_manager && terrain_manager->get_biome_data().is_valid()) {
        float h = terrain_manager->get_biome_data()->calculate_height(p.x, p.z) + 3.0f;
        set_global_position(Vector3(p.x, h, p.z));
    }
    set_velocity(Vector3());
}

// ========================================================================
// MAGIC (refraction): one form — a piercing light beam. Resource = a single OVERLOAD meter that
// fills per cast and vents over time; hitting the cap = a short OVERHEAT lockout (greedy-cast risk).
// No terrain edits here (that lands with the voxel-mod foundation); no VFX (GDScript draws the beam
// from the magic_beam signal endpoints).
// ========================================================================

bool VividPlayer::equip_filter(const Ref<VividSpellFilter> &p_filter) {
    if (p_filter.is_null()) return false;
    if (equipped_filters.has(p_filter)) return true;
    if (equipped_filters.size() >= scheme_capacity) return false;
    equipped_filters.push_back(p_filter);
    return true;
}

void VividPlayer::unequip_filter(const Ref<VividSpellFilter> &p_filter) {
    equipped_filters.erase(p_filter);
}

void VividPlayer::set_equipped_filters(const TypedArray<VividSpellFilter> &p_filters) {
    equipped_filters = TypedArray<VividSpellFilter>(); // not clear(): the array may be shared
    for (int64_t i = 0; i < p_filters.size(); i++) equip_filter(p_filters[i]);
}

void VividPlayer::set_scheme_capacity(int p_capacity) {
    scheme_capacity = MAX(p_capacity, 0);
    if (equipped_filters.size() > scheme_capacity) equipped_filters.resize(scheme_capacity);
}

bool VividPlayer::cast_magic() {
    if (overheat_timer > 0.0f) return false;   // overheated → locked out
    if (cast_cd_timer > 0.0f) return false;    // per-cast cadence
    if (!camera) return false;
    Ref<World3D> world = get_world_3d();
    if (world.is_null()) return false;
    PhysicsDirectSpaceState3D *space = world->get_direct_space_state();
    if (!space) return false;

    const Ref<VividSpellFilter> filter = get_scheme();

    const Basis view = camera->get_global_transform().basis;
    const Vector3 from = camera->get_global_position();
    const Ref<VividElementData> element = get_element_data(cast_element);
    int segments = 0, targets = 0;
    for (int b = 0; b < filter->get_beam_count(); b++) {
        const Vector3 dir = vivid_optics::fan(-view.get_column(2), view.get_column(1), b, filter->get_beam_count(),
                                              Math::deg_to_rad(filter->get_beam_spread()));
        const vivid_optics::Trace trace = vivid_optics::trace_beam(
                space, get_rid(), from, dir, magic_range * filter->get_range_scale(),
                magic_damage * filter->get_damage_scale(), element);
        for (const vivid_optics::Hit &h : trace.hits) {
            // Re-resolve: a target's damage handler may have freed another one.
            if (Object *target = ObjectDB::get_instance(h.target)) target->call("take_damage", h.damage, this);
        }
        for (size_t i = 0; i < trace.segments.size(); i++) {
            const vivid_optics::Segment &seg = trace.segments[i];
            // A wall may carry an element that is not in the caster's list: keep the cast's look.
            const int found = (int)elements.find(seg.element);
            emit_signal("magic_beam", seg.from, seg.to, found >= 0 ? found : cast_element, (int)i,
                        seg.end != vivid_optics::Segment::END_RANGE);
            if (seg.end == vivid_optics::Segment::END_TERRAIN) _burn_terrain(seg.to, filter->get_burn_radius());
        }
        segments += (int)trace.segments.size();
        targets += (int)trace.hits.size();
    }
    _add_overload(overload_per_cast * filter->get_overload_scale());
    VIVID_LOG("[MAGIC] ", filter->get_filter_name(), " beam: ", segments, " segment(s), ",
        targets, " hit(s). Overload ", (int)overload, "/", (int)overload_max);
    return true;
}

// "Cutting mountains" as a property of the build (SPELLCRAFT §2): the hotter the caster already is,
// the bigger the bite, up to twice the filter's radius at the cap.
void VividPlayer::_burn_terrain(const Vector3 &p_at, float p_radius) {
    if (p_radius <= 0.0f) return;
    _ensure_terrain_manager();
    if (terrain_manager) terrain_manager->deform_sphere(p_at, p_radius * (1.0f + overload / overload_max));
}

// Every cast ends here: heat, cadence, and the lockout when the cap is reached.
void VividPlayer::_add_overload(float p_cost) {
    overload += p_cost;
    cast_cd_timer = cast_cooldown;
    if (overload < overload_max) return;
    overload = overload_max;
    overheat_timer = overheat_lockout;
    emit_signal("overheated");
    VIVID_LOG("[MAGIC] OVERHEAT — locked out ", overheat_lockout, "s");
}

void VividPlayer::_update_magic(double delta) {
    if (cast_cd_timer > 0.0f) cast_cd_timer -= (float)delta;
    if (overheat_timer > 0.0f) overheat_timer -= (float)delta;
    if (overload > 0.0f) {
        overload -= overload_vent * (float)delta;
        if (overload < 0.0f) overload = 0.0f;
    }
}

// Magic form 2: conjure a short-lived wall ahead of the player (space control). Same OVERLOAD
// resource, higher cost. The wall takes the current element, which decides what it does to beams.
bool VividPlayer::cast_wall() {
    if (overheat_timer > 0.0f) return false;
    if (cast_cd_timer > 0.0f) return false;
    if (!camera) return false;
    Ref<World3D> world = get_world_3d();
    if (world.is_null()) return false;
    PhysicsDirectSpaceState3D *space = world->get_direct_space_state();
    if (!space) return false;

    Vector3 fwd = -camera->get_global_transform().basis.get_column(2);
    fwd.y = 0.0f;
    if (fwd.length() < 0.01f) return false;
    fwd = fwd.normalized();

    Vector3 base = get_global_position() + fwd * wall_distance;
    // Drop the wall onto the ground under the target point.
    Ref<PhysicsRayQueryParameters3D> gq =
        PhysicsRayQueryParameters3D::create(base + Vector3(0, 5, 0), base - Vector3(0, 30, 0));
    gq->set_collision_mask(vivid_layers::TERRAIN);
    TypedArray<RID> excl; excl.push_back(get_rid());
    gq->set_exclude(excl);
    Dictionary ghit = space->intersect_ray(gq);
    float ground_y = base.y;
    if (!ghit.is_empty()) { Vector3 gp = ghit["position"]; ground_y = gp.y; }

    SceneTree *st = Object::cast_to<SceneTree>(get_tree());
    Node *scene = st ? st->get_current_scene() : nullptr;
    if (!scene) return false;

    VividMagicWall *wall = memnew(VividMagicWall);
    wall->set_wall_size(wall_size);
    wall->set_lifetime(wall_lifetime);
    wall->set_element(get_element_data(cast_element));
    // Placed BEFORE entering the tree: a body added at the origin and moved afterwards spends a
    // physics step there and shoves whoever stands near (0, 0, 0). Thin axis blocks `fwd`.
    Transform3D xf(Basis(Vector3(0.0f, 1.0f, 0.0f), get_rotation().y),
                   Vector3(base.x, ground_y + wall_size.y * 0.5f, base.z));
    if (const Node3D *root3d = Object::cast_to<Node3D>(scene)) xf = root3d->get_global_transform().affine_inverse() * xf;
    wall->set_transform(xf);
    scene->add_child(wall);

    _add_overload(wall_overload_cost);
    VIVID_LOG("[MAGIC] Conjured wall. Overload ", (int)overload, "/", (int)overload_max);
    return true;
}

// ========================================================================
// RUN LAYER (extraction): temporary carry, extract commits, fail loses. No Hub yet — the
// extract/fail are driven by debug keys (X/Z) and emit signals a future Hub will consume.
// ========================================================================

void VividPlayer::pickup_run_item(const String &item_id) {
    run_loot.push_back(item_id);
    emit_signal("run_item_picked", item_id);
    VIVID_LOG("[RUN] Picked up '", item_id, "' — carrying ", run_loot.size());
}

void VividPlayer::extract_run() {
    // Commit: hand the run loot off (a future Hub connects to run_extracted to bank it into meta),
    // then clear the run carry. Stub: we just announce + clear; meta storage lands with the Hub.
    VIVID_LOG("[RUN] Extracted — ", run_loot.size(), " item(s) secured.");
    emit_signal("run_extracted", run_loot);
    run_loot.clear();
}

void VividPlayer::abort_run() {
    // Fail / no-extract: run loot is LOST. Meta (runes/progress) is untouched.
    VIVID_LOG("[RUN] Failed — ", run_loot.size(), " item(s) lost.");
    emit_signal("run_failed", run_loot);
    run_loot.clear();
}

// Forward interact ray from the camera. If the hit collider (or its owner) exposes
// on_player_interact(player), call it deferred; otherwise emit `interacted(target)`. Loot/POI nodes
// implement on_player_interact and call back player.pickup_run_item(...). Terrain is untouched.
void VividPlayer::_try_interact() {
    if (!camera) return;
    Ref<World3D> world = get_world_3d();
    if (world.is_null()) return;
    PhysicsDirectSpaceState3D *space = world->get_direct_space_state();
    if (!space) return;

    Vector3 from = camera->get_global_position();
    Vector3 dir = -camera->get_global_transform().basis.get_column(2); // camera forward (-Z)
    Vector3 to = from + dir * interact_range;

    Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(from, to);
    // Exclude self so we don't hit our own capsule.
    TypedArray<RID> excl;
    excl.push_back(get_rid());
    q->set_exclude(excl);

    Dictionary hit = space->intersect_ray(q);
    if (hit.is_empty()) return;

    Variant collider_var = hit["collider"];
    Object *collider = collider_var; // Variant → Object*
    if (!collider) return;

    if (collider->has_method("on_player_interact")) {
        collider->call_deferred("on_player_interact", this);
    } else {
        emit_signal("interacted", collider);
    }
}

void VividPlayer::spawn_at_safe_height(const Ref<VividBiomeData> &biome_data) {
    if (biome_data.is_null()) return;
    Vector3 pos = get_position();
    float terrain_height = biome_data->calculate_height(pos.x, pos.z);
    set_position(Vector3(pos.x, terrain_height + 2.0f, pos.z));
}

// ========================================================================
// PROFESSIONAL NOTE: Сохранение данных игрока
// FIX #17: Получаем seed от terrain_manager вместо save_system->get_current_world_seed()
// ========================================================================

void VividPlayer::save_player_data(VividTerrainManager *terrain_manager) const {
    if (!save_system) {
        VIVID_LOG("[PLAYER] Save system is null, cannot save player data");
        return;
    }
    
    if (!terrain_manager) {
        VIVID_LOG("[PLAYER] TerrainManager is null, cannot save player data");
        return;
    }
    
    if (Engine::get_singleton()->is_editor_hint()) return;
    
    // FIX #17: Получаем seed напрямую от terrain_manager
    int64_t seed = static_cast<int64_t>(terrain_manager->get_seed());
    Vector3 pos = get_global_position();
    save_system->save_player_data(seed, pos, current_spectrum);
    VIVID_LOG("[PLAYER] Data saved: pos=", pos, " spectrum=", current_spectrum, " seed=", seed);
}

// ========================================================================
// PROFESSIONAL NOTE: Загрузка данных игрока
// FIX #17: Получаем seed от terrain_manager вместо save_system->get_current_world_seed()
// ========================================================================

void VividPlayer::load_player_data(VividTerrainManager *terrain_manager) {
    if (!save_system) {
        VIVID_LOG("[PLAYER] Save system is null, cannot load player data");
        return;
    }
    
    if (!terrain_manager) {
        VIVID_LOG("[PLAYER] TerrainManager is null, cannot load player data");
        return;
    }
    
    if (Engine::get_singleton()->is_editor_hint()) return;
    
    // FIX #17: Получаем seed напрямую от terrain_manager
    int64_t seed = static_cast<int64_t>(terrain_manager->get_seed());
    Vector3 pos;
    int spectrum = 0;
    
    if (save_system->load_player_data(seed, pos, spectrum)) {
        set_global_position(pos);
        current_spectrum = spectrum;
        VIVID_LOG("[PLAYER] Data loaded: pos=", pos, " spectrum=", spectrum, " seed=", seed);
    } else {
        VIVID_LOG("[PLAYER] No saved data found, using defaults");
    }
}

// ========================================================================
// PROFESSIONAL NOTE: Установка системы сохранения
// ========================================================================

void VividPlayer::set_save_system(VividWorldSaveSystem *p_system) {
    save_system = p_system;
}

// ========================================================================
// PROFESSIONAL NOTE: Установка спектра
// ========================================================================

void VividPlayer::set_spectrum(int p_spectrum) {
    current_spectrum = p_spectrum;
}
