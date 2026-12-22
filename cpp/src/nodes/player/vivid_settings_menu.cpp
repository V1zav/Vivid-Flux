#include "vivid_settings_menu.h"
#include "vivid_player.h"
#include "../../core/vivid_input.h"
#include "../../core/vivid_settings.h"

#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/center_container.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/h_slider.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/margin_container.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividSettingsMenu::VividSettingsMenu() {
    set_layer(20); // over the workbench
    set_visible(false);
}

void VividSettingsMenu::_bind_methods() {
    ClassDB::bind_method(D_METHOD("toggle"), &VividSettingsMenu::toggle);
    ClassDB::bind_method(D_METHOD("_on_slider", "p_value", "p_key", "p_decimals", "p_label"), &VividSettingsMenu::_on_slider);
    ClassDB::bind_method(D_METHOD("_on_switch", "p_on", "p_key"), &VividSettingsMenu::_on_switch);
    ClassDB::bind_method(D_METHOD("_on_hud", "p_mode"), &VividSettingsMenu::_on_hud);
    ClassDB::bind_method(D_METHOD("_on_quit"), &VividSettingsMenu::_on_quit);
}

VividPlayer *VividSettingsMenu::_player() const { return Object::cast_to<VividPlayer>(get_parent()); }

// ===== Display =====

bool VividSettingsMenu::is_fullscreen() {
    const DisplayServer::WindowMode mode = DisplayServer::get_singleton()->window_get_mode();
    return mode == DisplayServer::WINDOW_MODE_FULLSCREEN || mode == DisplayServer::WINDOW_MODE_EXCLUSIVE_FULLSCREEN;
}

void VividSettingsMenu::set_fullscreen(bool p_on) {
    if (DisplayServer::get_singleton()->get_name() == "headless" || p_on == is_fullscreen()) return;
    DisplayServer::get_singleton()->window_set_mode(p_on ? DisplayServer::WINDOW_MODE_FULLSCREEN : DisplayServer::WINDOW_MODE_WINDOWED);
}

void VividSettingsMenu::apply_display() {
    if (DisplayServer::get_singleton()->get_name() == "headless") return;
    set_fullscreen(vivid_settings::get("display", "fullscreen", false));
    DisplayServer::get_singleton()->window_set_vsync_mode((bool)vivid_settings::get("display", "vsync", true)
            ? DisplayServer::VSYNC_ENABLED : DisplayServer::VSYNC_DISABLED);
}

// ===== Widgets =====

HBoxContainer *VividSettingsMenu::_row(const String &p_title) {
    HBoxContainer *row = memnew(HBoxContainer);
    row->add_theme_constant_override("separation", 16);
    Label *title = memnew(Label);
    title->set_text(p_title);
    title->set_custom_minimum_size(Vector2(230, 0));
    row->add_child(title);
    rows->add_child(row);
    return row;
}

void VividSettingsMenu::_add_slider(const String &p_title, const String &p_key, float p_min, float p_max, float p_step, float p_value, int p_decimals) {
    HBoxContainer *row = _row(p_title);
    HSlider *slider = memnew(HSlider);
    slider->set_min(p_min);
    slider->set_max(p_max);
    slider->set_step(p_step);
    slider->set_value(p_value);
    slider->set_custom_minimum_size(Vector2(260, 24));
    slider->set_v_size_flags(Control::SIZE_SHRINK_CENTER);
    row->add_child(slider);
    Label *value = memnew(Label);
    value->set_text(String::num(p_value, p_decimals));
    value->set_custom_minimum_size(Vector2(50, 0));
    row->add_child(value);
    slider->connect("value_changed", Callable(this, "_on_slider").bind(p_key, p_decimals, value));
}

CheckButton *VividSettingsMenu::_add_switch(const String &p_title, const String &p_key, bool p_on) {
    CheckButton *b = memnew(CheckButton);
    b->set_pressed_no_signal(p_on);
    b->connect("toggled", Callable(this, "_on_switch").bind(p_key));
    _row(p_title)->add_child(b);
    return b;
}

void VividSettingsMenu::_build() {
    VividPlayer *player = _player();
    CenterContainer *centre = memnew(CenterContainer);
    add_child(centre);
    centre->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    PanelContainer *panel = memnew(PanelContainer);
    Ref<StyleBoxFlat> back;
    back.instantiate();
    back->set_bg_color(Color(0.05f, 0.05f, 0.08f, 0.97f));
    back->set_corner_radius_all(8);
    panel->add_theme_stylebox_override("panel", back);
    centre->add_child(panel);
    MarginContainer *margin = memnew(MarginContainer);
    for (const char *side : { "margin_left", "margin_top", "margin_right", "margin_bottom" })
        margin->add_theme_constant_override(side, 24);
    panel->add_child(margin);
    rows = memnew(VBoxContainer);
    rows->add_theme_constant_override("separation", 10);
    margin->add_child(rows);

    _add_slider("Mouse sensitivity", "mouse_sensitivity", 0.02f, 2.0f, 0.01f, player->get_sensitivity(), 2);
    _add_slider("Gamepad look speed", "look_stick_speed", 0.5f, 8.0f, 0.1f, player->get_look_stick_speed(), 1);
    _add_switch("Invert vertical look", "invert_y", player->get_invert_y());
    _add_slider("Field of view", "fov", 60.0f, 110.0f, 1.0f, player->get_fov(), 0);
    fullscreen_button = _add_switch("Fullscreen  [" + vivid_input::key_label(vivid_input::TOGGLE_FULLSCREEN) + "]", "fullscreen", is_fullscreen());
    _add_switch("VSync", "vsync", vivid_settings::get("display", "vsync", true));

    hud_option = memnew(OptionButton);
    for (const char *name : { "Play", "Debug", "Hidden" }) hud_option->add_item(name);
    hud_option->connect("item_selected", Callable(this, "_on_hud"));
    _row("HUD  [" + vivid_input::key_label(vivid_input::DEBUG_HUD) + "]")->add_child(hud_option);

    HBoxContainer *end = memnew(HBoxContainer);
    end->add_theme_constant_override("separation", 12);
    Button *resume = memnew(Button);
    resume->set_text("Back to the game");
    resume->set_name("Resume");
    resume->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    resume->connect("pressed", Callable(this, "toggle"));
    end->add_child(resume);
    Button *quit = memnew(Button);
    quit->set_text("Quit");
    quit->connect("pressed", Callable(this, "_on_quit"));
    end->add_child(quit);
    rows->add_child(end);
}

void VividSettingsMenu::toggle() {
    if (!_player()) return;
    if (!rows) _build();
    set_visible(!is_visible());
    Input::get_singleton()->set_mouse_mode(is_visible() ? Input::MOUSE_MODE_VISIBLE : Input::MOUSE_MODE_CAPTURED);
    if (!is_visible()) {
        vivid_settings::save();
        return;
    }
    // Both can also change by key while the menu is closed.
    fullscreen_button->set_pressed_no_signal(is_fullscreen());
    hud_option->select(_player()->get_hud_mode());
}

void VividSettingsMenu::_on_slider(double p_value, const String &p_key, int p_decimals, Label *p_label) {
    vivid_settings::set("controls", p_key, p_value);
    p_label->set_text(String::num(p_value, p_decimals));
    _player()->apply_user_settings();
}

void VividSettingsMenu::_on_switch(bool p_on, const String &p_key) {
    if (p_key == "invert_y") {
        vivid_settings::set("controls", p_key, p_on);
        _player()->apply_user_settings();
        return;
    }
    vivid_settings::set("display", p_key, p_on);
    apply_display();
}

void VividSettingsMenu::_on_hud(int p_mode) { _player()->set_hud_mode(p_mode); }

void VividSettingsMenu::_on_quit() {
    vivid_settings::save();
    // The same road as the window's close button: terrain drains its workers on this notification.
    get_tree()->get_root()->propagate_notification(NOTIFICATION_WM_CLOSE_REQUEST);
    get_tree()->quit();
}
