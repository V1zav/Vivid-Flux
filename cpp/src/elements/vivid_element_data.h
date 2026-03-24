#ifndef VIVID_ELEMENT_DATA_H
#define VIVID_ELEMENT_DATA_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/string.hpp>

namespace godot {

class VividElementData : public Resource {
    GDCLASS(VividElementData, Resource)

private:
    String element_name = "New Element";
    Color albedo_color = Color(1, 1, 1);
    double rotation_speed = 1.0;
    double emission_strength = 2.0;

protected:
    static void _bind_methods();

public:
    VividElementData() {}
    ~VividElementData() {}

    void set_element_name(const String p_name) { element_name = p_name; }
    String get_element_name() const { return element_name; }

    void set_albedo_color(const Color p_color) { albedo_color = p_color; }
    Color get_albedo_color() const { return albedo_color; }

    void set_rotation_speed(const double p_speed) { rotation_speed = p_speed; }
    double get_rotation_speed() const { return rotation_speed; }

    void set_emission_strength(const double p_strength) { emission_strength = p_strength; }
    double get_emission_strength() const { return emission_strength; }
};

}

#endif