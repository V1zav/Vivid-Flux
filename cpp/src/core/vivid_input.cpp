#include "vivid_input.h"
#include "vivid_log.h"
#include "vivid_settings.h"

#include <godot_cpp/classes/input_event_joypad_button.hpp>
#include <godot_cpp/classes/input_event_joypad_motion.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_map.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/typed_array.hpp>

namespace godot {
namespace vivid_input {

const char *const MOVE_LEFT = "move_left";
const char *const MOVE_RIGHT = "move_right";
const char *const MOVE_FORWARD = "move_forward";
const char *const MOVE_BACK = "move_back";
const char *const LOOK_LEFT = "look_left";
const char *const LOOK_RIGHT = "look_right";
const char *const LOOK_UP = "look_up";
const char *const LOOK_DOWN = "look_down";
const char *const JUMP = "jump";
const char *const SPRINT = "sprint";
const char *const DASH = "dash";
const char *const ATTACK = "attack";
const char *const KICK = "kick";
const char *const SHOVE = "shove";
const char *const BLOCK = "block";
const char *const CAST = "cast";
const char *const CAST_WALL = "cast_wall";
const char *const PLACE_UP = "place_up";
const char *const PLACE_DOWN = "place_down";
const char *const CYCLE_ELEMENT = "cycle_element";
const char *const WORKBENCH = "workbench";
const char *const INTERACT = "interact";
const char *const EXTRACT = "extract";
const char *const ABORT_RUN = "abort_run";
const char *const TOGGLE_MOUSE = "toggle_mouse";
const char *const TOGGLE_FULLSCREEN = "toggle_fullscreen";
const char *const DEBUG_HUD = "debug_hud";
const char *const DEBUG_TP_PLAINS = "debug_tp_plains";
const char *const DEBUG_TP_HILLS = "debug_tp_hills";
const char *const DEBUG_TP_MOUNTAINS = "debug_tp_mountains";
const char *const DEBUG_TP_ORIGIN = "debug_tp_origin";
const char *const DEBUG_UNSTUCK = "debug_unstuck";
const char *const DEBUG_CARVE = "debug_carve";
const char *const DEBUG_CUT = "debug_cut";
const char *const DEBUG_FLY = "debug_fly";
const char *const FLY_DOWN = "fly_down";
const char *const DEBUG_GRAVITY = "debug_gravity";
const char *const DEBUG_WEATHER = "debug_weather";
const char *const DEBUG_FELL_FLAT = "debug_fell_flat";
const char *const DEBUG_FELL_SLANT = "debug_fell_slant";
const char *const DEBUG_REWIND = "debug_rewind";
const char *const DEBUG_DUMMY = "debug_dummy";

namespace {

// Gamepad indices follow Godot's JoyButton / JoyAxis (SDL layout): buttons 0 A, 1 B, 2 X,
// 3 Y, 4 Back, 6 Start, 7 left stick, 9/10 left/right shoulder, 14 d-pad right; axes 0/1 left stick, 2/3 right stick,
// 4/5 left/right trigger.
struct ActionDef {
    const char *const *name;
    const char *defaults;
    // The default of an older version. It stands in the settings of whoever has run that one, so a line that still
    // says it was never chosen by anybody and follows the new default (MOVED-KEYS).
    const char *was = nullptr;
};
const ActionDef ACTIONS[] = {
    { &MOVE_LEFT, "key:A, key:Left, joy_axis:0-" },
    { &MOVE_RIGHT, "key:D, key:Right, joy_axis:0+" },
    { &MOVE_FORWARD, "key:W, key:Up, joy_axis:1-" },
    { &MOVE_BACK, "key:S, key:Down, joy_axis:1+" },
    { &LOOK_LEFT, "joy_axis:2-" },
    { &LOOK_RIGHT, "joy_axis:2+" },
    { &LOOK_UP, "joy_axis:3-" },
    { &LOOK_DOWN, "joy_axis:3+" },
    { &JUMP, "key:Space, joy_button:0" },
    { &SPRINT, "key:Shift, joy_button:7" },
    { &DASH, "key:Shift, joy_button:1", "key:Q, joy_button:1" },
    { &ATTACK, "mouse:1, joy_axis:5+" },
    { &KICK, "mouse:2, joy_axis:4+" },
    { &SHOVE, "key:F, joy_button:3" },
    { &BLOCK, "key:Q, joy_button:9" },
    { &CAST, "mouse:3, key:U, joy_button:11", "mouse:2, joy_axis:4+" },
    { &CAST_WALL, "mouse:8, key:Y, joy_button:12", "key:F, joy_button:3" },
    { &PLACE_UP, "mouse:4, joy_button:10" },
    { &PLACE_DOWN, "mouse:5, joy_button:9" },
    { &CYCLE_ELEMENT, "key:C, joy_button:14" },
    { &WORKBENCH, "key:Tab, joy_button:4" },
    { &INTERACT, "key:E, joy_button:2" },
    { &EXTRACT, "key:X" },
    { &ABORT_RUN, "key:Z" },
    { &TOGGLE_MOUSE, "key:Escape, joy_button:6" },
    { &TOGGLE_FULLSCREEN, "key:F11" },
    { &DEBUG_HUD, "key:H" },
    { &DEBUG_TP_PLAINS, "key:1" },
    { &DEBUG_TP_HILLS, "key:2" },
    { &DEBUG_TP_MOUNTAINS, "key:3" },
    { &DEBUG_TP_ORIGIN, "key:0" },
    { &DEBUG_UNSTUCK, "key:T" },
    { &DEBUG_CARVE, "key:G" },
    { &DEBUG_CUT, "key:J" },
    { &DEBUG_FLY, "key:V" },
    { &FLY_DOWN, "key:Ctrl" },
    { &DEBUG_GRAVITY, "key:B" },
    { &DEBUG_WEATHER, "key:K" },
    { &DEBUG_FELL_FLAT, "key:N" },
    { &DEBUG_FELL_SLANT, "key:M" },
    { &DEBUG_REWIND, "key:R" },
    { &DEBUG_DUMMY, "key:L" },
};
constexpr int ACTION_COUNT = (int)(sizeof(ACTIONS) / sizeof(ACTIONS[0]));

// Stick/trigger threshold for every action (InputMap deadzone).
constexpr float DEADZONE = 0.3f;

bool g_setup_done = false;

bool parse_token(const String &p_token, Ref<InputEvent> &r_event) {
    const int colon = p_token.find(":");
    if (colon <= 0) return false;
    const String kind = p_token.substr(0, colon).strip_edges();
    const String value = p_token.substr(colon + 1).strip_edges();
    if (value.is_empty()) return false;

    if (kind == "key") {
        const Key k = OS::get_singleton()->find_keycode_from_string(value);
        if (k == KEY_NONE) return false;
        Ref<InputEventKey> e;
        e.instantiate();
        e->set_device(-1); // any device
        e->set_physical_keycode(k);
        r_event = e;
        return true;
    }
    if (kind == "mouse") {
        if (!value.is_valid_int() || value.to_int() < 1) return false;
        Ref<InputEventMouseButton> e;
        e.instantiate();
        e->set_device(-1);
        e->set_button_index((MouseButton)value.to_int());
        r_event = e;
        return true;
    }
    if (kind == "joy_button") {
        if (!value.is_valid_int() || value.to_int() < 0) return false;
        Ref<InputEventJoypadButton> e;
        e.instantiate();
        e->set_device(-1);
        e->set_button_index((JoyButton)value.to_int());
        r_event = e;
        return true;
    }
    if (kind == "joy_axis") {
        const String sign = value.right(1);
        const String num = value.left(value.length() - 1);
        if ((sign != "+" && sign != "-") || !num.is_valid_int() || num.to_int() < 0) return false;
        Ref<InputEventJoypadMotion> e;
        e.instantiate();
        e->set_device(-1);
        e->set_axis((JoyAxis)num.to_int());
        e->set_axis_value(sign == "+" ? 1.0f : -1.0f);
        r_event = e;
        return true;
    }
    return false;
}

} // namespace

int action_count() { return ACTION_COUNT; }

const char *action_name(int p_index) {
    return (p_index >= 0 && p_index < ACTION_COUNT) ? *ACTIONS[p_index].name : "";
}

bool parse_bindings(const String &p_text, Vector<Ref<InputEvent>> &r_events) {
    r_events.clear();
    const PackedStringArray tokens = p_text.split(",", false);
    for (int64_t i = 0; i < tokens.size(); i++) {
        const String t = tokens[i].strip_edges();
        if (t.is_empty()) continue;
        Ref<InputEvent> e;
        if (!parse_token(t, e)) {
            r_events.clear();
            return false;
        }
        r_events.push_back(e);
    }
    return true;
}

String describe(const Ref<InputEvent> &p_event) {
    if (Ref<InputEventKey> k = p_event; k.is_valid()) {
        const Key code = k->get_physical_keycode() != KEY_NONE ? k->get_physical_keycode() : k->get_keycode();
        return "key:" + OS::get_singleton()->get_keycode_string(code);
    }
    if (Ref<InputEventMouseButton> m = p_event; m.is_valid()) {
        return "mouse:" + String::num_int64((int64_t)m->get_button_index());
    }
    if (Ref<InputEventJoypadButton> b = p_event; b.is_valid()) {
        return "joy_button:" + String::num_int64((int64_t)b->get_button_index());
    }
    if (Ref<InputEventJoypadMotion> a = p_event; a.is_valid()) {
        return "joy_axis:" + String::num_int64((int64_t)a->get_axis()) + (a->get_axis_value() >= 0.0f ? "+" : "-");
    }
    return "";
}

String key_label(const StringName &p_action) {
    InputMap *map = InputMap::get_singleton();
    if (!map->has_action(p_action)) return "?";
    const TypedArray<InputEvent> events = map->action_get_events(p_action);
    for (int64_t i = 0; i < events.size(); i++) {
        const String d = describe(events[i]);
        if (d.begins_with("key:")) return d.substr(4);
        if (d == "mouse:1") return "LMB";
        if (d == "mouse:2") return "RMB";
        if (d == "mouse:3") return "MMB";
        if (d == "mouse:4") return "Wheel up";
        if (d == "mouse:5") return "Wheel down";
        if (d.begins_with("mouse:")) return "Mouse" + d.substr(6);
    }
    return "?";
}

void setup() {
    if (g_setup_done) return;
    g_setup_done = true;

    InputMap *map = InputMap::get_singleton();
    for (int i = 0; i < ACTION_COUNT; i++) {
        const StringName name = *ACTIONS[i].name;
        if (map->has_action(name)) continue; // the project defines it: its binding wins
        map->add_action(name, DEADZONE);
        Vector<Ref<InputEvent>> events;
        if (!parse_bindings(ACTIONS[i].defaults, events)) {
            VIVID_ERR("[INPUT] bad default binding for ", name, ": ", ACTIONS[i].defaults);
            continue;
        }
        for (const Ref<InputEvent> &e : events) map->action_add_event(name, e);
    }

    // User overrides.
    int overridden = 0;
    bool wrote_defaults = false;
    for (int i = 0; i < ACTION_COUNT; i++) {
        const String name = *ACTIONS[i].name;
        const bool moved = ACTIONS[i].was && String(vivid_settings::get("input", name, String())) == String(ACTIONS[i].was);
        if (moved || !vivid_settings::has("input", name)) {
            // Fill the file with the current binding so it can be edited.
            String line;
            const TypedArray<InputEvent> cur = map->action_get_events(name);
            for (int64_t j = 0; j < cur.size(); j++) {
                const String d = describe(cur[j]);
                if (d.is_empty()) continue;
                line += (line.is_empty() ? "" : ", ") + d;
            }
            vivid_settings::set("input", name, line);
            wrote_defaults = true;
            continue;
        }
        const String text = vivid_settings::get("input", name, String());
        Vector<Ref<InputEvent>> events;
        if (!parse_bindings(text, events)) {
            VIVID_WARN("[INPUT] settings: cannot parse binding for ", name, " = \"", text, "\", keeping defaults");
            continue;
        }
        map->action_erase_events(name);
        for (const Ref<InputEvent> &e : events) map->action_add_event(name, e);
        overridden++;
    }
    if (wrote_defaults) vivid_settings::save();
    VIVID_LOG("[INPUT] ", ACTION_COUNT, " actions, ", overridden, " from ", vivid_settings::get_path());
}

void reset_for_tests() { g_setup_done = false; }

} // namespace vivid_input
} // namespace godot
