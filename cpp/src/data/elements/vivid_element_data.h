#ifndef VIVID_ELEMENT_DATA_H
#define VIVID_ELEMENT_DATA_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector3.hpp>

namespace godot {

// One element (stihiya / aspect) as DATA (ELEMENT-DATA, 2026-12-21): the player's element list
// is an array of these, so adding an element is a new .tres, not a C++ edit.
// res://resources/elements/spectrum/ holds the five of the spectrum (Light..Monolith).
class VividElementData : public Resource {
    GDCLASS(VividElementData, Resource)

private:
    String element_name;                 // display name (HUD, codex)
    Vector3 beam_gravity;                // "form" of the beam particles: drift per second²
    Color albedo_color = Color(1.0f, 1.0f, 1.0f, 1.0f);
    float emission_strength = 0.0f;
    float rotation_speed = 1.0f;

protected:
    static void _bind_methods();

public:
    VividElementData();
    ~VividElementData();

    void set_element_name(const String &p_name) { element_name = p_name; }
    String get_element_name() const { return element_name; }
    void set_beam_gravity(const Vector3 &p_g) { beam_gravity = p_g; }
    Vector3 get_beam_gravity() const { return beam_gravity; }

    void set_albedo_color(const Color &p_color);
    Color get_albedo_color() const;

    void set_emission_strength(float p_strength);
    float get_emission_strength() const;

    void set_rotation_speed(float p_speed);
    float get_rotation_speed() const;
};

}

#endif