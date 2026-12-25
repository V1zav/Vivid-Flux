#include "vivid_terrain_persistence.h"
#include "vivid_world_save_system.h"
#include "vivid_sparse_voxel_chunk.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_profiler.h"

#include <climits>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>

#include <cstring>

using namespace godot;

VividTerrainPersistence::VividTerrainPersistence() {}

VividTerrainPersistence::~VividTerrainPersistence() { _finish_reads(); _finish_write(true); }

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

std::unique_ptr<VividTerrainPersistence::Write> VividTerrainPersistence::_snapshot(int seed, const Vector2i &coords, Store &r_store) const {
    auto w = std::make_unique<Write>();
    w->coords = coords;
    w->path = save_system_ref->voxel_deltas_path(seed, coords);
    w->edits.copy_from(*r_store.edits);
    w->revision = w->edits.revision();
    r_store.written_usec = vivid_prof::now_usec();
    return w;
}

void VividTerrainPersistence::_run_write(void *p_write) {
    Write &w = *static_cast<Write *>(p_write);
    const uint64_t t0 = vivid_prof::now_usec();
    const std::vector<uint8_t> raw = w.edits.serialize();
    w.edits.clear(); // the next cut must not copy what only this snapshot still shares
    if (raw.empty() || raw.size() > MAX_EDIT_BLOB) return;
    const uint64_t t1 = vivid_prof::now_usec();

    PackedByteArray plain;
    plain.resize((int64_t)raw.size());
    std::memcpy(plain.ptrw(), raw.data(), raw.size());
    const PackedByteArray packed = plain.compress(FileAccess::COMPRESSION_ZSTD);

    PackedByteArray file;
    file.resize(4 + packed.size());
    const uint32_t raw_size = (uint32_t)raw.size();
    std::memcpy(file.ptrw(), &raw_size, 4);
    std::memcpy(file.ptrw() + 4, packed.ptr(), (size_t)packed.size());
    const uint64_t t2 = vivid_prof::now_usec();

    w.ok = !packed.is_empty() && VividWorldSaveSystem::replace_file(w.path, file);
    VIVID_LOG_WORKER("[EDIT-PERSIST] saved chunk (%d, %d) %s %d -> %d bytes, serialize %.2f zstd %.2f disk %.2f ms",
                     w.coords.x, w.coords.y, w.ok ? "ok" : "FAILED", (int)raw.size(), (int)file.size(), (double)(t1 - t0) / 1000.0,
                     (double)(t2 - t1) / 1000.0, (double)(vivid_prof::now_usec() - t2) / 1000.0);
}

void VividTerrainPersistence::_accept_write(const Write &p_write) {
    if (!p_write.ok) VIVID_ERR("[EDIT-PERSIST] chunk ", p_write.coords, ": cannot write ", p_write.path);
    else if (stores.has(p_write.coords)) stores[p_write.coords].saved_revision = p_write.revision;
}

void VividTerrainPersistence::_finish_write(bool p_wait) {
    if (!writing) return;
    WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
    if (!p_wait && !pool->is_task_completed(writing_task)) return;
    pool->wait_for_task_completion(writing_task);
    const std::unique_ptr<Write> done = std::move(writing);
    _accept_write(*done);
}

void VividTerrainPersistence::save_some_edits(int seed) {
    _finish_write(false);
    if (writing || stores_seed != seed || !save_system_ref) return;
    const uint64_t now = vivid_prof::now_usec();
    KeyValue<Vector2i, Store> *next = nullptr;
    for (KeyValue<Vector2i, Store> &pair : stores) {
        const Store &s = pair.value;
        if (s.written_usec != 0 && now - s.written_usec < REWRITE_PERIOD_USEC) continue;
        if (next && next->value.written_usec <= s.written_usec) continue;
        if (s.edits->revision() != s.saved_revision) next = &pair;
    }
    if (!next) return;
    writing = _snapshot(seed, next->key, next->value);
    writing_task = WorkerThreadPool::get_singleton()->add_native_task(&VividTerrainPersistence::_run_write, writing.get(), true);
}

void VividTerrainPersistence::save_all_edits(int seed) {
    _finish_reads();
    _finish_write(true);
    if (stores_seed != seed || !save_system_ref) return;
    for (KeyValue<Vector2i, Store> &pair : stores) {
        if (pair.value.edits->revision() == pair.value.saved_revision) continue;
        const std::unique_ptr<Write> w = _snapshot(seed, pair.key, pair.value);
        _run_write(w.get());
        _accept_write(*w);
    }
}

void VividTerrainPersistence::forget_edits() {
    _finish_reads();
    _finish_write(true);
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
        _finish_reads();
        _finish_write(true);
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

void VividTerrainPersistence::_run_read(void *p_read) {
    Read &r = *static_cast<Read *>(p_read);
    const Ref<FileAccess> f = FileAccess::open(r.path, FileAccess::READ);
    if (f.is_null()) return;
    const PackedByteArray file = f->get_buffer((int64_t)f->get_length());
    uint32_t raw_size = 0;
    if (file.size() >= 4) std::memcpy(&raw_size, file.ptr(), 4);
    if (raw_size == 0 || raw_size > MAX_EDIT_BLOB) return;
    const PackedByteArray plain = file.slice(4).decompress((int64_t)raw_size, FileAccess::COMPRESSION_ZSTD);
    auto edits = std::make_shared<VividVoxelEdits>();
    if ((uint32_t)plain.size() == raw_size && edits->deserialize(plain.ptr(), raw_size, &r.version)) r.edits = edits;
}

void VividTerrainPersistence::read_ahead(int seed, const Vector2i &p_center, int p_radius) {
    if (!save_system_ref || (stores_seed != seed && !stores.is_empty())) return; // the first edits_of() changes the world
    stores_seed = seed;
    for (const Vector2i &c : edited_chunks_of(seed)) {
        if (std::abs(c.x - p_center.x) > p_radius || std::abs(c.y - p_center.y) > p_radius) continue;
        if (stores.has(c) || reads.count({ c.x, c.y })) continue;
        auto r = std::make_unique<Read>();
        r->coords = c;
        r->path = save_system_ref->voxel_deltas_path(seed, c);
        r->task = WorkerThreadPool::get_singleton()->add_native_task(&VividTerrainPersistence::_run_read, r.get(), true);
        reads[{ c.x, c.y }] = std::move(r);
    }
}

bool VividTerrainPersistence::is_reading(const Vector2i &coords) const {
    const auto at = reads.find({ coords.x, coords.y });
    return at != reads.end() && !WorkerThreadPool::get_singleton()->is_task_completed(at->second->task);
}

bool VividTerrainPersistence::is_reading() const {
    for (const auto &[c, r] : reads) if (!WorkerThreadPool::get_singleton()->is_task_completed(r->task)) return true;
    return false;
}

void VividTerrainPersistence::_finish_reads() {
    for (const auto &[c, r] : reads) WorkerThreadPool::get_singleton()->wait_for_task_completion(r->task);
    reads.clear();
}

std::shared_ptr<VividVoxelEdits> VividTerrainPersistence::_read(int seed, const Vector2i &coords, uint32_t &r_version) {
    if (!save_system_ref) return nullptr;
    std::unique_ptr<Read> r;
    const auto ahead = reads.find({ coords.x, coords.y });
    if (ahead != reads.end()) {
        WorkerThreadPool::get_singleton()->wait_for_task_completion(ahead->second->task);
        r = std::move(ahead->second);
        reads.erase(ahead);
    } else {
        r = std::make_unique<Read>();
        r->path = save_system_ref->voxel_deltas_path(seed, coords);
        if (!FileAccess::file_exists(r->path)) return nullptr;
        _run_read(r.get());
    }
    if (!r->edits) {
        VIVID_ERR("[EDIT-PERSIST] chunk ", coords, ": saved edit file is not a valid edit store; ignored");
        return nullptr;
    }
    r_version = r->version;
    VIVID_LOG("[EDIT-PERSIST] restored chunk ", coords, " edits=", r->edits->edit_count());
    return r->edits;
}
