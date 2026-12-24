#ifndef VIVID_INPUT_H
#define VIVID_INPUT_H

// ===== GAMEPLAY INPUT ACTIONS (INPUT-ACTIONS, 2026-12-21) =====
// Gameplay reads ACTIONS, never keys. The action set and its default bindings live here, in
// code, so project.godot is not hand-edited for them; the editor's Input Map can still add
// or override actions (an action that already exists there is left alone).
//
// User rebinding: user://settings.cfg, section [input], one line per action:
//     dash = "key:Q, joy_button:1"
// Binding syntax (comma-separated, any mix):
//     key:<name>        physical key, Godot key name ("W", "Space", "Shift", "1")
//     mouse:<n>         mouse button index (1 = left, 2 = right, 3 = middle)
//     joy_button:<n>    gamepad button index (Godot JoyButton)
//     joy_axis:<n>+/-   gamepad axis index and direction (Godot JoyAxis)
// A line that fails to parse keeps that action's defaults (and is logged). On first run the
// file is written with the defaults, so there is something to edit.
//
// Main thread only (InputMap is an engine singleton).

#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/templates/vector.hpp>

namespace godot {
namespace vivid_input {

// Action names. Use these, not string literals, at call sites.
extern const char *const MOVE_LEFT, *const MOVE_RIGHT, *const MOVE_FORWARD, *const MOVE_BACK;
extern const char *const LOOK_LEFT, *const LOOK_RIGHT, *const LOOK_UP, *const LOOK_DOWN;
extern const char *const JUMP, *const SPRINT, *const DASH;
extern const char *const ATTACK, *const CAST, *const CAST_WALL, *const CYCLE_ELEMENT,
    *const WORKBENCH;
// A spell being placed: turn it; with SPRINT held, move it farther / nearer.
extern const char *const PLACE_UP, *const PLACE_DOWN;
extern const char *const INTERACT, *const EXTRACT, *const ABORT_RUN, *const TOGGLE_MOUSE,
    *const TOGGLE_FULLSCREEN;
// Until the controls of the moves are built (COMBAT_PLAN, stage 3): `kick` and `shove` keep their names
// free for then, or the bindings of today would stay in the settings of whoever has run this.
extern const char *const TRIAL_KICK, *const TRIAL_SHOVE, *const DEBUG_DUMMY;
extern const char *const DEBUG_HUD, *const DEBUG_TP_PLAINS, *const DEBUG_TP_HILLS,
    *const DEBUG_TP_MOUNTAINS, *const DEBUG_TP_ORIGIN, *const DEBUG_UNSTUCK,
    *const DEBUG_CARVE, *const DEBUG_CUT, *const DEBUG_FLY, *const FLY_DOWN, *const DEBUG_GRAVITY,
    *const DEBUG_WEATHER, *const DEBUG_FELL_FLAT, *const DEBUG_FELL_SLANT,
    *const DEBUG_REWIND;

// Registers every action with its default events (skipping actions the project already
// defines), then applies [input] overrides from user settings and writes the file if it had
// no [input] section yet. Idempotent: only the first call does the work.
void setup();

// Number of gameplay actions and their names, in declaration order (tests, a future UI).
int action_count();
const char *action_name(int p_index);

// Binding text <-> events. parse_bindings returns false (and leaves r_events empty) if any
// token is malformed; describe() is the inverse for one event ("" if not representable).
bool parse_bindings(const String &p_text, Vector<Ref<InputEvent>> &r_events);
String describe(const Ref<InputEvent> &p_event);
// Short label of an action's first keyboard/mouse binding for HUD hints ("Q", "LMB");
// "?" if it has none.
String key_label(const StringName &p_action);

// Forget that setup() ran (tests).
void reset_for_tests();

} // namespace vivid_input
} // namespace godot

#endif // VIVID_INPUT_H
