#ifndef VIVID_BODY_SPRINGS_H
#define VIVID_BODY_SPRINGS_H

#include "vivid_springs.h"

#include <godot_cpp/classes/skeleton_modifier3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>

namespace godot {

// SPRINGS on a skeleton: hair and the soft parts of a body (the rules are in vivid_springs.h).
// Stands last among the modifiers of the skeleton: the hair hangs on a head that is already turned.
// The simulation goes along with her; what the hair feels of her way is the air against it.
class VividBodySprings : public SkeletonModifier3D {
    GDCLASS(VividBodySprings, SkeletonModifier3D)

private:
    vivid_springs::Figure figure;
    std::vector<std::vector<int>> lock_bones; // of the skeleton
    std::vector<int> soft_bones;
    std::vector<Quaternion> soft_rest;
    std::vector<Transform3D> poses;
    Vector3 wind;
    Vector3 place;
    uint64_t frame = 0;
    bool fresh = true;

protected:
    static void _bind_methods();

public:
    // The part "springs" of the numbers that come with a character (vela.json).
    void setup(const Dictionary &p_numbers);
    // Metres a second, in the world. Whoever knows the weather sets it.
    void set_wind(const Vector3 &p_wind) { wind = p_wind; }
    Vector3 get_wind() const { return wind; }

    void _process_modification() override;

    // For tests and films: where the locks are and how far everything is turned.
    Dictionary probe() const;
};

} // namespace godot

#endif // VIVID_BODY_SPRINGS_H
