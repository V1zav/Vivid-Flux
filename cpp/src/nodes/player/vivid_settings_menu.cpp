#include "vivid_settings_menu.h"
#include "vivid_player.h"
#include "../../core/vivid_audio.h"
#include "../../core/vivid_input.h"
#include "../../core/vivid_settings.h"

#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/center_container.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/engine.hpp>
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
    ClassDB::bind_method(D_METHOD("_on_slider_text", "p_value", "p_decimals", "p_label"), &VividSettingsMenu::_on_slider_text);
    ClassDB::bind_method(D_METHOD("_on_control", "p_value", "p_key"), &VividSettingsMenu::_on_control);
    ClassDB::bind_method(D_METHOD("_on_volume", "p_percent", "p_bus"), &VividSettingsMenu::_on_volume);
    ClassDB::bind_method(D_METHOD("_on_background", "p_on"), &VividSettingsMenu::_on_background);
    ClassDB::bind_method(D_METHOD("_on_switch", "p_on", "p_key"), &VividSettingsMenu::_on_switch);
    ClassDB::bind_method(D_METHOD("_on_choice", "p_index", "p_key"), &VividSettingsMenu::_on_choice);
    ClassDB::bind_method(D_METHOD("_on_hud", "p_mode"), &VividSettingsMenu::_on_hud);
    ClassDB::bind_method(D_METHOD("_on_quit"), &VividSettingsMenu::_on_quit);
}

VividPlayer *VividSettingsMenu::_player() const { return Object::cast_to<VividPlayer>(get_parent()); }

// ===== Display =====

namespace {
enum AntiAliasing { AA_OFF, AA_FXAA, AA_SMAA, AA_MSAA_2X, AA_MSAA_4X, AA_TAA, AA_FSR2_NATIVE };
// The first is "as fast as it goes", the second leaves it to the screen (VSync).
constexpr int FPS_UNLIMITED = 0, FPS_VSYNC = 1;
constexpr int FPS_LIMITS[] = { 0, 0, 30, 60, 90, 120, 144, 165, 240 };
constexpr float UPSCALE[] = { 1.0f, 0.77f, 0.67f, 0.59f, 0.5f };
constexpr int SCREEN_SPACE_AA_SMAA = 2; // Godot 4.5+; the 4.3 bindings do not name it
} // namespace

bool VividSettingsMenu::is_embedded() {
    Engine *engine = Engine::get_singleton(); // 4.4+; the bindings are 4.3
    return engine->has_method("is_embedded_in_editor") && (bool)engine->call("is_embedded_in_editor");
}

bool VividSettingsMenu::is_fullscreen(const Window *p_window) {
    return p_window && (p_window->get_mode() == Window::MODE_FULLSCREEN || p_window->get_mode() == Window::MODE_EXCLUSIVE_FULLSCREEN);
}

void VividSettingsMenu::set_fullscreen(Window *p_window, bool p_on) {
    if (!p_window || DisplayServer::get_singleton()->get_name() == "headless" || is_embedded() || p_on == is_fullscreen(p_window)) return;
    p_window->set_mode(p_on ? Window::MODE_FULLSCREEN : Window::MODE_WINDOWED);
}

void VividSettingsMenu::apply_display(Window *p_window) {
    if (!p_window) return;
    const int fps = CLAMP((int)vivid_settings::get("display", "frame_limit", FPS_UNLIMITED), 0, (int)(sizeof(FPS_LIMITS) / sizeof(FPS_LIMITS[0])) - 1);
    Engine::get_singleton()->set_max_fps(FPS_LIMITS[fps]);

    const int aa = vivid_settings::get("display", "anti_aliasing", (int)AA_SMAA);
    const int up = CLAMP((int)vivid_settings::get("display", "upscaling", 0), 0, (int)(sizeof(UPSCALE) / sizeof(UPSCALE[0])) - 1);
    const bool fsr2 = up > 0 || aa == AA_FSR2_NATIVE; // carries its own temporal anti-aliasing
    p_window->set_scaling_3d_mode(fsr2 ? Viewport::SCALING_3D_MODE_FSR2 : Viewport::SCALING_3D_MODE_BILINEAR);
    p_window->set_scaling_3d_scale(UPSCALE[up]);
    p_window->set_use_taa(!fsr2 && aa == AA_TAA);
    p_window->set_msaa_3d(fsr2 ? Viewport::MSAA_DISABLED
                               : (aa == AA_MSAA_2X ? Viewport::MSAA_2X : (aa == AA_MSAA_4X ? Viewport::MSAA_4X : Viewport::MSAA_DISABLED)));
    p_window->set_screen_space_aa(fsr2 ? Viewport::SCREEN_SPACE_AA_DISABLED
                                       : (aa == AA_FXAA ? Viewport::SCREEN_SPACE_AA_FXAA
                                                        : (aa == AA_SMAA ? (Viewport::ScreenSpaceAA)SCREEN_SPACE_AA_SMAA : Viewport::SCREEN_SPACE_AA_DISABLED)));

    if (DisplayServer::get_singleton()->get_name() == "headless") return;
    set_fullscreen(p_window, vivid_settings::get("display", "fullscreen", false));
    DisplayServer::get_singleton()->window_set_vsync_mode(fps == FPS_VSYNC
            ? DisplayServer::VSYNC_ENABLED : DisplayServer::VSYNC_DISABLED);
}

// ===== Widgets =====

void VividSettingsMenu::_add_tab(const String &p_title) {
    MarginContainer *page = memnew(MarginContainer);
    page->set_name(p_title);
    for (const char *side : { "margin_left", "margin_top", "margin_right", "margin_bottom" })
        page->add_theme_constant_override(side, 16);
    rows = memnew(VBoxContainer);
    rows->add_theme_constant_override("separation", 10);
    page->add_child(rows);
    tabs->add_child(page);
}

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

HSlider *VividSettingsMenu::_add_slider(const String &p_title, float p_min, float p_max, float p_step, float p_value, int p_decimals, const Callable &p_on_change) {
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
    slider->connect("value_changed", Callable(this, "_on_slider_text").bind(p_decimals, value));
    slider->connect("value_changed", p_on_change);
    return slider;
}

void VividSettingsMenu::_add_control(const String &p_title, const String &p_key, float p_min, float p_max, float p_step, float p_value, int p_decimals) {
    _add_slider(p_title, p_min, p_max, p_step, p_value, p_decimals, Callable(this, "_on_control").bind(p_key));
}

CheckButton *VividSettingsMenu::_add_switch(const String &p_title, const String &p_key, bool p_on) {
    CheckButton *b = memnew(CheckButton);
    b->set_pressed_no_signal(p_on);
    b->connect("toggled", Callable(this, "_on_switch").bind(p_key));
    _row(p_title)->add_child(b);
    return b;
}

void VividSettingsMenu::_add_choice(const String &p_title, const String &p_key, const PackedStringArray &p_names, int p_selected) {
    OptionButton *b = memnew(OptionButton);
    for (const String &name : p_names) b->add_item(name);
    b->select(CLAMP(p_selected, 0, (int)p_names.size() - 1));
    b->connect("item_selected", Callable(this, "_on_choice").bind(p_key));
    _row(p_title)->add_child(b);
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
    VBoxContainer *all = memnew(VBoxContainer);
    all->add_theme_constant_override("separation", 14);
    margin->add_child(all);
    tabs = memnew(TabContainer);
    tabs->set_use_hidden_tabs_for_min_size(true); // the window keeps its size from page to page
    all->add_child(tabs);

    _add_tab("Controls");
    _add_control("Mouse sensitivity", "mouse_sensitivity", 0.02f, 2.0f, 0.01f, player->get_sensitivity(), 2);
    _add_control("Gamepad look speed", "look_stick_speed", 0.5f, 8.0f, 0.1f, player->get_look_stick_speed(), 1);
    _add_switch("Invert vertical look", "invert_y", player->get_invert_y());

    _add_tab("Display");
    _add_control("Field of view", "fov", 60.0f, 110.0f, 1.0f, player->get_fov(), 0);
    fullscreen_button = _add_switch("Fullscreen  [" + vivid_input::key_label(vivid_input::TOGGLE_FULLSCREEN) + "]", "fullscreen", is_fullscreen(get_window()));
    if (is_embedded()) {
        fullscreen_button->set_disabled(true);
        fullscreen_button->set_text("not in the editor's Game tab");
    }
    PackedStringArray limits;
    limits.push_back("Unlimited");
    limits.push_back("Screen (VSync)");
    for (int k = FPS_VSYNC + 1; k < (int)(sizeof(FPS_LIMITS) / sizeof(FPS_LIMITS[0])); k++) limits.push_back(String::num_int64(FPS_LIMITS[k]));
    _add_choice("Frame limit", "frame_limit", limits, vivid_settings::get("display", "frame_limit", FPS_UNLIMITED));
    _add_choice("Anti-aliasing", "anti_aliasing", PackedStringArray({ "Off", "FXAA", "SMAA", "MSAA 2x", "MSAA 4x", "TAA", "FSR 2 native" }),
                vivid_settings::get("display", "anti_aliasing", (int)AA_SMAA));
    _add_choice("Upscaling (FSR 2)", "upscaling", PackedStringArray({ "Off", "Ultra quality", "Quality", "Balanced", "Performance" }),
                vivid_settings::get("display", "upscaling", 0));

    hud_option = memnew(OptionButton);
    for (const char *name : { "Play", "Debug", "Hidden" }) hud_option->add_item(name);
    hud_option->connect("item_selected", Callable(this, "_on_hud"));
    _row("HUD  [" + vivid_input::key_label(vivid_input::DEBUG_HUD) + "]")->add_child(hud_option);

    _add_tab("Sound");
    for (int i = 0; i < vivid_audio::CHANNEL_COUNT; i++) {
        const vivid_audio::Channel &c = vivid_audio::CHANNELS[i];
        if (c.title) _add_slider(c.title, 0.0f, 100.0f, 1.0f, 100.0f * vivid_audio::get_volume(c.bus), 0, Callable(this, "_on_volume").bind(String(c.bus)))->set_name(c.bus);
    }
    CheckButton *background = memnew(CheckButton);
    background->set_pressed_no_signal(vivid_audio::plays_in_background());
    background->connect("toggled", Callable(this, "_on_background"));
    _row("Play in the background")->add_child(background);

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
    all->add_child(end);
}

void VividSettingsMenu::toggle() {
    if (!_player()) return;
    if (!tabs) _build();
    set_visible(!is_visible());
    Input::get_singleton()->set_mouse_mode(is_visible() ? Input::MOUSE_MODE_VISIBLE : Input::MOUSE_MODE_CAPTURED);
    if (!is_visible()) {
        vivid_settings::save();
        return;
    }
    // Both can also change by key while the menu is closed.
    fullscreen_button->set_pressed_no_signal(is_fullscreen(get_window()));
    hud_option->select(_player()->get_hud_mode());
}

void VividSettingsMenu::_on_slider_text(double p_value, int p_decimals, Label *p_label) { p_label->set_text(String::num(p_value, p_decimals)); }

void VividSettingsMenu::_on_control(double p_value, const String &p_key) {
    vivid_settings::set("controls", p_key, p_value);
    _player()->apply_user_settings();
}

void VividSettingsMenu::_on_volume(double p_percent, const String &p_bus) { vivid_audio::set_volume(p_bus.utf8().get_data(), (float)p_percent / 100.0f); }

void VividSettingsMenu::_on_background(bool p_on) { vivid_settings::set("sound", "in_background", p_on); }

void VividSettingsMenu::_notification(int p_what) {
    if (p_what == NOTIFICATION_APPLICATION_FOCUS_IN) vivid_audio::set_focused(true);
    if (p_what == NOTIFICATION_APPLICATION_FOCUS_OUT) vivid_audio::set_focused(false);
}

void VividSettingsMenu::_on_switch(bool p_on, const String &p_key) {
    if (p_key == "invert_y") {
        vivid_settings::set("controls", p_key, p_on);
        _player()->apply_user_settings();
        return;
    }
    vivid_settings::set("display", p_key, p_on);
    apply_display(get_window());
}

void VividSettingsMenu::_on_choice(int p_index, const String &p_key) {
    vivid_settings::set("display", p_key, p_index);
    apply_display(get_window());
}

void VividSettingsMenu::_on_hud(int p_mode) { _player()->set_hud_mode(p_mode); }

void VividSettingsMenu::_on_quit() {
    vivid_settings::save();
    // The same road as the window's close button: terrain drains its workers on this notification.
    get_tree()->get_root()->propagate_notification(NOTIFICATION_WM_CLOSE_REQUEST);
    get_tree()->quit();
}
