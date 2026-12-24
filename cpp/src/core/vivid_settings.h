#ifndef VIVID_SETTINGS_H
#define VIVID_SETTINGS_H

// ===== USER SETTINGS (SETTINGS-CFG, 2026-12-21) =====
// One ConfigFile at user://settings.cfg, owned here, loaded once on first use. Sections:
//   [input]     action = "key:W, joy_axis:1-"   (see vivid_input.h for the binding syntax)
//   [controls]  mouse_sensitivity, look_stick_speed
//   [sound]     Master, Music, ... = 0..1 (the buses of vivid_audio.h), in_background
// Anything absent falls back to the caller's default, so an old or hand-edited file never
// breaks the game; save() writes the whole file back. Main thread only (ConfigFile is an
// engine object). Not a singleton node and not an autoload — a plain function set, because
// there is exactly one settings file and nothing to compose.

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

namespace godot {
namespace vivid_settings {

// Path of the file; tests point it elsewhere so they never touch the player's settings.
void set_path(const String &p_path);
String get_path();

// Loads the file if it has not been loaded yet (missing file = empty settings).
void ensure_loaded();
// Forget the loaded state; the next access reloads from get_path(). For tests.
void reset();

bool has(const String &p_section, const String &p_key);
Variant get(const String &p_section, const String &p_key, const Variant &p_default);
void set(const String &p_section, const String &p_key, const Variant &p_value);
// Writes the file. Returns false on I/O failure (logged).
bool save();
// Releases the ConfigFile. Called from library uninitialize: a static Ref<> destroyed at DLL
// unload would release an engine object after the engine is gone.
void shutdown();

} // namespace vivid_settings
} // namespace godot

#endif // VIVID_SETTINGS_H
