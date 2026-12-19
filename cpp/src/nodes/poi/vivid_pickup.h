#ifndef VIVID_PICKUP_H
#define VIVID_PICKUP_H

#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/variant/string.hpp>

namespace godot {

// VividPickup — a run-loot pickup in an Arca. Interact-driven (the player's interact ray calls
// on_player_interact): it hands its item_id to the player's RUN inventory and (optionally) frees
// itself. Presentation (mesh/VFX) is added in the scene/GDScript; this class is only the logic.
// Gameplay logic in C++ per the tech-course; no dependency on terrain internals.
class VividPickup : public StaticBody3D {
    GDCLASS(VividPickup, StaticBody3D)

private:
    String item_id = "rune_ember";   // what lands in the player's run loot (string id for now)
    bool consume_on_pickup = true;    // free the node after a successful pickup

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividPickup();
    ~VividPickup();

    void set_item_id(const String &p_id) { item_id = p_id; }
    String get_item_id() const { return item_id; }
    void set_consume_on_pickup(bool p_v) { consume_on_pickup = p_v; }
    bool get_consume_on_pickup() const { return consume_on_pickup; }

    // Called by VividPlayer::_try_interact() on the collider it hits.
    void on_player_interact(Object *player);
};

} // namespace godot

#endif // VIVID_PICKUP_H
