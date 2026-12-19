#ifndef VIVID_WORLD_LIFECYCLE_H
#define VIVID_WORLD_LIFECYCLE_H

// VividWorldLifecycle — everything that tears the world down and stands it back up.
//
// WHAT IT OWNS: seed changes, chunk-size / resolution reconfiguration, wholesale chunk
// clearing, and the editor's static-grid respawn. One trait unites them and separates them
// from everything else in VividTerrainManager: each of these operations invalidates the WHOLE
// world at once and rebuilds it, rather than servicing the per-frame streaming cycle.
//
// WHAT IT IS NOT: it does not touch the voxel worker pipeline, the claim-gate, the result
// queues or any atomic a worker reads. Every method here runs on the main thread, between
// frames, on a world that is being discarded — which is precisely why this block was safe to
// lift out first while the worker pipeline was not.
//
// Same composition pattern as VividChunkStreamer / VividTerrainGenerator / VividCollisionManager:
// no state of its own, a back-pointer to the facade, all shared state stays on the manager so
// the existing lock order is unchanged.
//
// SCALING: radii come from manager->hysteresis_chunks, grid sizes from manager->chunk_size.
// Nothing here is tied to a particular chunk size.
//
// DEFERRED-CALL CONTRACT: force_editor_refresh and _spawn_batch are invoked by NAME through
// call_deferred(). Those names must keep resolving on VividTerrainManager, so the manager
// retains bound one-line delegates — see the wrappers in vivid_terrain_manager.cpp. Renaming
// or removing them breaks the scene silently, with no compile error.

#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <cstdint>

namespace godot {

class VividTerrainManager;

class VividWorldLifecycle {
public:
    void init(VividTerrainManager *p_manager) { manager = p_manager; }

    // Remove every active chunk (delegates to the streamer's pool-aware clear).
    void clear_all_chunks();

    // Full world reset for a new seed: drop caches, reset generator state, re-seed the biome,
    // then either respawn the editor grid or kick off runtime pregeneration.
    void reset_for_new_seed(int64_t new_seed);

    // Same teardown, triggered by a chunk_size / resolution change rather than a seed change.
    void reconfigure_all_chunks();

    // ===== EDITOR ONLY =====
    void regenerate_all_visible_chunks();
    void force_editor_refresh();

    // Spawn everything already in the heightmap cache, then drain the queue across frames.
    void spawn_all_cached_chunks();
    void spawn_batch();

private:
    VividTerrainManager *manager = nullptr;
};

} // namespace godot

#endif // VIVID_WORLD_LIFECYCLE_H
