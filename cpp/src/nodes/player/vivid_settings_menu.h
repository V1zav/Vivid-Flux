#ifndef VIVID_SETTINGS_MENU_H
#define VIVID_SETTINGS_MENU_H

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/check_button.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

namespace godot {

class HBoxContainer;
class VividPlayer;

// The Esc menu: user preferences, applied at once and stored in user://settings.cfg
// (vivid_settings). Child of the VividPlayer it configures. Like the workbench it takes over the
// input but does not pause the world.
class VividSettingsMenu : public CanvasLayer {
    GDCLASS(VividSettingsMenu, CanvasLayer)

private:
    VBoxContainer *rows = nullptr;
    CheckButton *fullscreen_button = nullptr;
    OptionButton *hud_option = nullptr;

    VividPlayer *_player() const;
    void _build();
    HBoxContainer *_row(const String &p_title);
    void _add_slider(const String &p_title, const String &p_key, float p_min, float p_max, float p_step, float p_value, int p_decimals);
    CheckButton *_add_switch(const String &p_title, const String &p_key, bool p_on);
    void _on_slider(double p_value, const String &p_key, int p_decimals, Label *p_label);
    void _on_switch(bool p_on, const String &p_key);
    void _add_choice(const String &p_title, const String &p_key, const PackedStringArray &p_names, int p_selected);
    void _on_choice(int p_index, const String &p_key);
    void _on_hud(int p_mode);
    void _on_quit();

protected:
    static void _bind_methods();

public:
    VividSettingsMenu();
    void toggle(); // also releases / captures the mouse; saves on closing

    // Window mode, frame limit or vsync, anti-aliasing and upscaling from the settings file.
    // The window part is a no-op without a real window (headless).
    static void apply_display(Window *p_window);
    static void set_fullscreen(Window *p_window, bool p_on);
    static bool is_fullscreen(const Window *p_window);
    // The game runs inside the editor's Game tab: that window cannot go fullscreen.
    static bool is_embedded();
};

} // namespace godot

#endif // VIVID_SETTINGS_MENU_H
