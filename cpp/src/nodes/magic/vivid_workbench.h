#ifndef VIVID_WORKBENCH_H
#define VIVID_WORKBENCH_H

#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/label.hpp>

#include <vector>

namespace godot {

class VividSpellcaster;

// Workbench (SPELLCRAFT §2, §5): put the beam spell together from an element and filter parts and
// see at once what comes out. Child of the VividPlayer it edits and keeps no spell state of its own:
// the scheme and its rules (capacity) belong to its VividSpellcaster. Works with mouse, keyboard and gamepad
// focus. The game is not paused while it is open.
class VividWorkbench : public CanvasLayer {
    GDCLASS(VividWorkbench, CanvasLayer)

private:
    std::vector<Button *> element_buttons, filter_buttons; // index = index in the caster's lists
    Label *parts_label = nullptr;
    Label *result_label = nullptr;
    Control *preview = nullptr;

    VividSpellcaster *_magic() const; // of the parent player
    void _build();
    void _refresh(); // scheme → widgets
    void _on_element(int p_index);
    void _on_filter(bool p_on, int p_index);
    void _draw_preview();

protected:
    static void _bind_methods();

public:
    VividWorkbench();
    void toggle(); // also releases / captures the mouse
};

} // namespace godot

#endif // VIVID_WORKBENCH_H
