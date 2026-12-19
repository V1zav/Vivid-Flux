#ifndef VIVID_COLLISION_MANAGER_H
#define VIVID_COLLISION_MANAGER_H

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/templates/hash_map.hpp>

namespace godot {

class VividTerrainChunk;

// PROFESSIONAL NOTE: VividCollisionManager — owns throttled collision
// create/destroy logic. Main-thread only; no Godot API calls from workers.
// Lock hierarchy: no internal mutexes; reads active_chunks via context (main thread).
class VividCollisionManager {
public:
    VividCollisionManager();

    // P0-COL: When false, manager skips heightmap collision creation.
    bool heightmap_collisions_enabled = true;
    void set_heightmap_collisions_enabled(bool p_enabled) { heightmap_collisions_enabled = p_enabled; }

    void update_collisions(
        const Vector3 &player_pos,
        const Vector2i &player_chunk,
        const HashMap<Vector2i, VividTerrainChunk*> &active_chunks,
        int collision_radius_chunks,
        int hysteresis_chunks,
        int chunk_size
    );

    // Immediate collision setup for a newly spawned chunk
    void setup_chunk_collision(VividTerrainChunk *chunk, int lod_level);

    // Immediate collision teardown for a despawning chunk
    void teardown_chunk_collision(VividTerrainChunk *chunk);

private:
    // P0-round2: Raised throughput — was 1/8, now 6/2 for faster collision coverage
    static const int MAX_COLLISION_PER_FRAME = 6;
    static const int COLLISION_FRAME_INTERVAL = 2;
    int collision_frame_counter = 0;
};

} // namespace godot

#endif // VIVID_COLLISION_MANAGER_H