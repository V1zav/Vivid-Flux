#include "vivid_terrain_persistence.h"
#include "vivid_world_save_system.h"
#include "../../core/vivid_log.h"

#include <climits>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>

#include <cstring>

using namespace godot;

VividTerrainPersistence::VividTerrainPersistence() {}

void VividTerrainPersistence::init(VividWorldSaveSystem *p_save_system) {
    save_system_ref = p_save_system;
}

void VividTerrainPersistence::enqueue_save_job(int seed, const Vector2i &coords, const PackedFloat32Array &data) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    DeferredJob job;
    job.type = DeferredJob::SAVE_CHUNK;
    job.seed = seed;
    job.coords = coords;
    job.height_data = data;
    deferred_job_queue.push_back(job);
}

void VividTerrainPersistence::drop_save_jobs(int seed) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    for (List<DeferredJob>::Element *E = deferred_job_queue.front(); E;) {
        List<DeferredJob>::Element *next = E->next();
        if (E->get().type == DeferredJob::SAVE_CHUNK && E->get().seed == seed) deferred_job_queue.erase(E);
        E = next;
    }
}

void VividTerrainPersistence::enqueue_cleanup_job(const Vector2i &coords) {
    std::lock_guard<std::mutex> lock(deferred_job_queue_mutex);
    DeferredJob job;
    job.type = DeferredJob::CLEANUP_CHUNK;
    job.coords = coords;
    deferred_job_queue.push_back(job);
}

void VividTerrainPersistence::process_deferred_jobs(bool p_burst) {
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
                    save_system_ref->save_chunk(job.seed, job.coords, job.height_data);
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

// ===== VOXEL EDITS (EDIT-PERSIST) =====

namespace {
// Upper bound on a decompressed edit blob, so a corrupt header cannot make decompress allocate
// gigabytes. 64 MB is ~5.5M edited samples in one chunk — far past anything a player digs.
constexpr uint32_t MAX_EDIT_BLOB = 64u * 1024u * 1024u;
} // namespace

bool VividTerrainPersistence::save_voxel_edits(int seed, const Vector2i &coords,
                                               const std::vector<uint8_t> &raw) {
    if (!save_system_ref || raw.empty() || raw.size() > MAX_EDIT_BLOB) return false;

    PackedByteArray plain;
    plain.resize((int64_t)raw.size());
    std::memcpy(plain.ptrw(), raw.data(), raw.size());
    const PackedByteArray packed = plain.compress(FileAccess::COMPRESSION_ZSTD);

    PackedByteArray file;
    file.resize(4 + packed.size());
    const uint32_t raw_size = (uint32_t)raw.size();
    std::memcpy(file.ptrw(), &raw_size, 4);
    std::memcpy(file.ptrw() + 4, packed.ptr(), (size_t)packed.size());

    const bool ok = save_system_ref->save_voxel_deltas(seed, coords, file);
    if (ok && edited_chunks_loaded && edited_chunks_seed == seed) edited_chunks.insert(coords);
    VIVID_LOG("[EDIT-PERSIST] save chunk ", coords, ok ? " ok " : " FAILED ", (int64_t)raw.size(),
              " -> ", file.size(), " bytes");
    return ok;
}

bool VividTerrainPersistence::has_voxel_edits(int seed, const Vector2i &coords) {
    if (!save_system_ref) return false;
    if (!edited_chunks_loaded || edited_chunks_seed != seed) {
        edited_chunks.clear();
        for (const Vector2i &c : save_system_ref->list_voxel_delta_chunks(seed)) edited_chunks.insert(c);
        edited_chunks_seed = seed;
        edited_chunks_loaded = true;
    }
    return edited_chunks.has(coords);
}

bool VividTerrainPersistence::load_voxel_edits(int seed, const Vector2i &coords,
                                               std::vector<uint8_t> &out_raw) {
    out_raw.clear();
    if (!save_system_ref) return false;

    const PackedByteArray file = save_system_ref->load_voxel_deltas(seed, coords);
    if (file.size() < 4) return false;

    uint32_t raw_size = 0;
    std::memcpy(&raw_size, file.ptr(), 4);
    if (raw_size == 0 || raw_size > MAX_EDIT_BLOB) return false;

    const PackedByteArray packed = file.slice(4);
    const PackedByteArray plain = packed.decompress((int64_t)raw_size, FileAccess::COMPRESSION_ZSTD);
    if ((uint32_t)plain.size() != raw_size) return false;

    out_raw.resize(raw_size);
    std::memcpy(out_raw.data(), plain.ptr(), raw_size);
    return true;
}
