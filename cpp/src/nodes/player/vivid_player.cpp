#include "vivid_player.h"
#include "../../core/vivid_audio.h"
#include "../../core/vivid_fluid.h"
#include "../../core/vivid_physics_layers.h"
#include "data/resources/vivid_biome_data.h"
#include "../terrain/vivid_world_save_system.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../magic/vivid_workbench.h"
#include "vivid_settings_menu.h"
#include "../combat/vivid_strike.h"
#include "../enemy/vivid_enemy.h"
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>
#include "../../core/vivid_log.h"
#include "../../core/vivid_input.h"
#include "../../core/vivid_settings.h"
#include "../../core/vivid_profiler.h"

using namespace godot;

// Camera ceiling clearance. Eye height matches the value _ready() installs; the probe starts
// well inside the capsule so the ray never begins inside terrain, and the margin keeps the near
// plane out of the rock rather than exactly on it.
static const float CAMERA_EYE_HEIGHT = 1.8f;
static const float CAMERA_PROBE_BASE = 0.3f;
static const float CAMERA_CEILING_MARGIN = 0.25f;
static const float CAMERA_MIN_EYE_HEIGHT = 0.45f;
static const float CAMERA_CLEARANCE_SPEED = 12.0f;

static const float INPUT_BUFFER_TIME = 0.2f; // 12 frames at 60 (VISION §3.6: 10-15)
// The guard (COMBAT 10). Letting it go and pressing again at once leaves a narrow window, as in Sekiro.
static const float PARRY_TIME = 0.2f;   // s, the window after a fresh press
static const float PARRY_HASTY = 0.07f; // s, when it was let go less than ..
static const float PARRY_REST = 0.5f;   // .. so long ago
static const float GUARD_COS = 0.3f;    // it covers 72 degrees to each side
static const float GUARD_PACE = 0.4f;   // of the walk

VividPlayer::VividPlayer() {
    // Дефолтные настройки
    speed = 15.0f;
    sensitivity = 0.1f;
    camera_rotation_x = 0.0f;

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
    ClassDB::bind_method(D_METHOD("get_sunk"), &VividPlayer::get_sunk);
    ADD_SIGNAL(MethodInfo("footstep", PropertyInfo(Variant::VECTOR3, "position"), PropertyInfo(Variant::VECTOR3, "direction"), PropertyInfo(Variant::INT, "side")));

    ClassDB::bind_method(D_METHOD("set_sprint_multiplier", "v"), &VividPlayer::set_sprint_multiplier);
    ClassDB::bind_method(D_METHOD("get_sprint_multiplier"), &VividPlayer::get_sprint_multiplier);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "sprint_multiplier", PROPERTY_HINT_RANGE, "1.0,3.0,0.05"), "set_sprint_multiplier", "get_sprint_multiplier");

    ClassDB::bind_method(D_METHOD("start_dash"), &VividPlayer::start_dash);
    ClassDB::bind_method(D_METHOD("get_is_dashing"), &VividPlayer::get_is_dashing);
    ClassDB::bind_method(D_METHOD("get_dash_way"), &VividPlayer::get_dash_way);
    ClassDB::bind_method(D_METHOD("is_invulnerable"), &VividPlayer::is_invulnerable);

    ClassDB::bind_method(D_METHOD("start_move", "action"), &VividPlayer::start_move);
    ClassDB::bind_method(D_METHOD("get_strike_way"), &VividPlayer::get_strike_way);
    ClassDB::bind_method(D_METHOD("get_strike_step"), &VividPlayer::get_strike_step);
    ClassDB::bind_method(D_METHOD("get_strike_bend"), &VividPlayer::get_strike_bend);
    ClassDB::bind_method(D_METHOD("get_strike_time"), &VividPlayer::get_strike_time);
    ClassDB::bind_method(D_METHOD("get_attack_phase"), &VividPlayer::attack_phase);
    ClassDB::bind_method(D_METHOD("is_strike_heavy"), &VividPlayer::is_strike_heavy);
    ClassDB::bind_method(D_METHOD("holds_feet"), &VividPlayer::holds_feet);
    ClassDB::bind_method(D_METHOD("get_body_position"), &VividPlayer::get_body_position);
    ClassDB::bind_method(D_METHOD("is_guarding"), &VividPlayer::is_guarding);
    ClassDB::bind_method(D_METHOD("take_blow", "amount", "mass", "velocity", "source"), &VividPlayer::take_blow);
    BIND_ENUM_CONSTANT(BLOW_HIT);
    BIND_ENUM_CONSTANT(BLOW_DODGED);
    BIND_ENUM_CONSTANT(BLOW_BLOCKED);
    BIND_ENUM_CONSTANT(BLOW_PARRIED);
    // A blow met her: end is one of BLOW_*, push what it carried, N*s.
    ADD_SIGNAL(MethodInfo("blow_met", PropertyInfo(Variant::INT, "end"), PropertyInfo(Variant::VECTOR3, "at"), PropertyInfo(Variant::VECTOR3, "push")));
    ADD_SIGNAL(MethodInfo("dodged", PropertyInfo(Variant::INT, "direction"))); // VividMove::Direction, 0 = a duck
    ADD_SIGNAL(MethodInfo("strike_loaded", PropertyInfo(Variant::OBJECT, "move", PROPERTY_HINT_RESOURCE_TYPE, "VividMove"))); // the button is held: the wind-up grows into this
    ClassDB::bind_method(D_METHOD("take_damage", "amount", "source"), &VividPlayer::take_damage);
    ClassDB::bind_method(D_METHOD("get_hp"), &VividPlayer::get_hp);
    ClassDB::bind_method(D_METHOD("get_max_hp"), &VividPlayer::get_max_hp);
    ADD_SIGNAL(MethodInfo("player_damaged", PropertyInfo(Variant::FLOAT, "amount"), PropertyInfo(Variant::FLOAT, "hp")));
    ADD_SIGNAL(MethodInfo("player_died"));
    // The limb met somebody or a wall (push is zero then). balance: how the target stands, vivid_strike::Balance.
    ADD_SIGNAL(MethodInfo("strike_landed", PropertyInfo(Variant::OBJECT, "move", PROPERTY_HINT_RESOURCE_TYPE, "VividMove"), PropertyInfo(Variant::VECTOR3, "at"), PropertyInfo(Variant::VECTOR3, "push"), PropertyInfo(Variant::INT, "balance")));
    ADD_SIGNAL(MethodInfo("strike_started", PropertyInfo(Variant::OBJECT, "move", PROPERTY_HINT_RESOURCE_TYPE, "VividMove")));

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
    vivid_audio::setup();

    add_to_group("player"); // how enemies and VFX find the player

    camera = memnew(Camera3D);
    camera->set_name("PlayerCamera");
    add_child(camera);
    camera->set_position(Vector3(0, CAMERA_EYE_HEIGHT, 0));
    eye_height = CAMERA_EYE_HEIGHT;
    // Camera Z-Far: Increase far plane to make sure terrain is visible
    camera->set_far(2000.0f);
    apply_user_settings();
    magic.setup(camera);

    collision_shape = memnew(CollisionShape3D);
    add_child(collision_shape);

    // Теперь это работает, так как capsule_shape теперь Ref<>
    capsule_shape.instantiate(); 
    capsule_shape->set_radius(0.5f);
    capsule_shape->set_height(1.8f);
    collision_shape->set_shape(capsule_shape);

    melee.setup();

    workbench = memnew(VividWorkbench);
    workbench->set_name("Workbench");
    add_child(workbench);
    settings_menu = memnew(VividSettingsMenu);
    settings_menu->set_name("SettingsMenu");
    add_child(settings_menu);

    debug.setup();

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
        _drop_commands();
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
        _drop_commands();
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

    // PLACING: while a wall is being placed the wheel belongs to it.
    if (magic.is_aiming()) {
        const int steps = (int)event->is_action_pressed(act::PLACE_UP) - (int)event->is_action_pressed(act::PLACE_DOWN);
        if (steps != 0) {
            if (i->is_action_pressed(act::SPRINT)) magic.push_wall(steps);
            else magic.turn_wall(steps);
            return;
        }
        if (event->is_action_pressed(act::CAST) || event->is_action_pressed(act::KICK)) {
            magic.cancel_aim();
            return;
        }
        if (event->is_action_released(act::CAST_WALL)) {
            magic.end_aim();
            _press_command(CMD_WALL);
            return;
        }
    }

    // The wheel sets the flight speed.
    if (observer && click.is_valid() && click->is_pressed()) {
        const float factor = click->get_button_index() == MOUSE_BUTTON_WHEEL_UP ? 1.25f
                           : click->get_button_index() == MOUSE_BUTTON_WHEEL_DOWN ? 0.8f : 1.0f;
        observer_speed = CLAMP(observer_speed * factor, 4.0f, 200.0f);
    }

    // Edge-triggered actions (is_action_pressed without echo: one fire per press).
    if (event->is_action_pressed(act::DEBUG_FLY)) set_observer(!observer);
    else if (event->is_action_pressed(act::ATTACK)) _press_command(CMD_ATTACK);
    else if (event->is_action_pressed(act::KICK)) _press_command(CMD_KICK);
    else if (event->is_action_pressed(act::SHOVE)) _press_command(CMD_SHOVE);
    else if (event->is_action_pressed(act::BLOCK)) _press_command(CMD_BLOCK);
    else if (event->is_action_pressed(act::CAST)) _press_command(CMD_CAST);
    else if (event->is_action_pressed(act::INTERACT)) _try_interact();          // pick up loot / POI
    else if (event->is_action_pressed(act::CAST_WALL)) magic.aim_wall(); // cast on release
    else if (event->is_action_pressed(act::CYCLE_ELEMENT)) magic.cycle_element();
    else if (event->is_action_pressed(act::DASH) && !magic.is_aiming()) _press_command(CMD_DASH);      // and whoever keeps the key down goes on at a run
    else if (event->is_action_pressed(act::EXTRACT)) extract_run();             // TEMP stub (no Hub yet)
    else if (event->is_action_pressed(act::ABORT_RUN)) abort_run();             // TEMP fail-run stub
    else debug.handle_input(event);
}

void VividPlayer::_physics_process(double delta) {
    if (Engine::get_singleton()->is_editor_hint()) return;
    VIVID_PROF_SCOPE(PLAYER);

    Input* input = Input::get_singleton();
    Vector3 velocity = get_velocity();
    
    // Movement / look through gameplay actions (INPUT-ACTIONS), never ui_* or raw keys.
    namespace act = vivid_input;
    const bool busy = is_ui_open();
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
        melee.update(delta, _sole(), up, false, 0.0f); // or a strike and the overload freeze where they were
        magic.update(delta);
        _update_buffer(delta);
        debug.update(delta);
        update_camera(delta);
        return;
    }

    // GRAVITY: the pull comes from the world (Area3D zones included) and may point anywhere.
    // Motion is split along `up`, never along world Y.
    const Vector3 pull = get_gravity() * gravity_scale;
    _turn_to_gravity(pull, delta);
    Vector3 direction = (get_global_transform().basis.xform(Vector3(input_dir.x, 0, input_dir.y))).normalized();
    const VividTerrainManager *terrain = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
    // WATER: levels are heights of the world, so where the pull is turned aside there is none.
    const VividWater::State water = terrain && terrain->water && up.y > 0.7f ? terrain->water->at(get_global_position()) : VividWater::State();
    const float tall = capsule_shape->get_height(), dry = sunk;
    const Vector3 sole = get_global_position() - up * (tall * 0.5f);
    sunk = water.near ? vivid_fluid::sunk(water.level, sole.y, tall) : 0.0f;
    const bool swims = sunk > vivid_fluid::SWIMS_FROM;
    const bool grounded = !swims && (_step_over_crack(velocity.dot(up), delta) || is_on_floor());
    const bool lifted = pull.dot(up) > 0.0f; // pulled off the ground (a zone, not a jump)
    float rise = velocity.dot(up);
    Vector3 slide = velocity - up * rise;

    if (grounded || swims) air_jumps_left = air_jumps;
    if (!grounded || lifted) {
        const Vector3 dv = pull * (float)delta;
        rise += dv.dot(up);
        slide += dv - up * dv.dot(up);
    } else {
        rise = -0.1f; // Прижим к полу
    }
    if (!busy && input->is_action_just_pressed(act::JUMP) && (grounded || air_jumps_left > 0)) {
        if (!grounded && !swims) air_jumps_left--;
        rise = MAX(rise, jump_velocity * (sunk >= 1.0f ? 0.6f : 1.0f)); // from the surface one leaps out on a bank
    }
    if (sunk > 0.0f) {
        rise += vivid_fluid::lift(pull.length(), grounded ? 0.0f : sunk, vivid_fluid::BODY) * (float)delta;
        rise = vivid_fluid::drag(rise, vivid_fluid::BODY_DRAG * sunk, (float)delta);
        if (swims) {
            // Up by holding jump, down by swimming where one looks.
            const float dive = camera_rotation_x < -0.45f || sunk >= 1.0f ? -input_dir.y * std::sin(camera_rotation_x) : 0.0f;
            const float want = !busy && input->is_action_pressed(act::JUMP) ? 1.0f : dive;
            const float slow = 1.0f - std::exp(-(std::fabs(want) > 0.05f ? 4.0f : 1.6f) * (float)delta);
            if (std::fabs(want) > 0.05f && (want < 0.0f || sunk >= 1.0f)) rise = Math::lerp(rise, want * speed * vivid_fluid::SWIM_SPEED, slow);
            else rise *= 1.0f - slow; // settles at the surface instead of bobbing for ever
        }
        if (dry <= 0.0f && rise < -2.5f && terrain) terrain->water->splash(Vector3(sole.x, water.level, sole.z), MIN(3.0f, -rise / 6.0f));
        wake_timer -= (float)delta;
        const Vector3 through = velocity - water.flow;
        if (wake_timer <= 0.0f && sunk < 1.0f && swims && through.length() > 1.0f) {
            wake_timer = 0.28f;
            terrain->water->splash(Vector3(sole.x, water.level, sole.z), 0.28f);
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

    const Vector3 recoil = melee.take_recoil();
    if (!grounded) slide += recoil / BODY_MASS; // on the ground her feet take it
    const bool ducks = is_dashing && dash_dir == Vector3();
    reel *= std::exp(-vivid_strike::settle_rate(CENTRE_HEIGHT, pull.length()) * (float)delta);
    const Vector3 step = is_dashing && !ducks ? Vector3() : melee.get_way() * melee.step_speed() + reel;
    slide -= strike_step; // the walk alone
    strike_step = step;
    if (is_dashing && !ducks) {
        // Dash overrides horizontal control with a fixed burst (gravity/jump still apply via `rise`).
        slide = dash_dir * dash_speed;
    } else {
        // Sprint: hold Shift for a faster ground speed (a run-pacing knob, not a new system).
        bool sprinting = !guard_up && input->is_action_pressed(act::SPRINT) && input_dir.length() > 0.01f;
        float move_speed = speed * (sprinting ? sprint_multiplier : guard_up ? GUARD_PACE : 1.0f) * vivid_fluid::slowed(sunk);

        // Интерполяция движения (Lerp)
        float accel = grounded ? 10.0f : (swims ? 4.0f : 3.0f);
        if (melee.holds_feet()) { // a kick stands on one leg, a shove walks by itself
            move_speed = 0.0f;
            if (grounded) accel = 20.0f;
        }
        const Vector3 stream = water.flow * vivid_fluid::carried(sunk);
        slide = slide.lerp(direction * move_speed + stream, MIN(1.0f, accel * (float)delta)) + step;
    }

    if (over_crack && rise < 0.0f) rise = 0.0f;
    set_velocity(slide + up * rise);
    move_and_slide();
    if (terrain && up.y > 0.7f)
        if (const float buried = terrain->lift_out(get_global_position()); buried > 0.0f) {
            set_global_position(get_global_position() + Vector3(0, buried, 0));
            set_velocity(slide);
        }
    _update_footsteps(delta);

    melee.update(delta, _sole(), up, !busy && melee.get_move().is_valid() && input->is_action_pressed(melee.get_move()->get_action()), is_dashing ? dash_timer : 0.0f);
    magic.update(delta);
    _forget_stale();
    _update_buffer(delta); // after the timers it waits for
    _update_guard(delta);

    debug.update(delta);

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
    guard_up = false;
    if (collision_shape) collision_shape->set_disabled(p_on); // nothing bumps into an observer
}

void VividPlayer::_move_observer(const Vector2 &p_dir, double delta) {
    Vector3 way = camera->get_global_transform().basis.xform(Vector3(p_dir.x, 0, p_dir.y));
    if (!is_ui_open()) {
        const Input *input = Input::get_singleton();
        way += up * (input->get_action_strength(vivid_input::JUMP) - input->get_action_strength(vivid_input::FLY_DOWN));
        if (input->is_action_pressed(vivid_input::SPRINT)) way *= 3.0f;
    }
    set_global_position(get_global_position() + way * observer_speed * (float)delta);
}

void VividPlayer::_update_footsteps(double delta) {
    if (delta <= 0.0) return; // time stands still: get_real_velocity() is 0 / 0 and would stay in step_distance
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

bool VividPlayer::is_ui_open() const { return workbench->is_visible() || settings_menu->is_visible(); }

void VividPlayer::apply_user_settings() {
    sensitivity = (float)vivid_settings::get("controls", "mouse_sensitivity", sensitivity);
    look_stick_speed = (float)vivid_settings::get("controls", "look_stick_speed", look_stick_speed);
    invert_y = vivid_settings::get("controls", "invert_y", invert_y);
    fov = CLAMP((float)vivid_settings::get("controls", "fov", fov), 40.0f, 130.0f);
    debug.load_hud_mode();
    if (camera) camera->set_fov(fov);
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

void VividPlayer::_process(double delta) {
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

    // The release may never come (the window lost the focus): then nothing is cast.
    if (magic.is_aiming() && !Input::get_singleton()->is_action_pressed(vivid_input::CAST_WALL)) magic.cancel_aim();
    magic.update_aim(delta); // after the eye it looks from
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
    if (observer || dash_cd_timer > 0.0f || dash_timer > 0.0f) return false; // on cooldown / already dashing
    // CANCELS: out of a recovery at once. A blow of the hand that is only beginning goes along with the dodge.
    const VividMelee::Phase phase = melee.get_phase();
    if (phase == VividMelee::ACTIVE || (phase == VividMelee::STARTUP && melee.get_move()->get_plants())) return false;
    if (phase == VividMelee::RECOVERY) melee.cancel();
    const Vector2 held = Input::get_singleton()->get_vector(vivid_input::MOVE_LEFT, vivid_input::MOVE_RIGHT,
                                                            vivid_input::MOVE_FORWARD, vivid_input::MOVE_BACK);
    Vector3 d = get_global_transform().basis.xform(Vector3(held.x, 0.0f, held.y));
    d -= up * d.dot(up);
    dash_dir = d.length() < 0.01f ? Vector3() : d.normalized();
    const int way = dash_dir == Vector3() ? (int)VividMove::ANY_WAY : _direction_of(held);
    melee.leave_in(way == VividMove::FORWARD ? (int)VividMove::RUSH : way == VividMove::BACK ? (int)VividMove::SPRING
                   : way == VividMove::SIDE ? VividMove::TWIST | (held.x < 0.0f ? VividMove::LEFT_WOUND : 0) : (int)VividMove::CROUCH,
                   VividMelee::POSITION_LASTS + dash_time);
    stale = Vector2(SIGN(held.x), SIGN(held.y));
    guard_up = false;
    dash_timer = dash_time;
    dash_cd_timer = dash_cooldown;
    is_dashing = true;
    emit_signal("dodged", way);
    return true;
}

// ========================================================================
// GUARD
// ========================================================================

bool VividPlayer::_raise_guard(bool p_fresh) {
    if (guard_up || observer || is_dashing || melee.get_phase() == VividMelee::ACTIVE) return false;
    melee.cancel(); // a wind-up or a recovery
    guard_up = true;
    guard_least = PARRY_TIME;
    parry_left = !p_fresh ? 0.0f : guard_rest < PARRY_REST ? PARRY_HASTY : PARRY_TIME;
    return true;
}

void VividPlayer::_update_guard(double delta) {
    const float dt = (float)delta;
    parry_left -= dt;
    guard_least -= dt;
    guard_rest += dt;
    const bool wants = !is_ui_open() && Input::get_singleton()->is_action_pressed(vivid_input::BLOCK);
    if (guard_up) {
        if (wants || guard_least > 0.0f) return;
        guard_up = false;
        guard_rest = 0.0f;
    } else if (wants && buffered_command == CMD_NONE && melee.get_phase() != VividMelee::STARTUP) {
        _raise_guard(false); // the key stayed down through a blow or a dodge: she covers herself, but parries nothing
    }
}

int VividPlayer::take_blow(float p_amount, float p_mass, const Vector3 &p_velocity, Object *p_source) {
    const Vector3 along = p_velocity - up * p_velocity.dot(up);
    const float speed = along.length();
    const Vector3 way = speed > 0.01f ? along / speed : get_global_transform().basis.get_column(2);
    const Vector3 at = get_global_position() + up * 0.35f - way * 0.45f;
    int end = BLOW_HIT;
    if (is_invulnerable()) {
        end = BLOW_DODGED;
    } else if (guard_up && way.dot(get_global_transform().basis.get_column(2)) > GUARD_COS) { // it comes from ahead
        end = parry_left > 0.0f ? BLOW_PARRIED : BLOW_BLOCKED;
        melee.leave_in(VividMove::GUARD);
        guard_rest = PARRY_REST; // it was no hammering: the next window is a full one
        melee.sound_of_guard(end == BLOW_PARRIED, at, p_mass * speed);
    }
    if (end == BLOW_PARRIED) {
        // The hand goes from the left to the right, and so does what flew at her.
        if (VividEnemy *enemy = Object::cast_to<VividEnemy>(p_source))
            enemy->take_strike(up.cross(way) * vivid_strike::turned_aside(p_mass, speed), 0.0f, 0.0f, this);
    } else if (end == BLOW_BLOCKED) {
        reel += way * vivid_strike::caught(p_mass, speed, BODY_MASS, get_gravity().length());
    }
    emit_signal("blow_met", end, at, way * (p_mass * speed));
    if (end == BLOW_HIT || end == BLOW_BLOCKED) take_damage(end == BLOW_HIT ? p_amount : p_amount * vivid_strike::BLOCK_PASSES, p_source);
    VIVID_LOG("[PLAYER] Blow of ", p_mass * speed, " N*s: ", end == BLOW_HIT ? "hit" : end == BLOW_DODGED ? "dodged" : end == BLOW_BLOCKED ? "blocked" : "parried");
    return end;
}

// ========================================================================
// INPUT BUFFER
// ========================================================================

bool VividPlayer::_try_command(int p_command) {
    switch (p_command) {
        case CMD_ATTACK: return start_move("attack");
        case CMD_KICK: return start_move("kick");
        case CMD_SHOVE: return start_move("shove");
        case CMD_CAST: return cast_magic();
        case CMD_WALL: return cast_wall();
        case CMD_DASH: return start_dash();
        case CMD_BLOCK: return _raise_guard(true);
        default: return true;
    }
}

void VividPlayer::_drop_commands() {
    buffered_command = CMD_NONE;
    magic.cancel_aim();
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

Vector2 VividPlayer::_held_way() const {
    namespace act = vivid_input;
    return is_ui_open() ? Vector2() : Input::get_singleton()->get_vector(act::MOVE_LEFT, act::MOVE_RIGHT, act::MOVE_FORWARD, act::MOVE_BACK);
}

// Left or right goes before ahead or back.
int VividPlayer::_direction_of(const Vector2 &p_held) {
    return std::fabs(p_held.x) > 0.3f ? VividMove::SIDE : p_held.y < -0.3f ? VividMove::FORWARD : p_held.y > 0.3f ? VividMove::BACK : VividMove::ANY_WAY;
}

void VividPlayer::_forget_stale() {
    const Vector2 held = _held_way();
    const bool rests = melee.get_phase() == VividMelee::IDLE && melee.get_position() == 0;
    if (rests || SIGN(held.x) != stale.x) stale.x = 0.0f;
    if (rests || SIGN(held.y) != stale.y) stale.y = 0.0f;
}

bool VividPlayer::start_move(const StringName &p_action) {
    Input *input = Input::get_singleton();
    _forget_stale(); // the key may have come up and down again since the last tick
    Vector2 held = _held_way();
    if (stale.x != 0.0f) held.x = 0.0f;
    if (stale.y != 0.0f) held.y = 0.0f;
    VividMelee::Press press;
    press.action = p_action;
    press.direction = _direction_of(held);
    for (const Ref<VividMove> &m : melee.get_moves())
        if (!m->get_chord().is_empty() && input->is_action_pressed(m->get_chord())) press.with.push_back(m->get_chord());
    if (!melee.start(press, input->is_action_pressed(p_action), _sole(), up)) return false;
    guard_up = false;
    emit_signal("strike_started", melee.get_move());
    return true;
}

// ========================================================================
// HEALTH
// ========================================================================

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
    melee.cancel();
    guard_up = false;
    reel = Vector3();
    _drop_commands();
    const VividTerrainManager *terrain = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
    Vector3 p = get_global_position();
    if (terrain && terrain->get_biome_data().is_valid()) {
        float h = terrain->get_biome_data()->calculate_height(p.x, p.z) + 3.0f;
        set_global_position(Vector3(p.x, h, p.z));
    }
    set_velocity(Vector3());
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
