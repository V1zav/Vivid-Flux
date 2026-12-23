#include "vivid_player.h"
#include "vivid_minimap.h"
#include <godot_cpp/classes/canvas_layer.hpp>
#include "../../core/vivid_physics_layers.h"
#include "data/resources/vivid_biome_data.h"
#include "../terrain/vivid_world_save_system.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../magic/vivid_magic_wall.h"
#include "../magic/vivid_beam_optics.h"
#include "../magic/vivid_workbench.h"
#include "../world/vivid_gravity_zone.h"
#include "../world/vivid_weather.h"
#include "vivid_settings_menu.h"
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
#include "../../core/vivid_profiler.h"
#include <godot_cpp/classes/resource_loader.hpp>

using namespace godot;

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
static const float DEBUG_FELL_REACH = 300.0f;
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
    sensitivity = 0.1f;
    camera_rotation_x = 0.0f;
    fps_label = nullptr;

    set_collision_layer(vivid_layers::PLAYER);
    set_collision_mask(vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS);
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

    ClassDB::bind_method(D_METHOD("set_gravity_scale", "p_scale"), &VividPlayer::set_gravity_scale);
    ClassDB::bind_method(D_METHOD("get_gravity_scale"), &VividPlayer::get_gravity_scale);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "gravity_scale", PROPERTY_HINT_RANGE, "0.0,4.0,0.05"), "set_gravity_scale", "get_gravity_scale");
    ClassDB::bind_method(D_METHOD("set_air_jumps", "p_count"), &VividPlayer::set_air_jumps);
    ClassDB::bind_method(D_METHOD("get_air_jumps"), &VividPlayer::get_air_jumps);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "air_jumps", PROPERTY_HINT_RANGE, "0,5,1"), "set_air_jumps", "get_air_jumps");
    ClassDB::bind_method(D_METHOD("set_observer", "p_on"), &VividPlayer::set_observer);
    ClassDB::bind_method(D_METHOD("is_observer"), &VividPlayer::is_observer);
    ClassDB::bind_method(D_METHOD("set_hud_mode", "p_mode"), &VividPlayer::set_hud_mode);
    ClassDB::bind_method(D_METHOD("get_hud_mode"), &VividPlayer::get_hud_mode);
    // A foot touched the ground. `position` is the contact point, `direction` the way of travel,
    // `side` -1 left / +1 right. Emitted from walked distance until a rigged character's feet
    // emit it from the animation; a character that floats has no contact and emits nothing.
    ADD_SIGNAL(MethodInfo("footstep", PropertyInfo(Variant::VECTOR3, "position"), PropertyInfo(Variant::VECTOR3, "direction"), PropertyInfo(Variant::INT, "side")));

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
    VividSettingsMenu::apply_display(get_window());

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
    eye_height = CAMERA_EYE_HEIGHT;
    // Camera Z-Far: Increase far plane to make sure terrain is visible
    camera->set_far(2000.0f);
    apply_user_settings();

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
    settings_menu = memnew(VividSettingsMenu);
    settings_menu->set_name("SettingsMenu");
    add_child(settings_menu);

    CanvasLayer *map_layer = memnew(CanvasLayer);
    map_layer->set_name("Minimap");
    add_child(map_layer);
    minimap = memnew(VividMinimap);
    map_layer->add_child(minimap);
    minimap->set_visible(hud_mode != HUD_OFF);

    // Footprints: whatever node keeps ground traces listens to this body's feet.
    if (Object *traces = get_tree()->get_first_node_in_group("ground_traces")) connect("footstep", Callable(traces, "on_footstep"));

    // A test in the background (tools/play.sh) leaves the mouse to whoever works at the computer.
    if (!get_window()->get_flag(Window::FLAG_NO_FOCUS)) Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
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
    if (event->is_action_pressed(act::TOGGLE_FULLSCREEN)) {
        const bool on = !VividSettingsMenu::is_fullscreen(get_window());
        VividSettingsMenu::set_fullscreen(get_window(), on);
        vivid_settings::set("display", "fullscreen", on);
        vivid_settings::save();
        return;
    }
    if (event->is_action_pressed(act::TOGGLE_MOUSE)) { // Esc / Start: menu, which also frees the mouse
        buffered_command = CMD_NONE;
        settings_menu->toggle();
        get_viewport()->set_input_as_handled();
        return;
    }
    if (settings_menu->is_visible()) return;

    // A click on a released mouse takes it back; it is not an attack.
    Input *i = Input::get_singleton();
    const Ref<InputEventMouseButton> click = event;
    if (click.is_valid() && click->is_pressed() && i->get_mouse_mode() == Input::MOUSE_MODE_VISIBLE) {
        i->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
        return;
    }

    // Вращение камеры
    Ref<InputEventMouseMotion> mouse_motion = event;
    if (mouse_motion.is_valid() && Input::get_singleton()->get_mouse_mode() == Input::MOUSE_MODE_CAPTURED) {
        Vector2 delta = mouse_motion->get_relative();

        rotate_object_local(Vector3(0, 1, 0), -delta.x * sensitivity * 0.002f);

        camera_rotation_x -= delta.y * sensitivity * 0.002f * (invert_y ? -1.0f : 1.0f);
        camera_rotation_x = CLAMP(camera_rotation_x, -Math_PI / 2.1f, Math_PI / 2.1f);
    }

    // The wheel sets the flight speed.
    if (observer && click.is_valid() && click->is_pressed()) {
        const float factor = click->get_button_index() == MOUSE_BUTTON_WHEEL_UP ? 1.25f
                           : click->get_button_index() == MOUSE_BUTTON_WHEEL_DOWN ? 0.8f : 1.0f;
        observer_speed = CLAMP(observer_speed * factor, 4.0f, 200.0f);
    }

    // Edge-triggered actions (is_action_pressed without echo: one fire per press).
    if (event->is_action_pressed(act::DEBUG_FLY)) set_observer(!observer);
    else if (event->is_action_pressed(act::DEBUG_WEATHER)) _debug_next_weather();
    else if (event->is_action_pressed(act::DEBUG_GRAVITY)) _debug_gravity_zone();
    else if (event->is_action_pressed(act::ATTACK)) _press_command(CMD_ATTACK);
    else if (event->is_action_pressed(act::CAST)) _press_command(CMD_CAST);
    else if (event->is_action_pressed(act::INTERACT)) _try_interact();          // pick up loot / POI
    else if (event->is_action_pressed(act::CAST_WALL)) _press_command(CMD_WALL); // magic form 2
    else if (event->is_action_pressed(act::CYCLE_ELEMENT) && !elements.is_empty())
        cast_element = (cast_element + 1) % (int)elements.size();
    else if (event->is_action_pressed(act::DASH)) _press_command(CMD_DASH);      // i-frames while dashing
    else if (event->is_action_pressed(act::EXTRACT)) extract_run();             // TEMP stub (no Hub yet)
    else if (event->is_action_pressed(act::ABORT_RUN)) abort_run();             // TEMP fail-run stub
    else if (event->is_action_pressed(act::DEBUG_HUD)) set_hud_mode((hud_mode + 1) % HUD_MODE_COUNT);
    else if (event->is_action_pressed(act::DEBUG_TP_PLAINS)) _teleport_to_nearest_biome(0);
    else if (event->is_action_pressed(act::DEBUG_TP_HILLS)) _teleport_to_nearest_biome(1);
    else if (event->is_action_pressed(act::DEBUG_TP_MOUNTAINS)) _teleport_to_nearest_biome(2);
    else if (event->is_action_pressed(act::DEBUG_CARVE)) _debug_deform(CUT_SPHERE);
    else if (event->is_action_pressed(act::DEBUG_CUT)) _debug_deform(CUT_BLADE);
    else if (event->is_action_pressed(act::DEBUG_FELL_FLAT)) _debug_deform(CUT_FLAT);
    else if (event->is_action_pressed(act::DEBUG_FELL_SLANT)) _debug_deform(CUT_SLANT);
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
    VIVID_PROF_SCOPE(PLAYER);

    Input* input = Input::get_singleton();
    Vector3 velocity = get_velocity();
    
    // Movement / look through gameplay actions (INPUT-ACTIONS), never ui_* or raw keys.
    namespace act = vivid_input;
    const bool busy = _ui_open();
    Vector2 input_dir, look;
    if (!busy) {
        input_dir = input->get_vector(act::MOVE_LEFT, act::MOVE_RIGHT, act::MOVE_FORWARD, act::MOVE_BACK);
        look = input->get_vector(act::LOOK_LEFT, act::LOOK_RIGHT, act::LOOK_UP, act::LOOK_DOWN);
    }
    if (look.length_squared() > 0.0f) {
        rotate_object_local(Vector3(0, 1, 0), -look.x * look_stick_speed * (float)delta);
        camera_rotation_x = CLAMP(camera_rotation_x - look.y * look_stick_speed * (invert_y ? -1.0f : 1.0f) * (float)delta,
                                  -Math_PI / 2.1f, Math_PI / 2.1f);
    }
    if (observer) {
        _move_observer(input_dir, delta);
        _update_attack(delta); // or a strike and the overload freeze where they were
        _update_magic(delta);
        _update_buffer(delta);
        _update_debug_hud(delta);
        update_camera(delta);
        return;
    }

    // GRAVITY: the pull comes from the world (Area3D zones included) and may point anywhere.
    // Motion is split along `up`, never along world Y.
    const Vector3 pull = get_gravity() * gravity_scale;
    _turn_to_gravity(pull, delta);
    Vector3 direction = (get_global_transform().basis.xform(Vector3(input_dir.x, 0, input_dir.y))).normalized();
    const bool grounded = _step_over_crack(velocity.dot(up), delta) || is_on_floor();
    const bool lifted = pull.dot(up) > 0.0f; // pulled off the ground (a zone, not a jump)
    float rise = velocity.dot(up);
    Vector3 slide = velocity - up * rise;

    if (grounded) air_jumps_left = air_jumps;
    if (!grounded || lifted) {
        const Vector3 dv = pull * (float)delta;
        rise += dv.dot(up);
        slide += dv - up * dv.dot(up);
    } else {
        rise = -0.1f; // Прижим к полу
    }
    if (!busy && input->is_action_just_pressed(act::JUMP) && (grounded || air_jumps_left > 0)) {
        if (!grounded) air_jumps_left--;
        rise = MAX(rise, jump_velocity);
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
        // Dash overrides horizontal control with a fixed burst (gravity/jump still apply via `rise`).
        slide = dash_dir * dash_speed;
    } else {
        // Sprint: hold Shift for a faster ground speed (a run-pacing knob, not a new system).
        bool sprinting = input->is_action_pressed(act::SPRINT) && input_dir.length() > 0.01f;
        float move_speed = speed * (sprinting ? sprint_multiplier : 1.0f);

        // Интерполяция движения (Lerp)
        float accel = grounded ? 10.0f : 3.0f;
        slide = slide.lerp(direction * move_speed, MIN(1.0f, accel * (float)delta));
    }

    if (over_crack && rise < 0.0f) rise = 0.0f;
    set_velocity(slide + up * rise);
    move_and_slide();
    _ensure_terrain_manager();
    if (terrain_manager && up.y > 0.7f)
        if (const float buried = terrain_manager->lift_out(get_global_position()); buried > 0.0f) {
            set_global_position(get_global_position() + Vector3(0, buried, 0));
            set_velocity(slide);
        }
    _update_footsteps(delta);

    _update_attack(delta);
    _update_magic(delta);
    _update_buffer(delta); // after the timers it waits for

    // Debug HUD (FPS + world/chunk/biome readout) on the existing FPSLabel/Display.
    _update_debug_hud(delta);

    update_camera(delta);
}

// ========================================================================
// GRAVITY / OBSERVER / FOOTSTEPS
// ========================================================================

// STRIDE: a crack narrower than a stride is walked over, it does not swallow a foot-wide capsule. The
// ground is looked for under the middle; if there is none, on both sides of it.
bool VividPlayer::_step_over_crack(float p_rise, double delta) {
    over_crack = false;
    if (p_rise > 0.5f) return false; // jumps
    PhysicsDirectSpaceState3D *space = get_world_3d()->get_direct_space_state();
    const Vector3 foot = get_global_position() - up * FOOT;
    const float drop = MAX(0.0f, -p_rise) * (float)delta;
    Ref<PhysicsRayQueryParameters3D> ray;
    ray.instantiate();
    ray->set_collision_mask(get_collision_mask());
    ray->set_exclude(Array::make(get_rid()));
    const auto ground = [&](const Vector3 &p_off, float &r_height) { // against the foot
        ray->set_from(foot + p_off + up * STEP_UP);
        ray->set_to(foot + p_off - up * (0.35f + drop));
        const Dictionary hit = space->intersect_ray(ray);
        if (hit.is_empty() || Vector3(hit["normal"]).dot(up) < 0.6f) return false;
        r_height = (Vector3(hit["position"]) - foot).dot(up);
        return true;
    };
    float height = 0.0f;
    if (ground(Vector3(), height)) return false;
    const Basis turn = get_global_transform().basis;
    for (int k = 0; k < 4; k++) {
        const float a = (float)k * 0.25f * (float)Math_PI;
        const Vector3 way = turn.xform(Vector3(std::cos(a), 0, std::sin(a)));
        float far[2] = {}, high[2] = {};
        for (int side = 0; side < 2 && (side == 0 || far[0] > 0.0f); side++)
            for (float d = 0.2f; d < STRIDE && far[side] == 0.0f; d += 0.2f)
                if (ground(way * (side ? -d : d), high[side])) far[side] = d;
        if (far[0] == 0.0f || far[1] == 0.0f || far[0] + far[1] > STRIDE + 0.2f) continue;
        height = Math::lerp(high[0], high[1], far[0] / (far[0] + far[1]));
        if (height > 0.0f) set_global_position(get_global_position() + up * height);
        over_crack = height > -drop - 0.05f;
        return over_crack;
    }
    return false;
}

// The body stands up against the pull. A weak pull (weightless pocket, gentle lift) turns
// nothing: flipping the view for it would only be disorienting.
void VividPlayer::_turn_to_gravity(const Vector3 &p_pull, double delta) {
    static const float MIN_TURNING_PULL = 3.0f; // m/s²
    static const float TURN_SPEED = 6.0f;
    const float g = p_pull.length();
    if (g < MIN_TURNING_PULL) return;
    const Vector3 target = -p_pull / g;
    if (up.dot(target) > 0.99999f) return;
    const float angle = up.angle_to(target);
    Vector3 axis = up.cross(target);
    // Exactly opposite: any axis works, the body's own right keeps the view continuous.
    axis = axis.length_squared() > 1e-8f ? axis.normalized() : get_global_transform().basis.get_column(0).normalized();
    const float turn = MIN(angle, MAX(angle * TURN_SPEED, 1.0f) * (float)delta);
    const Basis rotation(axis, turn);
    up = rotation.xform(up).normalized();
    Transform3D xf = get_global_transform();
    xf.basis = (rotation * xf.basis).orthonormalized();
    set_global_transform(xf);
    set_up_direction(up);
}

void VividPlayer::set_observer(bool p_on) {
    if (observer == p_on) return;
    observer = p_on;
    set_velocity(Vector3());
    is_dashing = false;
    dash_timer = 0.0f;
    if (collision_shape) collision_shape->set_disabled(p_on); // nothing bumps into an observer
}

void VividPlayer::_move_observer(const Vector2 &p_dir, double delta) {
    Vector3 way = camera->get_global_transform().basis.xform(Vector3(p_dir.x, 0, p_dir.y));
    if (!_ui_open()) {
        const Input *input = Input::get_singleton();
        way += up * (input->get_action_strength(vivid_input::JUMP) - input->get_action_strength(vivid_input::FLY_DOWN));
        if (input->is_action_pressed(vivid_input::SPRINT)) way *= 3.0f;
    }
    set_global_position(get_global_position() + way * observer_speed * (float)delta);
}

void VividPlayer::_update_footsteps(double delta) {
    if (!(is_on_floor() || over_crack) || is_dashing) return;
    const Vector3 v = get_real_velocity();
    const float pace = v.length();
    if (pace < 0.5f) return;
    step_distance += pace * (float)delta;
    // A faster gait is a longer stride first and a higher cadence second.
    if (step_distance < CLAMP(0.7f + pace * 0.1f, 0.8f, 2.6f)) return;
    step_distance = 0.0f;
    step_side = -step_side;
    const Vector3 way = v / pace;
    const Vector3 sole = get_global_position() - up * (capsule_shape->get_height() * 0.5f);
    emit_signal("footstep", sole + way.cross(up).normalized() * (0.17f * (float)step_side), way, step_side);
}

bool VividPlayer::_ui_open() const { return workbench->is_visible() || settings_menu->is_visible(); }

void VividPlayer::apply_user_settings() {
    sensitivity = (float)vivid_settings::get("controls", "mouse_sensitivity", sensitivity);
    look_stick_speed = (float)vivid_settings::get("controls", "look_stick_speed", look_stick_speed);
    invert_y = vivid_settings::get("controls", "invert_y", invert_y);
    fov = CLAMP((float)vivid_settings::get("controls", "fov", fov), 40.0f, 130.0f);
    hud_mode = CLAMP((int)vivid_settings::get("display", "hud_mode", hud_mode), 0, HUD_MODE_COUNT - 1);
    if (camera) camera->set_fov(fov);
}

void VividPlayer::set_hud_mode(int p_mode) {
    hud_mode = CLAMP(p_mode, 0, HUD_MODE_COUNT - 1);
    hud_timer = 0.0f;
    if (minimap) minimap->set_visible(hud_mode != HUD_OFF);
    vivid_settings::set("display", "hud_mode", hud_mode);
    vivid_settings::save();
}

// A bubble that gently lifts whoever is inside, a few metres ahead.
void VividPlayer::_debug_gravity_zone() {
    Node *scene = get_tree()->get_current_scene();
    if (!scene) return;
    VividGravityZone *zone = memnew(VividGravityZone);
    zone->set_lifetime(12.0f);
    zone->set_position(get_global_position() - get_global_transform().basis.get_column(2) * 10.0f);
    scene->add_child(zone);
}

// By the clock → clear → rain → snow → by the clock.
void VividPlayer::_debug_next_weather() {
    VividWeather *weather = Object::cast_to<VividWeather>(get_tree()->get_first_node_in_group("weather"));
    if (weather) weather->force_now(weather->get_forced() + 1); // clock -> clear -> rain -> snow -> clock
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
                q->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::DEBRIS); // ignore enemies and pickups
                TypedArray<RID> exclude;
                exclude.push_back(get_rid());
                q->set_exclude(exclude);
                Dictionary hit = space->intersect_ray(q);
                // Only chunks around the player have a collider: beyond them the ray flies through
                // the near slope and may hit a farther one. The ground itself has the last word.
                Vector3 seen;
                const bool sees = terrain_manager && terrain_manager->aim_ground(from, (to - from).normalized(), DEBUG_FELL_REACH, seen);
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
    if (terrain_manager && terrain_manager->get_biome_data().is_valid()) {
        const Vector3 p = get_global_position();
        r_point = Vector3(p.x, terrain_manager->get_biome_data()->calculate_height(p.x, p.z), p.z);
        return true;
    }
    return false;
}

void VividPlayer::_debug_deform(DebugCut p_cut) {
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

    if (p_cut != CUT_SPHERE) {
        const Basis view = camera ? camera->get_global_transform().basis : get_global_transform().basis;
        const Vector3 up = get_up_direction();
        Vector3 forward = -view.get_column(2);
        forward = forward - up * forward.dot(up);
        forward = forward.length_squared() > 1e-4f ? forward.normalized() : -get_global_transform().basis.get_column(2);
        Vector3 right = forward.cross(up).normalized();
        if (p_cut == CUT_BLADE) { // straight down, away from the one who strikes
            terrain_manager->deform_blade(point + forward * (DEBUG_BLADE_HALF.x - 4.0f), DEBUG_BLADE_HALF,
                                          Basis(forward, right, forward.cross(right)), forward * DEBUG_BLADE_MOMENTUM);
        } else {
            // A wide sheet through the hill, level or tilted to one side like a sword stroke, so
            // that what is above it slides off.
            if (p_cut == CUT_SLANT) right = right.rotated(forward, Math::deg_to_rad(DEBUG_FELL_SLANT_DEG));
            // A hill bulges towards the player on both sides of the point aimed at: start before
            // it, or the flanks stay attached.
            terrain_manager->deform_blade(point + forward * (DEBUG_FELL_HALF.y - 25.0f), DEBUG_FELL_HALF,
                                          Basis(right, right.cross(forward), -forward), forward * DEBUG_FELL_MOMENTUM);
        }
        VIVID_LOG("[DEFORM] cut ", (int)p_cut, " at ", point);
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

    fps_label->set_visible(hud_mode != HUD_OFF);
    if (hud_mode == HUD_OFF) return;

    const Ref<VividElementData> el = get_element_data(cast_element);
    const String spell = (el.is_valid() ? el->get_element_name() : String("-"))
          + " [" + _key_label(vivid_input::CYCLE_ELEMENT) + "]   Beam: " + get_scheme()->get_filter_name()
          + " [" + _key_label(vivid_input::WORKBENCH) + "]";
    if (hud_mode == HUD_PLAY) {
        String text = "HP " + String::num_int64((int)hp) + "    Overload " + String::num_int64((int)overload)
              + (overheat_timer > 0.0f ? "  OVERHEAT" : "") + "\n" + spell;
        if (run_loot.size() > 0) text += "\nCarrying: " + String::num_int64(run_loot.size());
        if (observer) text += "\nObserver [" + _key_label(vivid_input::DEBUG_FLY) + "]";
        fps_label->set_text(text);
        return;
    }

    String text = "FPS: " + String::num_int64((int)Engine::get_singleton()->get_frames_per_second());
    {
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
        text += "\nOverload: " + String::num((int)overload) + "/" + String::num((int)overload_max)
              + (overheat_timer > 0.0f ? "  [OVERHEAT]" : "")
              + "   Element: " + spell;
        if (const VividWeather *weather = Object::cast_to<VividWeather>(get_tree()->get_first_node_in_group("weather")))
            text += "\nWeather: " + weather->get_kind_name() + (weather->get_forced() >= 0 ? " (forced)" : "")
                  + "  wet " + String::num(weather->get_wetness(), 1) + "  snow " + String::num(weather->get_snow_cover(), 1)
                  + "   Gravity: " + String::num(get_gravity().length(), 1);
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
        text += "\n[" + _key_label(act::DEBUG_CARVE) + "]Carve sphere r4  [" + _key_label(act::DEBUG_CUT) + "]Blade cut  [" + _key_label(act::DEBUG_FELL_FLAT) + "]Fell flat  [" + _key_label(act::DEBUG_FELL_SLANT) + "]Fell slanted";
        text += "\n[" + _key_label(act::DEBUG_FLY) + "]Observer" + (observer ? " ON, wheel = speed " + String::num(observer_speed, 0) : String(""))
              + "  [" + _key_label(act::DEBUG_GRAVITY) + "]Gravity bubble  [" + _key_label(act::DEBUG_WEATHER) + "]Weather  ["
              + _key_label(act::TOGGLE_FULLSCREEN) + "]Fullscreen  [" + _key_label(act::TOGGLE_MOUSE) + "]Settings";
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
            const Vector3 base = get_global_position() + up * CAMERA_PROBE_BASE;
            const Vector3 top = get_global_position() + up * CAMERA_EYE_HEIGHT;

            Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(base, top);
            q->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS);
            TypedArray<RID> exclude;
            exclude.push_back(get_rid());
            q->set_exclude(exclude);

            Dictionary hit = space->intersect_ray(q);
            if (!hit.is_empty() && !observer) {
                const Vector3 hp = hit["position"];
                const float clearance = (hp - get_global_position()).dot(up) - CAMERA_CEILING_MARGIN;
                target_eye = Math::max(CAMERA_MIN_EYE_HEIGHT, Math::min(CAMERA_EYE_HEIGHT, clearance));
            }
        }
    }

    // Eased, not snapped: a hard jump every time the ray flickers on a voxel edge reads as
    // camera stutter, which is worse than the brief clip it prevents.
    const float current = eye_height;
    const float t = Math::min(1.0f, (float)delta * CAMERA_CLEARANCE_SPEED);
    eye_height = current + (target_eye - current) * t;
}

void VividPlayer::_process(double) {
    if (!camera) return;
    static constexpr float JUMP_CUT = 4.0f; // metres in one tick: a teleport, not a movement
    const Engine *engine = Engine::get_singleton();
    const Transform3D xf = get_global_transform();
    if (engine->get_physics_frames() != eye_tick) {
        eye_tick = engine->get_physics_frames();
        eye_before = eye_now;
        eye_now = xf.origin;
    }
    if (eye_now.distance_to(xf.origin) > JUMP_CUT) eye_now = xf.origin;
    if (eye_before.distance_to(eye_now) > JUMP_CUT) eye_before = eye_now;
    const Vector3 shown = eye_before.lerp(eye_now, (float)engine->get_physics_interpolation_fraction());
    camera->set_rotation(Vector3(camera_rotation_x, 0, 0));
    camera->set_position(Vector3(0.0f, eye_height, 0.0f) + xf.basis.inverse().xform(shown - xf.origin));
}

// Геттеры и сеттеры
void VividPlayer::set_speed(float p_speed) { speed = p_speed; }
float VividPlayer::get_speed() const { return speed; }
void VividPlayer::set_jump_velocity(float p_jump_velocity) { jump_velocity = p_jump_velocity; }
float VividPlayer::get_jump_velocity() const { return jump_velocity; }
void VividPlayer::set_sensitivity(float p_sensitivity) { sensitivity = p_sensitivity; }
float VividPlayer::get_sensitivity() const { return sensitivity; }
void VividPlayer::set_sprint_multiplier(float v) { sprint_multiplier = v < 1.0f ? 1.0f : v; }
float VividPlayer::get_sprint_multiplier() const { return sprint_multiplier; }

bool VividPlayer::start_dash() {
    if (dash_cd_timer > 0.0f || dash_timer > 0.0f) return false; // on cooldown / already dashing
    Input *input = Input::get_singleton();
    Vector2 idir = input->get_vector(vivid_input::MOVE_LEFT, vivid_input::MOVE_RIGHT,
                                     vivid_input::MOVE_FORWARD, vivid_input::MOVE_BACK);
    Vector3 d = get_global_transform().basis.xform(Vector3(idir.x, 0.0f, idir.y));
    if (d.length() < 0.01f) {
        d = -get_global_transform().basis.get_column(2); // no input → dash where we face (forward, -Z)
    }
    d -= up * d.dot(up);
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
