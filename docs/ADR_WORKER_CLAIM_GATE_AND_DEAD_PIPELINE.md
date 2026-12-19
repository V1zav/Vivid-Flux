# ADR: One-Worker-Per-Chunk Claim Gate + Dead Sync Voxel Pipeline Removal

**Status:** ✅ Implemented 2026-08-20 — DEAD-PIPE (−694 lines) + RACE-EXCL (claim gate) both landed, clean `scons` builds. User soak 2026-08-20: behaves as before, no signal 11.
**Date:** 2026-08-20
**Context:** Audit round 5 — co-dev review of the live repo (`cpp/src`), not the stale `vivid_flux_full_source.txt` dump
**Supersedes:** The "`height_data_cache` race — FIXED" and "P0-LIFE closed the crash class" claims, insofar as they imply the sparse voxel chunk is race-free under concurrent workers.

---

## Summary

Two independent findings that must be sequenced together:

1. **RACE-EXCL** — `_voxelize_chunk_task` and `_lod_upgrade_task` can run **concurrently on the same `VividSparseVoxelChunk`**. `worker_task_count` guarantees *lifetime* (don't free a chunk a worker still uses) but **not** *exclusive access*. Concurrent workers race `height_data_cache` (CoW array) and `world_offset.y` (non-atomic) → UB → the intermittent signal 11.
2. **DEAD-PIPE** — the old **synchronous** voxel mesh pipeline (`upgrade_to_voxel` → `generate_voxel_mesh` → `generate_voxel_mesh_at_lod` → `generate_heightmap_only_mesh`, plus `generate_sparse_voxels_from_heightmap`/`_background`, `_upgrade_voxel_lod`) is unreachable dead code. Its only entry points (`upgrade_to_voxel`, `_upgrade_voxel_lod`) have **zero callers**. It is a second implementation of meshing living in the same file as the live worker path, which makes reasoning about RACE-EXCL harder than it needs to be.

**Order matters:** remove DEAD-PIPE **first** (zero behaviour change), then fix RACE-EXCL. Deleting the dead twin shrinks the surface the race lives on to a single code path before we touch the concurrency-critical core.

---

## Problem 1 — RACE-EXCL (exclusive access, not lifetime)

### Root cause chain

1. `generate_voxel_mesh_data()` (worker-safe CPU path) **writes** `world_offset.y` (plain `Vector3`, no lock) and `current_voxel_lod`, and **reads** `height_data_cache` (`vivid_sparse_voxel_chunk.cpp` ~740, 755, 777).
2. `_voxelize_chunk_task` additionally **writes** `voxel_chunk->set_heightmap_data(...)` — mutating `height_data_cache` — from the worker thread (`vivid_terrain_manager.cpp` ~1373), *before* calling `generate_voxel_mesh_data`.
3. Dedup is **per-queue**: `is_queued_for_voxelize` and `is_queued_for_upgrade` are separate flags. Nothing prevents a voxelize task and a lod-upgrade task for the **same chunk** from being in flight at the same time.
4. `worker_task_count` is a **counter** (fetch_add on dispatch, fetch_sub on drain). It defers frees while > 0 but does not serialise the two workers.

### Reachable interleaving (code-traced, not TSan-proven)

- Chunk is voxelized, LOD 1, mode DEPTH_AWARE, `worker_task_count == 0`.
- Passive scan (`_process`, every 15 frames): mode still matches but LOD differs → push coords to `lod_upgrade_queue`.
- Next frame: `process_lod_upgrade_queue` dispatches `_lod_upgrade_task` (LOD 0 weld — tens of ms). `worker_task_count == 1`.
- Player closes distance. A later scan sees mode now differs (DEPTH_AWARE → FULL_VOXEL) → `queue_voxelize_chunk` (not early-returned; `is_queued_for_voxelize` unset) → next frame `process_voxelization_queue` dispatches `_voxelize_chunk_task` on the **same** sparse chunk. `worker_task_count == 2`.
- Now: voxelize worker calls `set_heightmap_data` (**write** `height_data_cache`) while the lod worker is inside `generate_voxel_mesh_data` **reading** `height_data_cache`. Concurrent read/write of a refcounted CoW array + torn write of `world_offset.y` → UB.

Intermittency (timing-dependent on weld duration vs scan cadence) matches the volume of `P0-LIFE` defensive scaffolding and the still-open "shutdown signal 11" — this is the same class, not teardown-only.

### Decision — claim gate on the existing atomic

Turn `worker_task_count` from a *counter* into a *claim* at dispatch (both paths):

```cpp
int expected = 0;
if (!chunk->worker_task_count.compare_exchange_strong(expected, 1)) {
    // a meshing worker already owns this chunk — requeue coords, skip this frame
    continue;
}
// ... build task_data, add_native_task ...
```

Release stays exactly as today: `fetch_sub(1)` back to 0 in `process_voxelization_results` / `process_lod_upgrade_results` (and the early-invalid-ObjectID balance paths). `process_pending_sparse_free` is unchanged — it already treats `count == 0` as "safe to free".

Result: **at most one meshing worker per chunk**, which is the invariant the current design assumes but never enforces.

### Alternatives considered

| Option | Verdict |
|---|---|
| **Claim gate (CAS 0→1) on `worker_task_count`** | ✅ Chosen. Minimal diff, reuses the existing atomic, no new member (Reuse-Before-Invent). |
| Per-chunk `std::mutex` held across the worker body | ❌ Heavier; risks holding a lock across a tens-of-ms weld; new member. |
| Merge voxelize + lod-upgrade into one queue/one dedup flag | ❌ Bigger structural change; loses the distance-priority dispatch distinction. Defer. |
| Keep counter, add a separate `mesh_worker_in_flight` bool | ❌ Second parallel flag to `worker_task_count` — exactly the shadow-state the repo rules forbid. |

### Risks / verification

- The **requeue path** must return coords to the correct queue and not drop them (both dispatch sites).
- Must confirm **every** dispatch site uses the claim (there are two: voxelize, lod-upgrade).
- Behaviour under sustained churn: a busy chunk defers its second task a frame — acceptable, matches existing per-frame budgets.
- This touches the crash-critical core, so it lands as its own step **after** DEAD-PIPE, with a build + soak (rapid teleport / seed switch) before "done".

### Implementation (2026-08-20)

- **Site 1 `process_voxelization_queue`:** dispatch loop rewritten from range-for + `break`/index-requeue to an indexed loop with an explicit `busy_requeue` vector. Per candidate: `CAS 0->1`; on fail → `busy_requeue.push_back(coords); continue;` (dedup flag `is_queued_for_voxelize` intentionally left set so `queue_voxelize_chunk` won't re-add). Step 5 requeues the budget tail `[idx,size)` **and** `busy_requeue`. The old `fetch_add(1)` is gone — the CAS is the claim.
- **Site 2 `process_lod_upgrade_queue`:** `fetch_add(1)` replaced by `CAS 0->1` at the same spot; on fail → `lod_upgrade_queue.push_back(coords)` (back of queue, round-robin) + `upgraded++` (consume the per-frame budget) + `continue`; the already-built `task_data` unique_ptr auto-frees.
- **Release paths unchanged:** 8 `fetch_sub(1)` sites (result handlers + early-invalid worker exits) intact; `process_pending_sparse_free` still frees only at `count == 0`. Grep post-edit: `fetch_add` = 0, `compare_exchange_strong` = 2, `fetch_sub` = 8.

**No-spin / no-livelock argument:** workers do bounded CPU work and always release the claim (result handler or early-invalid `fetch_sub`), so a chunk is never *permanently* busy. Within a frame there is no spin — Site 1 visits each candidate once; Site 2 has budget 1 and consumes it on CAS-fail. Across frames the busy coords sits at the back of its queue (round-robin), so other chunks progress and the busy one retries once its single in-flight worker finishes (a few frames at most). Net effect vs. before: `worker_task_count` can no longer reach 2, which both closes RC-5 and *strengthens* the `count == 0` free-guard. Only `vivid_terrain_manager.cpp` changed; `scons platform=windows` clean.

---

## Problem 2 — DEAD-PIPE (unreachable synchronous mesh path)

### Evidence (grep, live repo)

- `upgrade_to_voxel` — **0 callers** (`vivid_terrain_chunk.cpp`); it is the only caller of `generate_voxel_mesh()`.
- `_upgrade_voxel_lod` — **0 callers**; only caller of `generate_voxel_mesh_at_lod(next_lod)`.
- `generate_voxel_mesh()` / `generate_voxel_mesh_at_lod()` / `generate_heightmap_only_mesh()` — reachable **only** through the two dead entries above.
- `generate_sparse_voxels_from_heightmap()` — called only inside dead `upgrade_to_voxel` and inside `generate_sparse_voxels_background()` (**0 callers**).
- `create_chunk_mesh_optimized`, `apply_generated_data` (empty body) — **0 callers**.
- GDScript (`game/*.gd`, 2 files) references **none** of these; only the compiled DLL contains the symbols.

The **live** path is: main-thread dispatch → worker `generate_voxel_mesh_data` (POD out-params) → main-thread `finalize_voxel_mesh`. That is the only meshing path that runs.

### Decision

Delete the dead synchronous pipeline **and its `_bind_methods` bindings**, in a standalone zero-behaviour-change commit, **before** RACE-EXCL. Two large files (`vivid_sparse_voxel_chunk.cpp` 1189, `vivid_terrain_chunk.cpp` 785) shrink; the "which mesher runs?" ambiguity disappears.

### Related but NOT part of this ADR

- **`save_voxel_deltas` writes, `load_voxel_deltas` has 0 callers** → voxel edits (digging) are persisted but never read back on load. This is an **unfinished persist feature, not dead code** — do not delete silently; either wire `load_voxel_deltas` (once digging exists) or explicitly mark it deferred. Tracked in the repair plan, not here.
- Dead **save API** (`save_mesh_bin`/`load_mesh_bin`, `migrate_old_heightmaps_to_voxel_deltas`, `get_missing_chunks` — all 0 callers) and dead `is_near_player`/`NEAR_VOXEL_RADIUS`: ordinary dead-code, fold into the DEAD-PIPE sweep or a follow-up, low risk.

---

## Consequences

- After DEAD-PIPE: one meshing implementation, smaller concurrency surface, no functional change.
- After RACE-EXCL: the signal-11 class is addressed at the **root** (exclusive access), not with more lifetime scaffolding. Follow-up: revisit whether several of the 10 terrain mutexes are vestigial (guarding main-thread-only state) — separate ADR, not now.
- These two steps are the current **P0**. RC-1..RC-4 (audit round 4) are closed/historical; they are not the active blockers.

---

## References

- `vivid_terrain_manager.cpp` — `_voxelize_chunk_task` (~1300), `_lod_upgrade_task` (~1574), `process_voxelization_queue`, `queue_voxelize_chunk`, `process_pending_sparse_free`
- `vivid_sparse_voxel_chunk.cpp` — `generate_voxel_mesh_data` (~710), `set_heightmap_data`, dead `generate_voxel_mesh*` / `generate_sparse_voxels*`
- `vivid_terrain_chunk.{h,cpp}` — `worker_task_count`, dead `upgrade_to_voxel` / `create_chunk_mesh_optimized` / `apply_generated_data`
- `docs/TERRAIN_REPAIR_PLAN.md` — current work order (DEAD-PIPE → RACE-EXCL)
- `docs/BASELINE_BEHAVIOR.md` — §1.8 RC-5, §1.9 superseded claims, §6 contracts 9–10
- `docs/VIVID_FLUX_CURRENT_VISION.md` — §0 audit verdict, §7 tech-debt
