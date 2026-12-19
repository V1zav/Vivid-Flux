#include "vivid_collision_manager.h"
#include "vivid_terrain_chunk.h"
#include "../../core/vivid_log.h"

#include <cmath>

using namespace godot;

// P0-COL-3: Track chunks that have had collision removed this frame to avoid log flood
static HashMap<Vector2i, bool> removed_this_frame;

VividCollisionManager::VividCollisionManager() {}

void VividCollisionManager::update_collisions(
    const Vector3 &player_pos,
    const Vector2i &player_chunk,
    const HashMap<Vector2i, VividTerrainChunk*> &active_chunks,
    int collision_radius_chunks,
    int hysteresis_chunks,
    int chunk_size)
{
    collision_frame_counter++;
    if (collision_frame_counter < COLLISION_FRAME_INTERVAL) return;
    collision_frame_counter = 0;

    // Clear tracking at the start of each update pass
    removed_this_frame.clear();

    int processed = 0;
    const float radius_sq = (collision_radius_chunks * chunk_size) * (collision_radius_chunks * chunk_size);
    const float hyst_sq = (hysteresis_chunks * chunk_size) * (hysteresis_chunks * chunk_size);

    for (int dz = -collision_radius_chunks; dz <= collision_radius_chunks && processed < MAX_COLLISION_PER_FRAME; dz++) {
        for (int dx = -collision_radius_chunks; dx <= collision_radius_chunks && processed < MAX_COLLISION_PER_FRAME; dx++) {
            Vector2i coords(player_chunk.x + dx, player_chunk.y + dz);

            if (!active_chunks.has(coords)) continue;

            VividTerrainChunk *chunk = active_chunks[coords];
            if (!chunk) continue;
            if (chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) continue;
            if (!chunk->is_inside_tree()) continue;

            Vector3 chunk_center = chunk->get_global_position() + Vector3(chunk_size * 0.5f, 0.0f, chunk_size * 0.5f);
            float dist_sq = player_pos.distance_squared_to(chunk_center);

            // PROFESSIONAL NOTE (P0-1 collision invariant):
            // Every active chunk inside the collision radius must have exactly one
            // solid collider.  FULL_VOXEL chunks (< 1.5 chunks from player) get
            // voxel collision from VividSparseVoxelChunk._setup_voxel_collision.
            // All other chunks get heightmap collision (HeightMapShape3D).
            float chunk_dist = std::sqrt(dist_sq) / (float)chunk_size;
            bool is_full_voxel = (chunk_dist < 1.5f);

            if (is_full_voxel) {
                // P0-round2: Do NOT remove heightmap collision here.
                // Only remove it when voxel collision is CONFIRMED present.
                // This eliminates the temporal zero-collision window.
                if (chunk->has_voxel_collision() && chunk->has_collision_node()) {
                    chunk->remove_collision();
                    processed++;
                }
                // If voxel collision not ready yet, keep heightmap collision (or create it).
                // P0-COL-2: Fallback heightmap creation is ALSO gated on the flag.
                if (!chunk->has_collision_node() && dist_sq <= radius_sq) {
                    if (heightmap_collisions_enabled) {
                        chunk->create_collision();
                        processed++;
                    }
                }
                continue;
            }

            // Non-FULL_VOXEL chunks: ensure heightmap collision within collision radius.
            // P0-COL: Only create heightmap colliders when the flag is enabled.
            // P0-COL-2: Cleanup (remove existing heightmap colliders) runs regardless of
            // the flag — removing "do not CREATE" from "still CLEAN UP existing ones",
            // including when the flag was toggled OFF after creation.
            if (dist_sq <= radius_sq && !chunk->has_collision_node()) {
                if (heightmap_collisions_enabled) {
                    chunk->create_collision();
                    VIVID_LOG_HOT("[COLLISION] Created for chunk ", chunk->get_chunk_coords());
                    processed++;
                }
            } else if (dist_sq > hyst_sq && chunk->has_collision_node()) {
                chunk->remove_collision();
                // P0-COL-3: Only log once per chunk per frame
                if (!removed_this_frame.has(chunk->get_chunk_coords())) {
                    VIVID_LOG_HOT("[COLLISION] Removed for chunk ", chunk->get_chunk_coords());
                    removed_this_frame[chunk->get_chunk_coords()] = true;
                }
                processed++;
            } else if (dist_sq <= hyst_sq && chunk->has_collision_node() && !heightmap_collisions_enabled) {
                // P0-COL-2: Flag OFF while inside hysteresis radius — existing heightmap
                // collider must still be removed (phantom collider from pre-flag restore).
                // P0-COL-3: Only log once per chunk per actual remove
                if (!removed_this_frame.has(chunk->get_chunk_coords())) {
                    chunk->remove_collision();
                    VIVID_LOG_HOT("[COLLISION] Removed for chunk (heightmap collisions disabled) ", chunk->get_chunk_coords());
                    removed_this_frame[chunk->get_chunk_coords()] = true;
                } else {
                    // Already removed/logged this frame - just ensure it's gone without re-logging
                    chunk->remove_collision();
                }
                processed++;
            }
        }
    }
}

void VividCollisionManager::setup_chunk_collision(VividTerrainChunk *chunk, int lod_level) {
    if (!chunk || !chunk->is_inside_tree()) return;
    if (chunk->generation_state.load() != VividTerrainChunk::MESH_BUILT) return;

    // P0-round2: Unified gate — remove lod_level == 0 restriction.
    // Every chunk inside collision radius must have at least one collider.
    // FULL_VOXEL chunks (< 1.5 chunks) will get voxel collision from
    // VividSparseVoxelChunk._setup_voxel_collision; update_collisions() will
    // remove heightmap collision only AFTER voxel collision is confirmed active.
    // P0-COL: Only create heightmap colliders when the flag is enabled.
    if (!chunk->has_collision_node() && !chunk->has_voxel_collision()) {
        if (heightmap_collisions_enabled) {
            chunk->create_collision();
            VIVID_LOG("[PHYSICS] Collision created for Chunk ", chunk->get_chunk_coords(), " at LOD [", lod_level, "]");
        }
    }
}

void VividCollisionManager::teardown_chunk_collision(VividTerrainChunk *chunk) {
    if (chunk) {
        chunk->remove_collision();
    }
}