#ifndef VIVID_GRAVITY_ZONE_H
#define VIVID_GRAVITY_ZONE_H

#include <godot_cpp/classes/area3d.hpp>

namespace godot {

// GRAVITY: a sphere where gravity is something else — the seed of the space element.
// The physics is Godot's own Area3D gravity override; this node only adds a shape, a lifetime
// and a visible shell. Everything that falls must read PhysicsBody3D::get_gravity() (player and
// enemies do; rigid bodies do by themselves), so ANY Area3D with a gravity override works on
// them too: a slope that pulls sideways, a point well, a dead zone. Never write 9.8 in gameplay.
class VividGravityZone : public Area3D {
    GDCLASS(VividGravityZone, Area3D)

private:
    float radius = 8.0f;
    float lifetime = 0.0f; // seconds; 0 = stays
    Vector3 told; // where the ground was last told of it
    void _tell_ground();

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividGravityZone();
    void _ready() override;
    void _physics_process(double delta) override;

    // Whole gravity inside, m/s². Any direction; zero = weightless.
    void set_pull(const Vector3 &p_pull);
    Vector3 get_pull() const { return get_gravity_direction() * get_gravity(); }
    void set_radius(float p_radius) { radius = MAX(0.5f, p_radius); }
    float get_radius() const { return radius; }
    void set_lifetime(float p_seconds) { lifetime = MAX(0.0f, p_seconds); }
    float get_lifetime() const { return lifetime; }
};

} // namespace godot

#endif // VIVID_GRAVITY_ZONE_H
