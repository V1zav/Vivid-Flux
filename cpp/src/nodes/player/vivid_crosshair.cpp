#include "vivid_crosshair.h"

#include <godot_cpp/core/class_db.hpp>

using namespace godot;

VividCrosshair::VividCrosshair() {
    set_anchors_preset(PRESET_FULL_RECT);
    set_mouse_filter(MOUSE_FILTER_IGNORE);
}

void VividCrosshair::_bind_methods() {
    ClassDB::bind_method(D_METHOD("is_on_target"), &VividCrosshair::is_on_target);
    ClassDB::bind_method(D_METHOD("is_ready_to_cast"), &VividCrosshair::is_ready_to_cast);
}

void VividCrosshair::show_state(const Color &p_tint, bool p_ready, bool p_on_target) {
    if (tint == p_tint && ready == p_ready && on_target == p_on_target) return;
    tint = p_tint;
    ready = p_ready;
    on_target = p_on_target;
    queue_redraw();
}

void VividCrosshair::_draw() {
    const Vector2 middle = get_size() * 0.5f;
    const float alpha = ready ? 1.0f : 0.35f;
    const Color back(0, 0, 0, 0.55f * alpha); // reads on snow as well as in a cave
    const Color front(tint.r, tint.g, tint.b, alpha);
    draw_circle(middle, 4.0f, back);
    draw_circle(middle, 2.5f, front);
    if (!on_target) return;
    draw_arc(middle, 10.0f, 0.0f, Math_TAU, 32, back, 4.0f, true);
    draw_arc(middle, 10.0f, 0.0f, Math_TAU, 32, front, 2.0f, true);
}
