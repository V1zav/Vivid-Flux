#ifndef VIVID_ELEMENT_DATA_H
#define VIVID_ELEMENT_DATA_H

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/color.hpp>

namespace godot {

class VividElementData : public Resource {
    GDCLASS(VividElementData, Resource)

private:
    Color albedo_color = Color(1.0f, 1.0f, 1.0f, 1.0f);
    float emission_strength = 0.0f;
    float rotation_speed = 1.0f;

protected:
    static void _bind_methods();

public:
    VividElementData();
    ~VividElementData();

    void set_albedo_color(const Color &p_color);
    Color get_albedo_color() const;

    void set_emission_strength(float p_strength);
    float get_emission_strength() const;

    void set_rotation_speed(float p_speed);
    float get_rotation_speed() const;
};

}

#endif