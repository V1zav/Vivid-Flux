#ifndef VIVID_EXTRACTION_POINT_H
#define VIVID_EXTRACTION_POINT_H

#include <godot_cpp/classes/static_body3d.hpp>

namespace godot {

// VividExtractionPoint — the "leave the Arca" POI. Interact-driven: when the player interacts, it
// calls the player's extract_run() (commit run loot → run_extracted signal). This is the extraction
// half of the core loop; the flexible run length is the player's choice of when to reach it.
// Later this can become a channelled zone (stand + hold) instead of a single interact.
class VividExtractionPoint : public StaticBody3D {
    GDCLASS(VividExtractionPoint, StaticBody3D)

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividExtractionPoint();
    ~VividExtractionPoint();

    // Called by VividPlayer::_try_interact() on the collider it hits.
    void on_player_interact(Object *player);
};

} // namespace godot

#endif // VIVID_EXTRACTION_POINT_H
