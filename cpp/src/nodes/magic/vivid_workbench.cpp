#include "vivid_workbench.h"
#include "vivid_beam_optics.h"
#include "../player/vivid_player.h"
#include "../../core/vivid_input.h"

#include <godot_cpp/classes/center_container.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/margin_container.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividWorkbench::VividWorkbench() {
    set_layer(10); // over the HUD
    set_visible(false);
}

void VividWorkbench::_bind_methods() {
    ClassDB::bind_method(D_METHOD("toggle"), &VividWorkbench::toggle);
    ClassDB::bind_method(D_METHOD("_on_element", "p_index"), &VividWorkbench::_on_element);
    ClassDB::bind_method(D_METHOD("_on_filter", "p_on", "p_index"), &VividWorkbench::_on_filter);
    ClassDB::bind_method(D_METHOD("_draw_preview"), &VividWorkbench::_draw_preview);
}

namespace {
Button *make_toggle(const String &p_text) {
    Button *b = memnew(Button);
    b->set_toggle_mode(true);
    b->set_text(p_text);
    for (const char *state : { "font_pressed_color", "font_hover_pressed_color" })
        b->add_theme_color_override(state, Color(1.0f, 0.8f, 0.35f));
    return b;
}
} // namespace

VividSpellcaster *VividWorkbench::_magic() const {
    VividPlayer *player = Object::cast_to<VividPlayer>(get_parent());
    return player ? &player->get_magic() : nullptr;
}

void VividWorkbench::toggle() {
    if (!_magic()) return;
    if (!preview) _build();
    set_visible(!is_visible());
    Input::get_singleton()->set_mouse_mode(is_visible() ? Input::MOUSE_MODE_VISIBLE : Input::MOUSE_MODE_CAPTURED);
    if (!is_visible()) return;
    _refresh();
    if (!filter_buttons.empty()) filter_buttons[0]->grab_focus();
}

void VividWorkbench::_build() {
    const VividSpellcaster *magic = _magic();

    CenterContainer *centre = memnew(CenterContainer);
    add_child(centre);
    centre->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    PanelContainer *panel = memnew(PanelContainer);
    Ref<StyleBoxFlat> back;
    back.instantiate();
    back->set_bg_color(Color(0.05f, 0.05f, 0.08f, 0.97f)); // the HUD must not show through
    back->set_corner_radius_all(8);
    panel->add_theme_stylebox_override("panel", back);
    centre->add_child(panel);
    MarginContainer *margin = memnew(MarginContainer);
    for (const char *side : { "margin_left", "margin_top", "margin_right", "margin_bottom" })
        margin->add_theme_constant_override(side, 20);
    panel->add_child(margin);
    VBoxContainer *box = memnew(VBoxContainer);
    box->add_theme_constant_override("separation", 10);
    margin->add_child(box);

    preview = memnew(Control);
    preview->set_custom_minimum_size(Vector2(560, 150));
    preview->connect("draw", Callable(this, "_draw_preview"));
    box->add_child(preview);
    result_label = memnew(Label);
    box->add_child(result_label);

    HBoxContainer *row = memnew(HBoxContainer);
    box->add_child(row);
    const TypedArray<VividElementData> elements = magic->get_elements();
    for (int i = 0; i < elements.size(); i++) {
        const Ref<VividElementData> e = elements[i];
        Button *b = make_toggle(e.is_valid() ? e->get_element_name() : String("-"));
        b->set_h_size_flags(Control::SIZE_EXPAND_FILL);
        b->connect("pressed", Callable(this, "_on_element").bind(i));
        row->add_child(b);
        element_buttons.push_back(b);
    }

    parts_label = memnew(Label);
    box->add_child(parts_label);
    const TypedArray<VividSpellFilter> filters = magic->get_filters();
    for (int i = 0; i < filters.size(); i++) {
        const Ref<VividSpellFilter> f = filters[i];
        Button *b = make_toggle(f.is_valid() ? f->get_filter_name() + ":  " + f->describe() : String("-"));
        b->set_text_alignment(HORIZONTAL_ALIGNMENT_LEFT);
        b->connect("toggled", Callable(this, "_on_filter").bind(i));
        box->add_child(b);
        filter_buttons.push_back(b);
    }

    Label *hint = memnew(Label);
    hint->set_text("[" + vivid_input::key_label(vivid_input::WORKBENCH) + "] close. The world does not wait.");
    hint->set_modulate(Color(1, 1, 1, 0.55f));
    box->add_child(hint);
}

void VividWorkbench::_refresh() {
    const VividSpellcaster *magic = _magic();
    const int element = element_buttons.empty() ? 0 : magic->get_cast_element() % (int)element_buttons.size();
    for (int i = 0; i < (int)element_buttons.size(); i++) element_buttons[i]->set_pressed_no_signal(i == element);

    const TypedArray<VividSpellFilter> filters = magic->get_filters(), equipped = magic->get_equipped_filters();
    const bool full = equipped.size() >= magic->get_scheme_capacity();
    for (int i = 0; i < (int)filter_buttons.size(); i++) {
        const bool on = i < filters.size() && equipped.has(filters[i]);
        filter_buttons[i]->set_pressed_no_signal(on);
        filter_buttons[i]->set_disabled(full && !on);
    }
    parts_label->set_text("Filters: " + String::num_int64(equipped.size()) + " of " +
                          String::num_int64(magic->get_scheme_capacity()));

    const Ref<VividSpellFilter> s = magic->get_scheme();
    const float cost = magic->get_beam_overload() * s->get_overload_scale();
    String text = "Damage " + String::num(magic->get_beam_damage() * s->get_damage_scale(), 1);
    if (s->get_beam_count() > 1) text += " x " + String::num_int64(s->get_beam_count());
    text += "    Range " + String::num(magic->get_beam_range() * s->get_range_scale(), 0) + " m";
    text += "    Overload " + String::num(cost, 0) + " of " + String::num(magic->get_overload_max(), 0);
    if (cost >= magic->get_overload_max()) text += "  (every cast OVERHEATS)";
    result_label->set_text(text);
    preview->queue_redraw();
}

void VividWorkbench::_on_element(int p_index) {
    _magic()->set_cast_element(p_index);
    _refresh();
}

void VividWorkbench::_on_filter(bool p_on, int p_index) {
    VividSpellcaster *magic = _magic();
    const TypedArray<VividSpellFilter> filters = magic->get_filters();
    if (p_index >= filters.size()) return;
    if (p_on) magic->equip_filter(filters[p_index]);
    else magic->unequip_filter(filters[p_index]);
    _refresh();
}

// The spell seen from above, by the same fan() the cast uses: length = range, thickness = damage,
// a ring where the beam would carve the ground.
void VividWorkbench::_draw_preview() {
    const VividSpellcaster *magic = _magic();
    const Ref<VividSpellFilter> s = magic->get_scheme();
    const Ref<VividElementData> element = magic->get_element_data(magic->get_cast_element());
    const Color tint = element.is_valid() ? element->get_albedo_color() : Color(1, 1, 1);
    const Vector2 size = preview->get_size();
    const Vector2 lens(40.0f, size.y * 0.5f);
    const float reach = Math::min((size.x - 80.0f) * 0.5f * s->get_range_scale(), size.x - 80.0f);
    const float width = CLAMP(5.0f * s->get_damage_scale(), 1.5f, 12.0f);

    for (int i = 0; i < s->get_beam_count(); i++) {
        const Vector3 d = vivid_optics::fan(Vector3(0, 0, -1), Vector3(0, 1, 0), i, s->get_beam_count(),
                                            Math::deg_to_rad(s->get_beam_spread()));
        const Vector2 end = lens + Vector2(-d.z, d.x) * reach;
        preview->draw_line(lens, end, Color(tint.r, tint.g, tint.b, 0.35f), width * 3.0f, true);
        preview->draw_line(lens, end, tint.lerp(Color(1, 1, 1), 0.7f), width, true);
        if (s->get_burn_radius() > 0.0f)
            preview->draw_arc(end, 5.0f * s->get_burn_radius(), 0.0f, Math_TAU, 32, Color(1.0f, 0.55f, 0.2f), 2.0f, true);
    }
    preview->draw_circle(lens, 10.0f, tint);
}
