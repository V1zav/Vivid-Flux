#include "vivid_collision_manager.h"
#include "vivid_terrain_manager.h"
#include "../../core/vivid_physics_layers.h"
#include "vivid_terrain_chunk.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"
#include "vivid_sparse_voxel_chunk.h"

#include <godot_cpp/classes/physics_server3d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/object.hpp>

#include <cstring>

#include <algorithm>
#include <vector>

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
// ========================================================================
// FULL_VOXEL collider queue (COL-QUEUE) — see the header.
// ========================================================================
namespace godot {

void VividCollisionManager::free_plan_shapes(VoxelColliderJob &p_job) {
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    if (ps) {
        for (const RID &r : p_job.plan.built) ps->free_rid(r);
    }
    p_job.plan.built.clear();
}

RID VividCollisionManager::build_shape(const std::vector<Vector3> &p_tris, const RID &p_space) {
    PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
    PackedVector3Array faces;
    faces.resize((int)p_tris.size());
    std::memcpy(faces.ptrw(), p_tris.data(), sizeof(Vector3) * p_tris.size());
    Dictionary data; // ConcavePolygonShape3D's server format
    data["faces"] = faces;
    data["backface_collision"] = false;
    const RID shape = ps->concave_polygon_shape_create();
    ps->shape_set_data(shape, data);
    // Jolt builds a shape lazily, the first time a body holding it enters a space, and caches
    // it on the shape. Do that here, on a throwaway body, so the commit is cheap.
    const RID tmp = ps->body_create();
    ps->body_set_mode(tmp, PhysicsServer3D::BODY_MODE_STATIC);
    ps->body_set_collision_layer(tmp, vivid_layers::NONE); // prewarm body: collides with nothing
    ps->body_set_collision_mask(tmp, vivid_layers::NONE);
    ps->body_add_shape(tmp, shape);
    ps->body_set_space(tmp, p_space);
    ps->free_rid(tmp);
    return shape;
}

void VividCollisionManager::queue_voxel_collider(VividSparseVoxelChunk *p_sparse,
                                                 const PackedVector3Array &p_vertices,
                                                 const PackedInt32Array &p_indices,
                                                 uint32_t p_edit_revision) {
    if (!p_sparse) return;
    VoxelColliderJob &job = voxel_jobs[(uint64_t)p_sparse->get_instance_id()];
    if (job.asked == 0) job.asked = vivid_prof::now_usec();
    job.newer = job.planned; // a half-built plan is finished first: under a rain of edits it would never be
    job.vertices = p_vertices; // COW share with the mesh arrays, no copy
    job.indices = p_indices;
    job.revision = p_edit_revision;
}

void VividCollisionManager::cancel_voxel_collider(VividSparseVoxelChunk *p_sparse) {
    if (!p_sparse) return;
    auto it = voxel_jobs.find((uint64_t)p_sparse->get_instance_id());
    if (it == voxel_jobs.end()) return;
    free_plan_shapes(it->second);
    voxel_jobs.erase(it);
}

void VividCollisionManager::clear_voxel_colliders() {
    for (auto &kv : voxel_jobs) free_plan_shapes(kv.second);
    voxel_jobs.clear();
}

void VividCollisionManager::process_voxel_colliders(const Vector3 &p_player_pos, VividTerrainManager *p_manager) {
    if (voxel_jobs.empty()) return;
    VIVID_PROF_SCOPE(COLLIDER);

    struct Candidate {
        uint64_t id;
        VividSparseVoxelChunk *sparse;
        bool urgent;
        bool hit;
        float rank;
    };
    std::vector<Candidate> order;
    order.reserve(voxel_jobs.size());
    for (auto it = voxel_jobs.begin(); it != voxel_jobs.end();) {
        VividSparseVoxelChunk *sparse =
            Object::cast_to<VividSparseVoxelChunk>(ObjectDB::get_instance(ObjectID(it->first)));
        if (!sparse || sparse->is_queued_for_deletion() || !sparse->is_inside_tree()) {
            free_plan_shapes(it->second);
            it = voxel_jobs.erase(it); // chunk gone or pooled: its collider died with it
            continue;
        }
        const int cs = sparse->get_chunk_size();
        const Vector3 o = sparse->get_global_position();
        const bool player_inside = cs > 0 && p_player_pos.x >= o.x && p_player_pos.x < o.x + cs &&
                                   p_player_pos.z >= o.z && p_player_pos.z < o.z + cs;
        bool bare = !sparse->has_collider();
        if (VividTerrainChunk *owner = Object::cast_to<VividTerrainChunk>(sparse->get_parent())) {
            bare = bare && !owner->has_collision_node();
        }
        const float dx = p_player_pos.x - (o.x + cs * 0.5f);
        const float dz = p_player_pos.z - (o.z + cs * 0.5f);
        // COL-FAIR: a second of waiting counts as much as 60 m nearer. Nearest first alone starved the
        // rest of a felled hillside for as long as crumbs kept falling beside the player.
        const float waited = (float)(vivid_prof::now_usec() - it->second.asked) * 1e-6f;
        order.push_back({it->first, sparse, player_inside && bare, sparse->has_dirty_bricks(),
                         std::sqrt(dx * dx + dz * dz) - 60.0f * waited});
        ++it;
    }
    // Floor under a bare player first (built whole, budget or not), then brush hits, then
    // nearest and longest waiting. Hits are budgeted like the rest: the visible mesh is already cut; the collider
    // follows within a few frames.
    std::sort(order.begin(), order.end(), [](const Candidate &a, const Candidate &b) {
        if (a.urgent != b.urgent) return a.urgent;
        if (a.hit != b.hit) return a.hit;
        return a.rank < b.rank;
    });

    const uint64_t t0 = vivid_prof::now_usec();
    bool did_work = false;
    const bool my_turn = p_manager->take_turn(colliders_waited); // FRAME-SHARE
    for (const Candidate &c : order) {
        auto over_budget = [&]() {
            return !c.urgent && (did_work ? vivid_prof::now_usec() - t0 >= VOXEL_COLLIDER_BUDGET_USEC || !p_manager->share_left() : !my_turn);
        };
        if (over_budget()) break;
        auto it = voxel_jobs.find(c.id);
        if (it == voxel_jobs.end()) continue;
        VoxelColliderJob &job = it->second;

        if (!job.planned) {
            job.planned = true;
            if (!c.sparse->plan_collider(job.vertices, job.indices, job.revision, job.plan)) {
                voxel_jobs.erase(it); // unchanged / not FULL_VOXEL: nothing to build
                continue;
            }
            job.vertices = PackedVector3Array(); // bucketed into the plan; drop the mesh refs
            job.indices = PackedInt32Array();
            did_work = true;
        }

        const RID space = c.sparse->get_world_3d().is_valid() ? c.sparse->get_world_3d()->get_space() : RID();
        if (!space.is_valid()) continue;
        while (job.plan.built.size() < job.plan.bricks.size()) {
            if (over_budget()) break;
            const uint64_t b0 = vivid_prof::now_usec();
            job.plan.built.push_back(build_shape(job.plan.bricks[job.plan.built.size()].second, space));
            job.plan.build_usec += vivid_prof::now_usec() - b0;
            did_work = true;
        }
        if (job.plan.built.size() < job.plan.bricks.size()) break; // budget spent mid-job

        if (!c.sparse->commit_collider(job.plan)) free_plan_shapes(job);
        if (job.newer) { // edited meanwhile: once more, at the end of the line
            job.newer = job.planned = false;
            job.asked = vivid_prof::now_usec();
            job.plan = VividSparseVoxelChunk::ColliderPlan();
        } else {
            voxel_jobs.erase(it);
        }
        did_work = true;
    }
}

} // namespace godot
