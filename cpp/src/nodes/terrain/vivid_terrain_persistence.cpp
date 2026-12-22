#include "vivid_terrain_persistence.h"
#include "vivid_world_save_system.h"
#include "vivid_sparse_voxel_chunk.h"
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
constexpr uint32_t LATEST_EDITS = 6;
} // namespace

bool VividTerrainPersistence::_write(int seed, const Vector2i &coords, Store &r_store) {
    const uint32_t revision = r_store.edits->revision();
    const std::vector<uint8_t> raw = r_store.edits->serialize();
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
    if (ok) r_store.saved_revision = revision;
    VIVID_LOG("[EDIT-PERSIST] save chunk ", coords, ok ? " ok " : " FAILED ", (int64_t)raw.size(),
              " -> ", file.size(), " bytes");
    return ok;
}

void VividTerrainPersistence::save_edits(int seed, const Vector2i &coords) {
    if (stores_seed != seed || !stores.has(coords)) return;
    Store &s = stores[coords];
    if (s.edits->revision() != s.saved_revision) _write(seed, coords, s);
}

void VividTerrainPersistence::save_all_edits(int seed) {
    if (stores_seed != seed) return;
    for (KeyValue<Vector2i, Store> &pair : stores)
        if (pair.value.edits->revision() != pair.value.saved_revision) _write(seed, pair.key, pair.value);
}

void VividTerrainPersistence::save_some_edits(int seed) {
    if (stores_seed != seed) return;
    for (KeyValue<Vector2i, Store> &pair : stores) {
        if (pair.value.edits->revision() == pair.value.saved_revision || pair.value.edits.use_count() > 1) continue; // a node saves its own
        _write(seed, pair.key, pair.value);
        return;
    }
}

void VividTerrainPersistence::forget_edits() {
    stores.clear();
    edited_chunks_loaded = false;
}

const HashSet<Vector2i> &VividTerrainPersistence::edited_chunks_of(int seed) {
    if (!edited_chunks_loaded || edited_chunks_seed != seed) {
        edited_chunks.clear();
        if (save_system_ref)
            for (const Vector2i &c : save_system_ref->list_voxel_delta_chunks(seed)) edited_chunks.insert(c);
        edited_chunks_seed = seed;
        edited_chunks_loaded = save_system_ref != nullptr;
    }
    return edited_chunks;
}

std::shared_ptr<VividVoxelEdits> VividTerrainPersistence::loaded_edits_of(int seed, const Vector2i &coords) const {
    if (stores_seed != seed || !stores.has(coords)) return nullptr;
    return stores[coords].edits;
}

std::shared_ptr<VividVoxelEdits> VividTerrainPersistence::edits_of(int seed, const Vector2i &coords, bool p_create, int chunk_size) {
    if (stores_seed != seed) {
        stores.clear();
        stores_seed = seed;
    }
    if (stores.has(coords)) return stores[coords].edits;
    const bool on_disk = has_voxel_edits(seed, coords);
    if (!on_disk && !p_create) return nullptr;

    Store s;
    uint32_t version = LATEST_EDITS;
    if (on_disk) s.edits = _read(seed, coords, version);
    if (!s.edits) s.edits = std::make_shared<VividVoxelEdits>();
    s.saved_revision = s.edits->revision();
    const int cs = chunk_size;
    for (int k = 0; k < 9 && version < LATEST_EDITS && cs > 0; k++) { // SEAM-HEAL, once per old save
        const Vector2i other = coords + Vector2i(k % 3 - 1, k / 3 - 1);
        uint32_t v = 0;
        if (other == coords || !has_voxel_edits(seed, other)) continue;
        const std::shared_ptr<VividVoxelEdits> owner = stores.has(other) ? stores[other].edits : _read(seed, other, v);
        if (!owner) continue;
        VividEditBounds owned;
        owned.min_voxel = Vector3i(other.x * cs, 0, other.y * cs);
        owned.max_voxel = Vector3i(other.x * cs + cs - 1, 0, other.y * cs + cs - 1);
        s.edits->adopt(*owner, owned, VividSparseVoxelChunk::sampled_region(coords, cs));
    }
    stores[coords] = s;
    return s.edits;
}

std::shared_ptr<VividVoxelEdits> VividTerrainPersistence::_read(int seed, const Vector2i &coords, uint32_t &r_version) {
    if (!save_system_ref) return nullptr;
    const PackedByteArray file = save_system_ref->load_voxel_deltas(seed, coords);
    uint32_t raw_size = 0;
    if (file.size() >= 4) std::memcpy(&raw_size, file.ptr(), 4);
    if (raw_size == 0 || raw_size > MAX_EDIT_BLOB) return nullptr;
    const PackedByteArray plain = file.slice(4).decompress((int64_t)raw_size, FileAccess::COMPRESSION_ZSTD);
    auto edits = std::make_shared<VividVoxelEdits>();
    if ((uint32_t)plain.size() != raw_size || !edits->deserialize(plain.ptr(), raw_size, &r_version)) {
        VIVID_ERR("[EDIT-PERSIST] chunk ", coords, ": saved edit file is not a valid edit store; ignored");
        return nullptr;
    }
    VIVID_LOG("[EDIT-PERSIST] restored chunk ", coords, " edits=", edits->edit_count());
    return edits;
}
