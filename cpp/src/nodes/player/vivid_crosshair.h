#ifndef VIVID_CROSSHAIR_H
#define VIVID_CROSSHAIR_H

#include <godot_cpp/classes/control.hpp>

namespace godot {

// A dot in the middle of the screen in the colour of the element: faint while nothing can be cast,
// ringed while the beam would hurt somebody. It only draws; the HUD tells it the state.
class VividCrosshair : public Control {
    GDCLASS(VividCrosshair, Control)

public:
    VividCrosshair();
    void _draw() override;
    void show_state(const Color &p_tint, bool p_ready, bool p_on_target);
    bool is_on_target() const { return on_target; }
    bool is_ready_to_cast() const { return ready; }

protected:
    static void _bind_methods();

private:
    Color tint = Color(1, 1, 1);
    bool ready = true;
    bool on_target = false;
};

} // namespace godot

#endif // VIVID_CROSSHAIR_H
