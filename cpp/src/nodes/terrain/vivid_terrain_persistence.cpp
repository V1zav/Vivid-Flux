#include "vivid_terrain_persistence.h"
#include "vivid_world_save_system.h"
#include "../../core/vivid_log.h"

#include <climits>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>

using namespace godot;

VividTerrainPersistence::VividTerrainPersistence() {}

void VividTerrainPersistence::init(VividWorldSaveSystem *p_save_system) {
    save_system_ref = p_save_system;
}

void VividTerrainPersistence::enqueue_save_job(const Vector2i &coords, const PackedFloat32Array &data) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    DeferredJob job;
    job.type = DeferredJob::SAVE_CHUNK;
    job.coords = coords;
    job.height_data = data;
    deferred_job_queue.push_back(job);
}

void VividTerrainPersistence::enqueue_cleanup_job(const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    DeferredJob job;
    job.type = DeferredJob::CLEANUP_CHUNK;
    job.coords = coords;
    deferred_job_queue.push_back(job);
}

void VividTerrainPersistence::process_deferred_jobs(int seed, bool p_burst) {
    const int budget = p_burst ? INT_MAX : MAX_DEFERRED_JOBS_PER_FRAME;
    List<DeferredJob> local_jobs;
    {
        std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
        while (!deferred_job_queue.is_empty() && local_jobs.size() < budget) {
            local_jobs.push_back(deferred_job_queue.front()->get());
            deferred_job_queue.pop_front();
        }
    }

    for (List<DeferredJob>::Element *E = local_jobs.front(); E; E = E->next()) {
        const DeferredJob &job = E->get();
        switch (job.type) {
            case DeferredJob::SAVE_CHUNK:
                if (save_system_ref) {
                    save_system_ref->save_chunk(seed, job.coords, job.height_data);
                }
                break;
            case DeferredJob::CLEANUP_CHUNK:
                break;
        }
    }
}

bool VividTerrainPersistence::save_chunk_to_disk(VividWorldSaveSystem *save_system, int seed,
                                                  const Vector2i &coords, const PackedFloat32Array &data) {
    if (save_system) {
        return save_system->save_chunk(seed, coords, data);
    }
    return false;
}

bool VividTerrainPersistence::load_chunk_from_disk(VividWorldSaveSystem *save_system, int seed,
                                                    int chunk_size, const Vector2i &coords,
                                                    PackedFloat32Array &out_data) {
    if (save_system) {
        return save_system->load_chunk(seed, coords, out_data);
    }
    return false;
}

bool VividTerrainPersistence::save_world_metadata(VividWorldSaveSystem *save_system, int seed,
                                                    const Ref<VividBiomeData> &biome_data,
                                                    int pregenerate_radius,
                                                    const HashMap<Vector2i, PackedFloat32Array> &heightmap_cache) {
    if (save_system) {
        return save_system->save_world_metadata(seed, biome_data, pregenerate_radius, heightmap_cache);
    }
    return false;
}

bool VividTerrainPersistence::load_world_metadata(VividWorldSaveSystem *save_system, int seed,
                                                    int chunk_size,
                                                    HashMap<Vector2i, PackedFloat32Array> &heightmap_cache) {
    if (!save_system) return false;

    Dictionary meta;
    if (!save_system->load_world_metadata(seed, meta)) return false;

    int loaded = save_system->load_all_chunks(seed, heightmap_cache);
    return loaded > 0;
}

void VividTerrainPersistence::ensure_world_directory(VividWorldSaveSystem *save_system, int seed) {
    if (!save_system) return;
    // World directory creation is handled by VividWorldSaveSystem internally
}