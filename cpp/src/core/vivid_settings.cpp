#include "vivid_settings.h"
#include "vivid_log.h"

#include <godot_cpp/classes/config_file.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/os.hpp>

namespace godot {
namespace vivid_settings {

namespace {
// Both engine-backed: released in shutdown(), never by static destruction at DLL unload.
Ref<ConfigFile> g_cfg;
String *g_path = nullptr;
String &path_ref() {
    if (!g_path) {
        g_path = memnew(String("user://settings.cfg"));
        // Automated runs change settings; "-- settings=<path>" keeps them off the player's file.
        for (const String &arg : OS::get_singleton()->get_cmdline_user_args())
            if (arg.begins_with("settings=")) *g_path = arg.substr(9);
    }
    return *g_path;
}
} // namespace

void set_path(const String &p_path) {
    path_ref() = p_path;
    g_cfg.unref();
}

String get_path() { return path_ref(); }

void ensure_loaded() {
    if (g_cfg.is_valid()) return;
    g_cfg.instantiate();
    const Error err = g_cfg->load(path_ref());
    if (err != OK && err != ERR_FILE_NOT_FOUND) {
        VIVID_WARN("[SETTINGS] could not read ", path_ref(), " (error ", (int64_t)err, "), using defaults");
        g_cfg.instantiate(); // a half-parsed file must not leak partial values
    }
}

void reset() { g_cfg.unref(); }

void shutdown() {
    g_cfg.unref();
    if (g_path) {
        memdelete(g_path);
        g_path = nullptr;
    }
}

bool has(const String &p_section, const String &p_key) {
    ensure_loaded();
    return g_cfg->has_section_key(p_section, p_key);
}

Variant get(const String &p_section, const String &p_key, const Variant &p_default) {
    ensure_loaded();
    return g_cfg->get_value(p_section, p_key, p_default);
}

void set(const String &p_section, const String &p_key, const Variant &p_value) {
    ensure_loaded();
    g_cfg->set_value(p_section, p_key, p_value);
}

bool save() {
    ensure_loaded();
    const Error err = g_cfg->save(path_ref());
    if (err != OK) {
        VIVID_ERR("[SETTINGS] could not write ", path_ref(), " (error ", (int64_t)err, ")");
        return false;
    }
    return true;
}

} // namespace vivid_settings
} // namespace godot
