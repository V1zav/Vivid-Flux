#ifndef VIVID_RUNE_H
#define VIVID_RUNE_H

#include <godot_cpp/classes/resource.hpp>

namespace godot {

// Цвета частот (Ash до White)
enum RuneFrequencyColor {
    RUNE_COLOR_ASH = 0,
    RUNE_COLOR_SMOKE = 1,
    RUNE_COLOR_SILVER = 2,
    RUNE_COLOR_GOLD = 3,
    RUNE_COLOR_WHITE = 4
};

// Типы рун
enum RuneType {
    RUNE_TYPE_PASSIVE = 0,
    RUNE_TYPE_ELEMENTAL = 1
};

class VividRune : public Resource {
    GDCLASS(VividRune, Resource)

private:
    String rune_name;
    RuneType type = RUNE_TYPE_PASSIVE;
    RuneFrequencyColor frequency_color = RUNE_COLOR_ASH;
    float power_multiplier = 1.0f;

protected:
    static void _bind_methods();

public:
    VividRune();
    ~VividRune();

    void set_rune_name(const String &name) { rune_name = name; }
    String get_rune_name() const { return rune_name; }

    void set_type(RuneType p_type) { type = p_type; }
    RuneType get_type() const { return type; }

    void set_frequency_color(RuneFrequencyColor color) { frequency_color = color; }
    RuneFrequencyColor get_frequency_color() const { return frequency_color; }

    void set_power_multiplier(float multiplier) { power_multiplier = multiplier; }
    float get_power_multiplier() const { return power_multiplier; }
};

}

VARIANT_ENUM_CAST(RuneFrequencyColor);
VARIANT_ENUM_CAST(RuneType);

#endif
