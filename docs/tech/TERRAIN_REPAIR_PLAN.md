# Terrain Repair Plan — Sequential Work Queue

> **Актуальная очередь — §12 (2026-12-19).** Разделы ниже — история раундов 4–5 и day logs. Сводка состояния — `TECH_STATUS.md`.

**Дата:** 2026-08-20 (audit round 5)
**Статус:** Рабочий документ. Код НЕ изменён в этом проходе.
**Предыдущие раунды:** P0-round1 (thread safety), P0-round2 (collision hardening), P0-round3 (Y-space unification), Seam Fix (edge-synced heights), round-4 P0-Y/STRIDE/LIFE/COL (all ☑ done 2026-08-10).
**Текущий аудит:** round-5 — co-dev review живого репо (`cpp/src`), не устаревшего дампа. Диагноз: главные проблемы terrain core — **не «мало классов»**, а (1) гонка voxelize ∥ lod-upgrade на одном `VividSparseVoxelChunk` (`worker_task_count` = lifetime, не exclusive access), (2) мёртвый sync voxel pipeline + часть dead API chunk/save, (3) ложное расщепление streamer/generator (мешки функций над `manager->*`, не владение). Порядок: **DEAD-PIPE → RACE-EXCL** (см. `docs/tech/adr/ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`).

---

## 1. Status Snapshot

### What was completed (prior rounds)

| Round | What | Status |
|---|---|---|
| P0-round1 | Data races: `active_chunks`, `sparse_voxel_chunk`, `height_data_cache`, ObjectID pattern | ✅ Done |
| P0-round2 | Collision hardening: removed `lod_level==0` dependency, `voxel_collision_active` flag | ✅ Done |
| P0-round3 | Y-space unification: `world_offset.y = floor(min_height)`, dynamic surface band | ✅ Done (partial — see RC-2) |
| Seam Fix | Edge-synced `height_data_cache` for density, MC path for FULL_VOXEL, hide heightmap | ✅ Done (partial — see RC-1, RC-2) |
| P1 (worker) | POD snapshots, distance-driven LOD discovery, worker-safety hardening | ✅ Done |

### What remains (current P0 — audit round 5)

> RC-1..RC-4 (round 4) are **closed** — see §4 templates (all ☑ 2026-08-10) and BASELINE §1.8. They are historical, not active blockers.

| ID | Root Cause | Severity | User symptom |
|---|---|---|---|
| **DEAD-PIPE** | Unreachable sync voxel mesh pipeline (`upgrade_to_voxel` → `generate_voxel_mesh*` → `generate_sparse_voxels*`, `_upgrade_voxel_lod`), 0 callers; also dead save API | **P0 (do first — 0 behaviour change)** | none directly; it hides the race by keeping a second mesher in the same files |
| **RACE-EXCL** | voxelize ∥ lod-upgrade run on the **same** `VividSparseVoxelChunk`; `worker_task_count` guards lifetime, not exclusive access; dedup flags are per-queue | **P0** | intermittent signal 11 (this is the class the P0-LIFE scaffolding papered over, incl. "shutdown crash") |

**Ordered work (replaces the round-4 list):**

1. **DEAD-PIPE** — **☑ DONE 2026-08-20.** Deleted the dead sync pipeline (`upgrade_to_voxel`, `_upgrade_voxel_lod`, `generate_voxel_mesh`, `generate_voxel_mesh_at_lod`, `generate_heightmap_only_mesh`, `generate_sparse_voxels_from_heightmap/_background`, `create_chunk_mesh_optimized`, `apply_generated_data`) + optional dead code (`is_near_player`/`NEAR_VOXEL_RADIUS`, empty `_log_mesh_ready`/`_log_chunk_spawned`, save API `save_mesh_bin`/`load_mesh_bin`/`has_mesh_bin`/`get_missing_chunks`) + their `_bind_methods` bindings. **−694 lines** across 9 files; `sparse_voxel_chunk.cpp` 1189→750. `scons platform=windows` clean (full recompile + link, 0 unresolved). Live path (`generate_voxel_mesh_data`/`finalize_voxel_mesh`/`weld_vertices`/`apply_modification`) untouched; `save_voxel_deltas`/`load_voxel_deltas` + sole-caller `migrate_*` preserved (unfinished persist). Zero behaviour change.
2. **RACE-EXCL** — **☑ DONE 2026-08-20.** Claim gate `worker_task_count.compare_exchange_strong(0→1)` at both dispatch sites (`process_voxelization_queue`, `process_lod_upgrade_queue`); CAS-fail → requeue coords (no loss, no spin, round-robin), dedup flag preserved; 8 `fetch_sub` release paths + `count==0` free-guard unchanged. One meshing worker per chunk → RC-5 closed; `worker_task_count` can no longer reach 2 (window closed by construction). Only `vivid_terrain_manager.cpp` changed; `scons` clean. ADR: `ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`. **User soak 2026-08-20: behaves as before, no signal 11** (LOD-boundary running + rapid teleport).
3. **Later (not now):** `player_pos` resolved once per frame and threaded through the passive scan (kills O(N) `get_player_position()` node lookups); wire `load_voxel_deltas` **if** save already writes deltas (unfinished persist, not dead code); collapse the 4 height-data cache owners (biome / chunk / sparse / manager) to a single authority.

**Explicitly NOT now:** re-extract streamer/generator into "real" subsystems; rewrite the mutex hierarchy in one pass; touch biome math / Marching Cubes; data-drive player stats before a second build axis exists.

---

## 2. Symptom → Cause Map

| User-visible symptom | Primary cause | Secondary cause | Log evidence |
|---|---|---|---|
| Grey voids / holes at low elevation | **RC-2** (flat-zero MC degeneracy) | — | `VOX-MESH mode=2 verts=5k-14k` but grey patches on flats |
| Mesh visible but essentially empty (yellow grid with no surface) | **RC-1** (step mismatch) | RC-2 | `VOX-MESH mode=1 verts=96-261` |
| Holes improve when player enters chunk | **RC-1** (step=1 forced near player) + **RC-2** (FULL_VOXEL has vertical slack) | — | Quality jumps at `chunk_dist < 1.5` |
| Residual heightmap colliders when flag disabled | **RC-4** (split ownership) | — | `generate_heightmap_collisions set to: DISABLED` |
| Crash (signal 11) after burst of cleanup_resources | **RC-3** (mid-execution UAF) | — | Mass cleanup log burst → hard stop |
| Late/reactive voxel appearance | Distance-driven scan exists (P1 done) but step mismatch hides result | RC-1 | mode=1 only appears after player close |

---

## 3. Sequential Implementation Order

**Rule: one P0 per session unless trivial. Update this table's status column when an item lands.**

| Order | ID | Title | Why this order | Code touch set | Acceptance test | Depends on |
|---|---|---|---|---|---|---|
| 1 | **P0-Y** | Vertical slack / flat-zero origin fix | Fixes systematic lowland holes (RC-2); most user-visible symptom; no dependency on other P0s | `vivid_sparse_voxel_chunk.cpp` (origin + surface band), `vivid_marching_cubes_mesher.cpp` (density overload), possibly `vivid_biome_data.cpp` (clamp decision) | Beach chunk at height≈0: non-empty mesh, no grey lakes; `VOX-MESH mode=2 verts > 1000` on flat terrain | — | **☑ Done 2026-08-10** |
| 2 | **P0-STRIDE** | Unified density/mesh step | Fixes DEPTH_AWARE mesh collapse (RC-1); mode=1 gives 96-261 verts → should give thousands | `vivid_sparse_voxel_chunk.cpp` (`generate_voxel_mesh_at_lod`, `generate_voxel_mesh_data`), mesher calls | DEPTH_AWARE verts scale with quality: `mode=1 verts > 2000` at step=4; no jump only at FULL_VOXEL | Prefer after P0-Y (shared origin logic) | **☑ Done 2026-08-10** |
| 3 | **P0-LIFE** | Worker lifetime vs despawn | Stops signal-11 class crashes (RC-3); stability prerequisite for any further work | `vivid_terrain_manager.cpp` (cleanup_resources, task dispatch), `vivid_sparse_voxel_chunk.cpp` (in-flight counter) | Rapid teleport / seed switch / mass unload: 0 crashes in 30-min soak | — (can parallelize carefully) | **☑ Done 2026-08-10** |
| 4 | **P0-COL** | Collision flag single owner | Flag DISABLE actually disables heightmap colliders (RC-4); correct gameplay behavior | `vivid_collision_manager.cpp`, `vivid_terrain_chunk.cpp` | Toggle `generate_heightmap_collisions` off → wait 10s → no heightmap shapes in debug view | — | **☑ Done 2026-08-10** |
| 5 | **P1-HIDE** | Don't hide heightmap on empty voxel mesh | Safety net: if voxel mesh is thin/empty, keep heightmap visible | `vivid_sparse_voxel_chunk.cpp` (hide logic), mesh result handling | Empty/96-vert voxel mesh keeps heightmap mesh visible | P0-STRIDE, P0-Y |
| 6 | **P1-API** | Dead `queue_lod_upgrade` + dedupe origin helpers | Hygiene, prevent next drift; one function owns origin | `vivid_terrain_manager.cpp`, `vivid_sparse_voxel_chunk.cpp` | Origin computed in one place; `queue_lod_upgrade` has exactly one caller (kept, not deleted — it owns the enqueue) | P0 | **☑ Done — origin half by DEAD-PIPE 2026-08-20 (`world_offset.y` written only at `vivid_sparse_voxel_chunk.cpp` P0-Y site), `queue_lod_upgrade` half 2026-09-06 (§11)** |
| 7 | **P1-BIOME** | Density API convergence / cave_noise warn / water_level | Design consistency; document single density story | `vivid_biome_data.cpp`, `vivid_marching_cubes_mesher.cpp` | Single density entry point; `water_level` documented or wired | Design decision on clamp |
| 8 | **P2-QUAL** | Finer voxels / materials / art pass | Perf-sensitive quality improvement | `vivid_marching_cubes_mesher.cpp`, LOD budgets | Art acceptance | Stable P0 |
| 9 | **P2-SCALE** | Pooling, scan cost, face cache, chunk pooling limits | Scale for large render_distance | `vivid_chunk_streamer.cpp`, collision setup | Large render_distance soak (rd=8, 30 min) | P0-LIFE |

---

## 4. Per-Item Templates

### P0-Y — Vertical Slack / Flat-Zero Origin Fix — ☑ DONE (2026-08-10)

**Fix applied:**
- `world_offset.y = std::floor(min_height) - surface_depth` (both main-thread and worker paths).
- `surface_depth` local const (8) replaces unnamed literal passed to `generate_density_grid`.
- No new members, no new constants in headers — reused existing `surface_depth` parameter name.
- Build: `scons -C cpp platform=windows` — success.

**Problem statement (original):**  
On flat terrain where `calculate_height()` returns 0 (clamped by `std::max(0.0f, ...)`), `world_offset.y = floor(0) = 0`. The voxel grid sits exactly on the surface. `surface_depth=8` tries to extend below the surface but gets clamped to `y ≥ 0`. No solid voxels exist below the surface → Marching Cubes degenerates (all corners on iso level or all air) → missing geometry systematically on lowlands.

**Evidence:**
- `vivid_biome_data.cpp::calculate_height()` — `return std::max(0.0f, final_y)` confirmed
- `vivid_sparse_voxel_chunk.cpp` — `world_offset.y = floor(min_height)` confirmed
- User: "holes appear only at low elevation; high relief often OK"
- `water_level` property exists but is **unused** in height/density paths

**Intended approach options:**

**Option A: Margin under min (recommended)**
- When `min_height == max_height == 0`: set `world_offset.y = -surface_depth` (or a configurable margin).
- This guarantees solid voxels below the surface even on flat terrain.
- `surface_depth` (currently 8) becomes the minimum vertical slack.

**Option B: Wire `water_level` as clamp floor**
- `calculate_height()` returns `std::max(water_level, final_y)` instead of `std::max(0.0f, ...)`.
- If `water_level > 0`: grid origin shifts up, surface sits above grid bottom.
- Requires design decision: is water_level a sea floor or a visual water surface?

**Risks / regressions:**
- Option A: increases grid volume (memory, CPU) on flat terrain — bounded by `surface_depth`.
- Option B: changes height semantics for ALL biomes — requires testing across seeds.
- Either: may affect heightmap mesh alignment if origin shifts.

**Acceptance tests:**
1. Flat beach chunk (height=0): `VOX-MESH mode=2 verts > 1000` (not 0).
2. Debug visualization: solid voxels visible below surface on flat terrain.
3. High relief: unchanged behavior (regression check).
4. Heightmap mesh aligned with voxel mesh on flat terrain.

**Out of scope:**
- Ocean/water rendering system.
- Cave generation on flat terrain.
- Art direction for coastal areas.

**Reuse only:** `render_distance`, `chunk_size`, `collision_radius_chunks`, `surface_depth`, existing queues.

---

### P0-STRIDE — Unified Density/Mesh Step — ☑ DONE (2026-08-10)

**Fix applied:**
- Removed `effective_step` variable and the `effective_step = 1` hack from `generate_voxel_mesh_at_lod`.
- Both `generate_density_grid()` and `generate_mesh()` now receive the same `step` value.
- Worker path (`generate_voxel_mesh_data`) was already consistent — no change needed there.
- Comment documents the stride contract: same step must drive density and mesh.

**Problem statement (original):**  
In `generate_voxel_mesh_at_lod`:
- `effective_step` (step=1 when close to player) is passed to `generate_density_grid()`.
- Original `step` (4 or 8) is passed to `generate_mesh()`.
- Density grid has fine resolution but mesher interprets it with coarse step → 5×5×5 cubes → ~96-261 vertices.
- Worker path `generate_voxel_mesh_data` may lack `effective_step` entirely.

**Evidence:**
- `vivid_sparse_voxel_chunk.cpp` lines ~464-569: `effective_step` vs `step` discrepancy confirmed
- `VOX-MESH mode=1 verts=96-261` — incompatible with full surface mesh
- `VOX-MESH mode=2 verts=5k-14k` — what DEPTH_AWARE should produce

**Intended approach options:**

**Option A: Pass `effective_step` to `generate_mesh()` (simple)**
- Change: `generate_mesh(grid, ..., effective_step, ...)` instead of `step`.
- Pro: minimal change, fixes immediate issue.
- Con: density computed at step=1 but mesh built at step=1 → full resolution always → performance hit for far chunks.

**Option B: Keep density at original step, remove `effective_step` hack (correct)**
- Remove the `effective_step = 1` override entirely.
- Density grid uses the same `step` as meshing.
- For near-player detail: rely on FULL_VOXEL mode (step=1) at `chunk_dist < 1.5`.
- Pro: stride contract (rule #3 from BASELINE).
- Con: loses the "quality boost near player" without entering FULL_VOXEL.

**Option C: Two-tier: coarse density + fine surface pass (future)**
- Keep coarse step for density, add a separate fine pass for surface shell only.
- Matches canonical pipeline (§5.2-5.3 in vision doc).
- Pro: correct architecture.
- Con: significant new code, defer to P2.

**Recommendation:** Option B (correct stride) + ensure distance thresholds give FULL_VOXEL close enough that player never notices coarse DEPTH_AWARE.

**Risks / regressions:**
- Option A: performance regression on DEPTH_AWARE chunks near player.
- Option B: visible quality difference between DEPTH_AWARE and FULL_VOXEL boundary.
- Either: must verify worker path uses same step as main path.

**Acceptance tests:**
1. `DEPTH_AWARE` chunk at `chunk_dist=2`: `VOX-MESH mode=1 verts > 2000`.
2. No visible holes in DEPTH_AWARE mesh (compare with FULL_VOXEL nearby).
3. Worker path produces same vertex count as main thread for same inputs.
4. Performance: DEPTH_AWARE frame time ≤ 2ms per chunk.

**Out of scope:**
- SVO / dual-contouring.
- GPU density computation.
- Fine surface shell as separate pass (P2-QUAL).

---

### P0-LIFE — Worker Lifetime vs Despawn — ☑ DONE (2026-08-10)

**Fix applied:**
- Added `std::atomic<int> worker_task_count{0}` to `VividTerrainChunk` (reused existing `std::atomic` pattern).
- Added `DeferredSparseFree` struct + `pending_sparse_free` list + `process_pending_sparse_free()` to `VividTerrainManager`.
- `cleanup_resources()`: checks `worker_task_count`; if > 0, defers free to pending list; if 0, frees immediately.
- Dispatch: `worker_task_count.fetch_add(1)` before `add_native_task` (both voxelize and LOD upgrade).
- Drain: `worker_task_count.fetch_sub(1)` after result processing (both `process_voxelization_results` and `process_lod_upgrade_results`).
- `process_pending_sparse_free()` called from `_process()` each frame; on 30-frame timeout it KEEPS WAITING and logs a warning instead of force-freeing while `worker_task_count > 0`.
- `worker_task_count.fetch_sub(1)` guaranteed on ALL drain paths, including early-invalid-ObjectID exits.
- Build: `scons -C cpp platform=windows` — success.

**P0-LIFE-2 residual (2026-08-10):** Force-free-on-timeout removed. If a pending sparse free exceeds 30 frames because workers are still in flight, the entry is NOT force-freed — a warning (`VIVID_LOG`) is emitted and the entry re-checked on subsequent frames. No cancellation framework was introduced; cleanup completes when the drain eventually reaches zero. Early-invalid-ObjectID result paths now decrement `worker_task_count` before returning, preventing counter leaks that would otherwise strand chunks permanently.

**Problem statement (original):**  
`cleanup_resources()` calls `sparse_voxel_chunk->queue_free()` without waiting for in-flight `_voxelize_chunk_task` / `_lod_upgrade_task`. ObjectID checks protect task start but not mid-execution use. If free happens during worker body → UAF → signal 11.

**Evidence:**
- Log burst of dozens of cleanups then hard stop → consistent with crash during unload
- ObjectDB validation at task start only — no in-flight counter
- `is_queued_for_deletion` reads were removed (P1) but mid-execution UAF remains

**Intended approach:**
1. Add `std::atomic<int> in_flight_workers` counter to `VividSparseVoxelChunk`.
2. Increment before dispatch, decrement in result drain on main thread.
3. `cleanup_resources` checks `in_flight_workers == 0` before `queue_free()`.
4. If non-zero: defer cleanup to next frame (push back to queue).
5. Add timeout: if deferred > 30 frames, KEEP WAITING — log warning instead of force-free while `worker_task_count > 0` (P0-LIFE-2 hardening).

**Risks / regressions:**
- Deferred cleanup increases live object count during mass despawn.
- Timeout no longer force-frees: under persistent backlog the warning may repeat and the free is deferred until workers drain (no crash trade-off).
- Counter decrement on ALL exit paths (including early-invalid-ObjectID result returns) is enforced — P0-LIFE-2.

**Acceptance tests:**
1. Rapid teleport (10× in 5 seconds): 0 signal-11 crashes.
2. Seed switch during generation: 0 UAF crashes.
3. Mass unload (despawn 50 chunks): all eventually cleaned up, no permanent leak.
4. Log: no "deferred sparse free" warnings in normal operation; mass unload eventually frees all chunks (no permanent leak).

**Out of scope:**
- Chunk pooling limits (P2-SCALE).
- Worker task cancellation (requires thread pool changes).
- Semaphore-based in-flight cap (C.1 architecture roadmap).

---

### P0-COL — Collision Flag Single Owner — ☑ DONE (2026-08-10)

**Fix applied:**
- Added `bool heightmap_collisions_enabled` + `set_heightmap_collisions_enabled()` to `VividCollisionManager`.
- Both `update_collisions()` and `setup_chunk_collision()` now gate `chunk->create_collision()` on the flag.
- `VividTerrainManager::update_collisions()` syncs the flag each frame via `collision_mgr.heightmap_collisions_enabled`.
- `VividTerrainManager::set_generate_heightmap_collisions()` sets `collision_mgr.heightmap_collisions_enabled = false` immediately on toggle-off.
- FULL_VOXEL voxel collision path unchanged.
- Build: `scons -C cpp platform=windows` — success.

**Problem statement (original):**  
`generate_heightmap_collisions` is checked in `vivid_terrain_chunk.cpp` but NOT in `VividCollisionManager::update_collisions()`. Manager can recreate heightmap colliders on throttled passes while user believes flag is off.

**Evidence:**
- `generate_heightmap_collisions set to: DISABLED` in logs
- `VividCollisionManager::update_collisions()` creates heightmap colliders unconditionally
- `setup_chunk_collision()` in chunk path respects flag, but manager path doesn't

**Intended approach:**
1. Add `generate_heightmap_collisions` check at the top of `VividCollisionManager::update_collisions()`.
2. If flag is false: skip heightmap collision creation for all chunks.
3. Verify `setup_chunk_collision()` also checks flag (already does — confirm).
4. Ensure voxel collision is NOT affected by this flag (voxel collision is independent).

**Risks / regressions:**
- If flag is toggled at runtime, existing heightmap colliders should be cleaned up.
- Must not break the `FULL_VOXEL` → heightmap → voxel collision transition.

**Acceptance tests:**
1. Set `generate_heightmap_collisions = false` in inspector → wait 10s → no `HeightMapShape3D` nodes in debug view.
2. Toggle flag on → heightmap colliders reappear for eligible chunks.
3. FULL_VOXEL chunks still get voxel collision regardless of flag.
4. No regression: collision invariant (one collider per active chunk) still holds.

**Out of scope:**
- Unifying collision creation into single system (C.5 architecture roadmap).
- Changing collision radius or per-frame budgets.

---

## 5. Rules of Engagement for Future Coding Agents

### 0. Reuse Before Invent (hard rule, non-negotiable)

Before adding ANY new member, constant, helper, queue, flag, or parameter:

1. **Search** the whole terrain module (all relevant `.h` then `.cpp`):
   - project-wide: `render_distance`, `chunk_size`, `collision_radius_chunks`,
     `surface_depth`, `voxel_max_depth`, `world_offset`, `height_data_cache`,
     existing step/LOD fields, in-flight/queue types, hide flags, etc.
2. **Read the class headers** of every type you will touch
   (`vivid_sparse_voxel_chunk.h`, `vivid_marching_cubes_mesher.h`,
   `vivid_terrain_manager.h`, `vivid_terrain_chunk.h`, `vivid_biome_data.h`,
   `vivid_collision_manager.h`, …) and list what already exists that matches
   the need.
3. **Prefer order:** existing field → existing method → extend existing method
   with an optional arg → **only then** a new symbol.
4. If you believe something is missing, **state the grep/header evidence** in
   the summary. Do not invent a parallel `margin_y`, `grid_origin_y2`,
   `surface_depth2`, new queue, or duplicate of `queue_lod_upgrade`.

> Duplicating an existing variable or rewriting an existing function "from scratch"
> under a new name is a **failed task** even if the bug appears fixed.

### 1–10. Other rules

1. **One P0 per session** unless items are trivially independent.
2. **Minimal diffs** — no Part C rewrites unless item explicitly requires it.
3. **Update this plan** status (☐→☑) when an item lands. Add date and commit hash.
4. **After each fix:** note residual limitations honestly in BASELINE_BEHAVIOR.md.
5. **No new architecture** without ADR document in `docs/`.
6. **Preserve public GDScript API** and subsystem boundaries.
7. **Workers remain free of Godot Object API** (only ObjectDB validation).
8. **Follow existing documentation**; correct it when it is wrong.
9. **Compile and verify** before claiming done: `scons -C cpp platform=windows`.
10. **Update this plan** with evidence (log output, grep results) for each closed item.
11. **One worker per chunk (exclusive access, not just lifetime).** A `VividSparseVoxelChunk` may have **at most one** meshing worker (voxelize *or* lod-upgrade) in flight. `worker_task_count` is the claim (CAS 0→1 at dispatch), not merely a free-deferral counter. Never let the two worker paths touch the same sparse chunk concurrently.
12. **Don't split a subsystem without moving its state.** Extracting code into a class that still reads/writes `manager->*` by reference (see `streamer`/`generator`: 8-arg calls, "caller must hold the lock") buys indirection without encapsulation. If a new subsystem doesn't **own** its data (like `collision_mgr` / `persistence` do), don't extract it — leave it as a private section of the facade. Shrinking file size is not a reason to split.

---

## 6. Open Questions (need human design decision)

| Question | Impact | Current state |
|---|---|---|
| Is `max(0)` height clamp intentional ocean floor? | Determines P0-Y approach (margin vs water_level) | `water_level` property exists, unused |
| Should `water_level` drive clamp / shading / density? | Affects height pipeline semantics | Not wired to anything |
| Target DEPTH_AWARE surface step policy? | Always step=1 vs progressive LOD | Currently broken (RC-1); step=1 near player is hack |
| Pool `VividSparseVoxelChunk`? | Object lifecycle complexity | Currently no pool, deferred free increases count |
| ~~When to remove `queue_lod_upgrade` dead code?~~ | — | **Resolved 2026-09-06:** not removed. Its body duplicated the passive scan's inline enqueue; the scan now calls it, so the queue has a single enqueue owner (§11). |

---

## 7. Architecture Roadmap (Future Work, Non-Immediate)

All items below are **not for near-term coding sessions**. For long-term planning.

### C.1 — Threads: Encode worker-safety in types
- POD-only task data type (`VividWorkerSafeOps`)
- Shared `WorkerResultQueue<T>` template
- Cap in-flight worker tasks (semaphore/counter)
- Lock-free SPSC/MPSC for hot result queues

### C.2 — Memory
- Bounded LRU for `VividBiomeData::heightmap_cache`
- Single owner for raw height data
- Buffer pools for `Packed*` arrays at high resolution
- Pool `VividSparseVoxelChunk` like terrain chunks

### C.3 — Performance (cross-ref canon §5.2-5.4)
- Cache density grid between LOD upgrades
- Two-phase cave scan (cheap heuristic + dense columns)
- Surface shell + deep merge (canonical pipeline)
- Min-heap for distance-priority queue

### C.4 — Defensive Programming
- `VIVID_ASSERT_WORKER` compile-time/runtime guard
- Named atomic counters
- `get_debug_stats()` Dictionary for GDScript debug overlay
- Unit tests for pure math (Y-space, density band, sparse bounds)

### C.5 — Scalability
- Spatial index / incremental shells (replace O(N) scan)
- Subsystem interfaces (no private state access)

### C.6 — Distance Policy (Structural Priority)
- Unified `VividDistanceTier` / `VividLODPolicy`
- One computation on main thread, stored as POD on chunk
- All thresholds in one config resource

### C.7 — Engineering Practice
- In-game debug overlay (per-chunk mode, collision, voxel age, LOD)
- Compile-time / CI guard against non-`_WORKER` logs in workers
- Regression test scenario for each closed P0

---

## 8. Explicit Non-Goals for Near-Term

1. **Large refactors** (C.1–C.5) before P0-Y, P0-STRIDE, P0-LIFE, P0-COL are closed.
2. **New throttling constants** — current `MAX_*_PER_FRAME` are aggressive but stable.
3. **GPU compute shaders** — optimization, not stability.
4. **Sparse Voxel Octree** — architectural change, after P0.
5. **Combat / AI / VFX** — any terrain access from new systems multiplies tech debt.
6. **Seam stitching** — important but lower priority than mesh collapse and crashes.
7. **Voxel art quality / texturing** — defer to P2-QUAL after P0 stability.
8. **Full Part C rewrite** (SVO, GPU density, spatial index service).

---

## 9. Cross-Reference

- **`docs/tech/BASELINE_BEHAVIOR.md`** — current behavior, known broken, architecture rules (contracts).
- **`docs/design/VISION.md`** — product intent, terrain canon, non-goals.
- **`docs/archive/CODE_AUDIT_2026-08-05.md`** — detailed data race analysis.
- **`docs/tech/adr/ADR_VOXEL_Y_ORIGIN_AND_FLAT_TERRAIN.md`** — flat-zero degeneracy finding + decision options (when created).

---

## 10. Day Log — 2026-08-20 (audit round 5, both P0 landed)

**Closed today (terrain core, round-5 P0):**
- **DEAD-PIPE ☑** — removed the unreachable synchronous voxel pipeline + optional dead code + their `_bind_methods`. −694 lines / 9 files; `sparse_voxel_chunk.cpp` 1189→750. Zero behaviour change; clean `scons`.
- **RACE-EXCL ☑** — `worker_task_count` turned into a one-worker-per-chunk claim (`compare_exchange_strong(0→1)`) at both dispatch sites; CAS-fail requeues (no loss, no spin, round-robin). Release paths + `count==0` free-guard untouched. `worker_task_count` can no longer reach 2 → RC-5 / gameplay signal-11 window closed by construction.

**Verified by hand (user, 2026-08-20):** in-game behaves as before; no signal 11 (LOD-boundary running + rapid teleport). Not a TSan proof, but the race window is closed structurally.

**Docs synced:** ADR (Implemented + soak note), this plan, VISION §7, BASELINE §1.8/§2.4 all agree — both round-5 P0 done; only optional soak-confirmation notes remain.

**Do NOT bleed into a terrain session by accident:** don't "while I'm here" touch `vivid_marching_cubes_mesher` or `VividBiomeData` height math, don't rewrite the mutex hierarchy, don't wire `load_voxel_deltas`. Those are separate, deliberate sessions.

**Next code candidate (choose one, NOT started):**
1. `player_pos` resolved once per frame — **☑ DONE 2026-09-06** (see §11).
2. Dead edge-voxel-sync cleanup — **☑ DONE 2026-09-06** (see §11).
3. Gameplay slice (InputMap wiring / run-inventory types) — a clean pivot away from terrain core. **Still open.**

Rule for next session: **one** of the above, or a lore/art/T-pose→texture→anim pass — never mixed with terrain-core work in the same session.

---

## 11. Day Log — 2026-09-06 (zero-risk sweep: dead edge-sync, dedup, player_pos)

Three items, no behaviour change intended, `scons platform=windows target=template_debug` clean before and after.

**1. Dead edge-voxel-sync removed** (candidate 2 of the round-5 tail).
`compute_edge_voxel_data` / `get_edge_voxel_data` / `set_edge_voxel_data_from_neighbor` + `struct EdgeVoxelData` + the `edge_voxel_data` member: **0 callers** tree-wide and **absent from `_bind_methods`**, so unreachable from GDScript too. Its only ever caller was `generate_sparse_voxels_from_heightmap`, deleted by DEAD-PIPE. Removed together with the housekeeping resets in `cleanup_voxel_data` / `apply_modification`, and the stale comment in `vivid_terrain_manager.cpp` that still named the pair.
`vivid_sparse_voxel_chunk.cpp` 750→661, `.h` 254→235 (**−108 lines, 2 files**). Post-check: `grep` for all four symbols = 0.

**2. `queue_lod_upgrade` closed by reuse, not deletion** (P1-API tail, §6 open question).
It was callerless — but its body was a byte-for-byte duplicate of an inline block in the passive LOD scan (`vivid_terrain_manager.cpp`). No outer lock is held there, so acquiring `lod_upgrade_queue_mutex` inside the call is the same acquisition in the same order (`manager.h:55` unaffected). The scan now calls `queue_lod_upgrade(pair.key)`; the queue has one enqueue owner again. −5 lines. Deleting the function instead would have left the duplicated dedup loop in place.

**3. `player_pos` resolved once per frame** (candidate 1).
`get_player_position()` walks the scene tree by `NodePath` on every call, and `get_chunk_distance_to_player` calls it **per invocation**. Its two consumers (`_compute_render_mode_for_chunk`, `_compute_target_voxel_lod`) are called once or twice **per chunk** by the passive LOD scan, by `queue_voxelize_chunk` (itself called per chunk from three different loops) and by the streamer prefetch loop — at `render_distance=6` that is several hundred `NodePath` resolutions per pass.
Fix: memoize the resolved position per process frame inside `get_player_position()` (`Engine::get_process_frames()` stamp + `frame_player_position`), rather than threading a parameter through all 9 call sites. **Deviation from the wording in §1/§10** ("threaded through the passive scan"): the memo reaches every hot path including `queue_voxelize_chunk`, which parameter-threading through the two loops would have missed, and adds no second way to call the helpers. The fallback chain (player node → camera → `last_valid_player_position` → `(0,20,0)`) is preserved exactly; `last_valid_player_position` keeps its own meaning (last **successful** resolve) and is still never overwritten by the `(0,20,0)` fallback. Also hoisted the loop-invariant `get_player_position()` out of the streamer acquisition loop.

**Safety argument:** every caller of `get_player_position()` is main-thread (`_process`, `update_streaming`, pregen, `spawn_batch`, the 0.1 s update timer) — verified by grep; worker tasks never touch the Node API, so the memo is not shared across threads. The player cannot move between two main-thread reads inside one frame, so every call in a frame already had to return the same value. No GDScript caller exists (`get_player_position` is bound, but `grep` over `game/` finds no `.gd` use).

**Not verified from here:** in-game soak. Nothing in this sweep changes meshing, LOD thresholds, locking order or worker lifetime, but a LOD-boundary run + rapid teleport is still the cheap confirmation.

---

## 12. Очередь 2026-12-19 (после ревизии кода; F1 — 2026-12-20)

Порядок; по одному пункту, каждый — отдельный проверяемый шаг. Детали и места в коде — `TECH_STATUS.md` §5.

0. ✅ **LOG-FILE** (2026-12-19) — все `VIVID_*` макросы пишут в `game/logs/vividflux.log` фоновым потоком; в консоль Godot — только `VIVID_ERR`. Сырые `UtilityFunctions::print` в C++ убраны.
1. ✅ **EDIT-REV** (2026-12-19) — ревизия живёт в `VividVoxelEdits` (растёт при любом изменении); мешер читает её *до* сэмплинга и отдаёт в результат; `dirty_bricks` = карта брик → ревизия, пересборка коллизии снимает только записи ≤ ревизии меша. Потеря ударов закрыта иначе, чем планировалось: флаг дедупа снимается при **отправке**, поэтому удар во время воркера ставит чанк в очередь заново (claim-gate держит его в `busy_requeue`) — forced-requeue по ревизии не понадобился. Claim-gate не менялся.
2. ✅ **WORKER-ID** (2026-12-19) — sparse-слой создаётся, настраивается (coords/size/heights/mode) и его `ObjectID` фиксируется на главном потоке при отправке; воркер узел чанка не читает. Попутно: sparse-слою теперь проставляется `terrain_manager` (раньше null → защита EXIT_TREE `wait_for_workers` была мёртвой).
3. ✅ **EDIT-PERSIST** (2026-12-19) — `VividVoxelEdits::serialize/deserialize` (блоб `VFE1`), zstd в `VividTerrainPersistence::save/load_voxel_edits` → существующие `save_voxel_deltas` / `load_voxel_deltas`. Сохранение: EXIT_TREE sparse-слоя, перед сменой seed, в `begin_shutdown`; только при изменившейся ревизии. Загрузка: при создании sparse-слоя. Мёртвая миграция (писала JSON в те же `.delta`) и `voxel_migration.gd` удалены.
   Проверка (headless, `game/tests/edit_persist_smoke.gd`): carve → 4 чанка сохранены, verify → 4 восстановлены, игрок стоит в кратере; teleport ±300 ×10 с ударом перед каждым прыжком → 50 ударов, 60 сохранений, 52 восстановления, 0 `[E]`, чистый выход.
4. ✅ **PERF** (2026-12-20) — `src/core/vivid_profiler.{h,cpp}`: секции главного потока (`VIVID_PROF_SCOPE`), раз в 2 с строка `[PERF]` в лог: кадр avg/p99/max, кадры >6.94/16.7 мс, render cpu/gpu (RenderingServer), каждая секция «ср./худший кадр (вызовы)». `[SLOW-STREAM]` — разбивка `update_streaming` при >5 мс. Маршрут для замеров: `edit_persist_smoke.gd -- walk quiet` (25 с по +X, ~10 границ чанков, рендер). Что нашёл профайлер и исправлено:
   - `update_streaming` читал файл высот с диска для каждого нового чанка, даже если он в кэше (потом `spawn_chunk` брал кэш) — 81 чанк: 60 → 17 мс;
   - выгрузка чанка пересохраняла его неизменную карту высот (синхронная запись, до 4 файлов/кадр) — `persist` 3–5 мс → 0;
   - высоты вне прегена считались на воркере с сырым `this` и нигде не сохранялись → **HM-WORKER**: задача в `VividVoxelJobs` (POD + ObjectID, `workers_in_flight`, эпоха против устаревших результатов), результат → `_pregen_store_chunk` (кэш + сохранение) → общий `_build_from_heights`; применение в бюджете 2 мс/кадр. Удалены `ChunkGenerationData`, `background_generation_queue`, дубль меш-билдера.
   Бюджеты остальных очередей в мс — не сделано: по замерам узкое место — коллайдеры (TECH_STATUS §5 п.15), их бюджет — вместе с F2.
5. ✅ **TESTS** (2026-12-20) — внутри движка, без внешних зависимостей: `VividSelfTest` (только debug), `game/tests/unit_tests.gd`, код возврата = число упавших проверок. 32 проверки: CSG/ревизии/сериализация `VividVoxelEdits` (в т.ч. порча блоба, отрицательные координаты), Surface Nets (плоскость: высота, нормали, намотка, локальное пространство, объединение бриков = целый меш), MC.
   Плюс **DTOR-UAF**: `~VividSparseVoxelChunk` обращался к уже освобождённому дочернему `mesh_instance` (Godot удаляет детей на PREDELETE, до деструктора) — плавающий signal 11. Найден `src/core/vivid_crash.cpp`: debug-сборка с PDB, VEH пишет символизированный стек + несброшенный хвост лога в `game/logs/fault.txt`. Регрессия: `edit_persist_smoke.gd -- quitfar quiet <0..3>` — было ~1/6, стало 0/24.
6. ✅ **F2-COL** (2026-12-20) — коллайдеры FULL_VOXEL: `PhysicsServer3D` вместо узлов (COL-SERVER), очередь в `VividCollisionManager` с бюджетом 1.5 мс: план (раскладка по кирпичам) → формы строятся по несколько за кадр с «прогревом» на временном теле → дешёвая подмена (COL-QUEUE). Приоритет: игрок без пола → удары → ближние. Смоук `carve` теперь проверяет лучом, что дно кратера в коллизии там, где должно быть (±1), `walk` — что под игроком есть пол. Дальше по F2: спавн чанков в бюджете (`stream` 2–5 мс на границе), единый мешинг-джоб.
7. ✅ **F3-PRIM** (2026-12-20) — правки хранятся формами (EDIT-PRIM): сфера / повёрнутый бокс + решёточный AABB, обрезанный по чанку; SDF считается при наложении на сетку любого шага (точные значения и между узлами решётки). Удар любого размера = 1 запись; сохранение среза 118 байт/чанк вместо ~17 КБ. Точечные сэмплы — второе представление: старые сохранения `VFE1` читаются в него, и при >512 формах в чанке они «запекаются» туда (одинаковая сетка при шаге 1, тест `edits.bake_equivalent`). Формат сохранения `VFE2`. Попутно: задержка удар→меш в телепорт-тесте была завышена учётом (отметка удара по выгруженному чанку жила до его возврата) — реальная p50 0.8 мс, p90 14.5 мс.
8. ✅ **F3-HM** (2026-12-20) — дальний чанк (HEIGHTMAP_ONLY) показывает удары: высотный меш строится по `VividVoxelEdits::carve_height` (поверхность опускается на дно формы там, где её вертикальный отрезок пересекает поверхность; форма целиком под землёй = пещера, высоту не меняет). Вызывается из обработчика пустого воксельного результата (EDIT-HM), сверка по ревизии правок. После перезагрузки: `persistence.has_voxel_edits` (один листинг `voxel_deltas/` на сид) запускает воксельный проход и для дальнего чанка с сохранёнными правками → слой правок создаётся и восстанавливается → меш перерезается. Найдена гонка: слой правок добавляется в дерево `call_deferred`, быстрый воркер успевал раньше → `get_parent()` пуст; перерезка поэтому живёт в `VividVoxelJobs`, а не в слое. Смоук: `farcarve quiet hm` и `farcarve quiet hm reload`.
9. ✅ **F3-CACHE** (2026-12-20) — замер перестройки чанка на воркере: шум 5.3 мс, мешер 1.9 мс, наложение правок ~0. Кэш базовой плотности в слое правок (BASE-CACHE: сетка до правок, ключ — шаг/halo/высота сетки/хэш высот/биом; владеет воркер под claim, чистится в `cleanup_voxel_data` после ожидания воркера; ~230 КБ на воксельный чанк). Перестройка после удара: 7.2 → ~1.75 мс воркера (шум из кэша 0.15 мс). Главный поток: загрузка меша ≤1.3 мс (`vox_fin`).
   **Кирпичная перестройка — отложена сознательно:** дала бы ~−1.4 мс фонового времени ценой склейки мешей по швам кирпичей; главный поток не ускоряет без разбиения чанка на десятки мешей (рост draw calls). Вернуться, если `vox_fin` или задержка удара станут узким местом (крупные AoE по многим чанкам).
10. ✅ **F3.5-LOD** (2026-12-20) — воксельный LOD по дальности включён: `voxel_lod_distance` 12 → 1 в `node_3d.tscn` (было фактически выключено из-за щелей), потолок LOD 2 (шаг 4, `MAX_DISTANCE_VOXEL_LOD`). Полосы: <2 чанков — FULL_VOXEL шаг 1, 2–3 — шаг 1, 3–4 — шаг 2, дальше — шаг 4. Щели закрыты юбками (LOD-SKIRT). Маршрут: в среднем 1343 треуг./меш против 2859 (с учётом юбок). Правки-формы точны на любом шаге; кратер меньше шага вдали может сгладиться. Смоук-режим `shot` (рендер, снимок с высоты в `logs/shot.png`) — для визуальной проверки швов.
11. ✅ **GEN-LANDFORM** (2026-12-22) — форма мира вынесена в `data/resources/vivid_landform.{h,cpp}`: чистые функции без Godot, весь шум внутри (раньше ~20 вызовов `FastNoiseLite` через границу на высоту, теперь ≤3).
   - **REGION-SHARE:** доля бралась как порог `шум > 1 − доля`, но шум жмётся к середине: регионы, настроенные на 70% мира, занимали ~0.3%, горы 4% вместо 30%. Теперь рельеф режется по квантилям самого поля, регионы — ячейки Вороного с типом из равномерной последовательности. Тест `landform.shares_match_config`.
   - Горы — массивы с предгорьями, отрогами и уступами; `max(0, …)`, дававший 21% мёртвой плоскости, убран. Новые регионы: базальт, ледник, грани (`LORE_CANON.md` §7).
   - **Материалы:** веса покрова едут в `ARRAY_COLOR` (`VividBiomeData::cover_colors`, воксельный меш — на воркере) вместо UV, которые шейдер не читал. Текстуры — `tools/make_terrain_textures.py`.
   - **GEN-VERSION:** `vivid_landform::GENERATOR_VERSION` входит в хэш мира. Менять при любой правке формы, иначе старые миры загрузят старые высоты. Правки игрока (`voxel_deltas`) не трогаются и на новом рельефе могут оказаться в воздухе или под землёй.
   - **LOD-LIP:** тонкие тёмные щели на склонах. Дуальный меш кончается внутри последней ячейки, до шага не доходя до границы +X/+Z, и вертикальная юбка такой зазор сверху не закрывает. Поверхность продолжена по своему уклону за границу. Тест `sn.lip_reaches_border`.
12. ✅ **WALL-RAMP / FAR-SHELL** (2026-12-22)
   - **WALL-RAMP:** рёбра и бугры на обрывах давал не мешер, а рельеф: стена шириной ~2 м на сетке 1 м — алиасинг. Ширина стены теперь задаётся в метрах (шум / его градиент), уклон прямой, кромка и подошва скруглены (`WALL_ROUND`). Тест `landform.walls_span_samples`: соседние метры отличаются меньше чем на 5 м. `GENERATOR_VERSION` 5.
   - **FAR-SHELL:** пустота на горизонте. Чанки видны на ~130–160 м, дальше до ~900 м — одна грубая сетка (`vivid_far_terrain`): считается на воркере, пересобирается при уходе на >4 чанка, плитки под загруженными чанками схлопывает вершинный шейдер по маске 64×64. Коллизии нет, удары игрока на ней не видны. Отбрасывает тень, иначе свет проходит сквозь горы, у которых загружена только ближняя сторона.
13. ✅ **ISLANDS / GROUND-MATERIAL** (2026-12-22)
   - **ISLANDS:** отрезанная земля падает. Воркер разбирает столбцы вокруг разреза на сплошные отрезки, заливкой находит не связанные с коренной породой, вырезает их (`VividVoxelEdits::remove_runs`, формат `VFE4`) и отдаёт `RigidBody3D` из выпуклых блоков. Тело отпускается, когда все чанки показали вырез. Крошки в воздухе — те же острова, старые сохранения чистятся при загрузке.
   - **SKIN:** отрезанный кусок не падал: отсчёт ровно на поверхности кисти имел плотность 0, мешер строил плёнку без толщины, она держала тело. Кисть теперь на 2 мм шире. Тест `edits.cut_column_matches_grid`: модель отрезков совпадает с сеткой в каждом отсчёте.
   - **STIR:** лежащий кусок не просыпался, когда под ним копали. Тест — `debris_smoke.gd`.
   - **GROUND-MATERIAL:** 6 материалов; сыпучее (угол осыпания) после удара оползает конусом.
   - **CUT-EPOCH:** снег в свежем кратере: срез несёт время удара, покров старше среза на нём не рисуется.
   - **EDITOR-EMPTY:** пустой мир в редакторе при первом открытии: высоты считали воркеры, а редактор не забирал результат.
   - **Замер** (RTX 4050, 1600×900, срез 150×150 м, упал кусок 5875 т): поиск 50–110 мс на воркере, кадр в среднем 7 мс (vsync 144), единичные кадры 23–50 мс.
14. ✅ **DEBRIS-PERF / MINIMAP** (2026-12-22)
   - **SETTLE:** улёгшийся кусок становится статичным через 0.6 с; правка рядом будит его и всё, что с ним пересекается (`VividDebris::_stir`).
   - **Падение сразу:** крупный кусок замораживался, если хоть край был над незагруженным чанком; теперь важна только его середина. `gravity_scale` по умолчанию 1.5: при честных 9.8 гора падает на вид медленно.
   - **По частям:** тела создаются по ~2 мс за кадр, земля теряет их одной правкой в конце; дальняя опора — одна карта за кадр. Крошки меньше 4 м³ тела не получают. Оболочек до 3×3 блоков вместо 5×5, тел до 32 вместо 48.
   - **COW:** вырезанные отрезки (`removed_`) общие между копиями, клонируются при записи; сетка считается по снимку, без блокировки главного потока.
   - **MINIMAP:** `VividMinimap`, картинка из генератора на воркере; вырытое игроком на ней не видно. Метки — группы `enemy`, `pickup`, `extraction`.
   - **Замер** (повтор 23 разрезов из лога пользователя, без vsync): было 200–290 FPS, p99 15–23 мс, физика 4–7 мс, после разрезов 35–40 тел не спят; стало 244–324 FPS, p99 9–16 мс, после разрезов ~400 FPS, p99 ~4 мс, не спят 2–7.
   - **Осталось:** перенос игрока далеко (телепорт) — кадр 50–210 мс: сохранение и снос чанков идут сразу в одном кадре. Упавшие куски не сохраняются (режутся — п.15).
   - **OBSERVER-HEAT:** в полёте перегрузка не остывала и каст был заперт: `_physics_process` выходил до `_update_magic`. Тест в `world_smoke.gd`.
15. ✅ **PIECE-VOXELS / EDIT-LAYER** (2026-12-22)
   - **PIECE-VOXELS:** кусок хранит свою плотность в системе места, откуда отломился. Любая кисть переводится туда, вычитается, связные части становятся отдельными телами (до 12). Лезвие режет чисто; удар-сфера раскалывает хрупкое на осколки (`shard_size` материала; 0 — не колется). Крошка мельче 4 м³ исчезает.
   - **EDIT-LAYER:** правки умеют добавлять землю: слои на столбец `{y0, y1, время, solid}`, порядок по времени — рез снимает только то, что было до него. Формат `VFE5`. Тесты `edits.layer_*`.
   - **Слияние:** материал с `merges` (земля, пыль) после покоя вливается в рельеф кучей и перестаёт быть телом. Камень не сливается.
   - **Отпечаток:** твёрдый кусок, потерявший больше 4 м/с, вдавливает мягкий грунт (`softness`), по краю остаётся валик.
   - **CLEAN-CUT:** срезанное опускается на толщину реза без толчка; дальше решают трение и уклон: съедет или останется.
   - **Коллизия:** в покое — точный треугольный меш по блокам (включается по блоку за кадр), в движении — выпуклые оболочки. Ошибка у лежащих кусков 0 м (было до 5 м), у движущихся местами до нескольких метров.
   - **COARSE_GROUND** (слой 8): куски радиусом от 8 м опираются на грубую сетку земли.
   - **Пробуждение:** правка будит только куски у места правки; лежащие сверху будит сам кусок, если сдвинулся.
   - **Замер** (те же 23 разреза, 1152×648 в кадре, без vsync): до 48 тел, физика 1.3–3.9 мс на шаг, 200–310 FPS во время разрезов, ~350 после. Удары по крупным кускам — 275–300 FPS. Отдельные кадры 25–60 мс, при телепорте ~200 мс.
   - **Осталось:** раскол от падения; куски не сохраняются; какие материалы колются — решение по дизайну, меняется в `resources/ground/*.tres`.
   - Тест `game/tests/pieces_smoke.gd` (входит в `check.sh --smoke`).
16. ✅ **SUPPORT / PART / HM-SPIKES** (2026-12-22)
   - **MARKS-BAKE (фриз до 8.5 с):** список разрезов куска (`marks`, нужен только шейдеру) копил одну кисть по разу с каждого чанка, после 512 записей запекался в миллионы отсчётов на воркере, а потом ещё до 1.2 с освобождался на главном потоке. Теперь без повторов и не больше 64 новейших (`keep_newest`).
   - **EVICT-WAIT:** выгрузка чанка ждала всех воркеров, в том числе разрезающих обломки. Воркеры со своей копией данных (обломки, дальняя земля, миникарта) считаются отдельно (`background_in_flight`), их ждёт только снос менеджера.
   - **HM-SPIKES (пики в редакторе):** `carve_height` сама спускалась по кистям не глубже 8 шагов: холм, срезанный слоями больше, оставался иглами. Теперь ответ даёт `cut_column`. Пещерная пустота над обвалом (отсчёты, которые в «убрано» не попадают) тоже считалась породой — тонкая корка над обвалом теперь воздух. Тесты `edits.many_slices_height`, `edits.cave_air_is_no_needle`.
   - **SUPPORT** (заменено на STATICS, п.17)**:** земля, висящая дальше, чем держит материал (`span` в `resources/ground/*.tres`), отламывается у корня. Путь до опоры считается по отрезкам столбцов: тонкое место стоит дороже, толстое дешевле. Слишком тонкий для своей высоты столб падает набок.
   - **PART:** лезвие делит обломок по плоскости и ничего не съедает (раньше исчезала вся толщина реза, 2 м). Рез не насквозь остаётся прорезью.
   - **Щебень без тела:** кускам сверх 16 за раз тело не создаётся, их земля осыпается вниз (раньше исчезала). Мелкие осколки остаются у соседа.
   - **SKIRT-SLIT:** юбка чанка свисала в прорезь полосатой стенкой шириной 32 м. Юбка идёт только внутрь породы. Тест `sn.skirt_keeps_slit_open`.
   - **SAVE-SEED:** очередь записи высот писала в папку *текущего* сида: после смены сида до 60 чанков прежнего мира оказывались в сохранении нового (ступени до 50 м). Запись несёт свой сид; при удалении папки мира его очередь выбрасывается.
   - Редактор пишет лог в `vividflux.editor.log`: два процесса затирали один файл.
17. ✅ **Правдоподобное разрушение** (2026-12-22, ветка `feat/debris-believable`). Снимать до/после: `game/tests/debris_film.gd` + `tools/film_sheet.py` (две камеры, листы кадров, масса, бодрствующие тела, висящая земля).
   - **EDIT-STORE / FAR-EDITS (вдали рисовался мир до правок):** правки жили в узле чанка и умирали с ним. Теперь одна копия на чанк в `VividTerrainPersistence`, правка достаёт и незагруженные чанки, дальняя оболочка её показывает.
   - **SEAM-HEAL:** соседние чанки, помнящие разное, сверяются при загрузке.
   - **EDIT-REWIND (задел под перемотку):** у каждой правки, выпавшего отрезка и слоя есть время мира (`VFE6`), `VividVoxelEdits::rewind(time)` возвращает землю на этот миг. Продолжение — `REWIND.md`: назад идут и обломки, и вода.
   - **BLADE:** лезвие — плоскость без толщины: ничего не съедает, верх не проседает. Раньше рез имел 1.6–2 м.
   - **BLOW:** удар несёт импульс, разлёт и место; скорость и вращение куска выводятся из массы, плеча и импульса. Свежий срез скользкий (SLICK), пока кусок не сдвинулся.
   - **STATICS вместо `span`:** земля держится, пока изгиб от её веса меньше прочности материала (`strength`, МПа): важны толщина, длина и вес. `vivid_ground_statics`, чистый C++.
   - **SLUMP:** почва оползает до угла откоса слоями по 0.12 с, сохраняя объём; под ней остаётся порода (`VividBiomeData::soil_depth_at`).
   - **STIR (кучи не засыпали ~10 с):** разбуженный кусок не спал 3 с после каждой правки рядом. Теперь — только пока не готов новый коллайдер.
   - **LANDING:** крупный кусок раскалывается от удара о землю, если скорость больше порога материала; порог ниже у больших.
   - **FISSURE:** лезвие, ничего не отделившее, оставляет клиновую трещину, бегущую от удара 90 м/с. Сигнал `VividFissures.fissure_opened(at, along, normal, width, depth)` — место для искр, лавы, ветра.
   - **GIANT:** срез через весь массив 500×500 м: поиск по плиткам в несколько потоков, большой кусок собирается до 14 блоков с плоскими гранями. Предел 600 000 столбцов.
   - **BURIED / исчезновения:** кусок, вдавленный под поверхность, остаётся; кусок на глазах не удаляется, при пределе (160) уходит самый мелкий невидимый, запись в логе.
   - **REMOVED-AGAIN:** вырез в столбце, где землю уже вырезали и потом насыпали заново, молча пропускался: одни и те же крошки отламывались каждый кадр без конца, почва не доосыпалась (яма: нависало 296 м³, стало 29). Тест `edits.removed_again`.
   - **HEAP-CHECK:** куча, влитая в землю, считается по снимку; землю под ней могли вырезать. Каждая новая куча проверяется на опору.
   - **Рывки:** осколки собираются по нескольку за кадр невидимыми и встают на место разом; точный коллайдер строится, когда кусок лёг; дальняя опора — до 2 мс за вызов.
   - **Замер** (RTX 4050, 1600×900, без vsync, p99 / худший кадр, мс): удары по холму 5.2 / 23.6, по груде скал 5.6 / 27, подкоп 5.0 / 34.1, раскол куска 4.5 / 34.7, срез горы 122 000 т 10.2 / 20.8 (был один кадр 50), срез 150×150 м в мире 3716 — 14.8 / 18.9 (в нём сразу падает около 80 старых висящих кусков).
   - **Одиночные кадры 24–35 мс** бывают и когда ничего не происходит (24 мс на пустой сцене). Без отрисовки (`--headless`) на тех же сценах худший кадр 8–13 мс, значит, это сторона отрисовки, а не обломки. Причина не найдена.
   - **Осталось:** p99 при 100+ телах в движении (10–15 мс); одиночные кадры 24–35 мс; куски не сохраняются и не отматываются; вмятины и пунктир снега по кромке среза; тонкие острые осколки.
18. ✅ **Вторая волна по отзыву** (2026-12-22, та же ветка). Повтор сессии автора: `debris_film.gd -- scene=session world=3716 at=-10,130` (на копии мира), подскоки и мигание считаются каждый физический шаг.
   - **ONE-COLLIDER:** у куска были два коллайдера (оболочки в движении, точная сетка в покое); каждая смена сдвигала поверхность на метры, лежавшее в ямке выстреливало. Теперь одни оболочки на всю жизнь, подогнанные делением там, где они захватывают больше воздуха. Смен формы: 21 → 0.
   - **SUPPORT-TEST:** правка рядом не будит лежащий кусок, а проверяет, на чём он лежит. *Заменено на PROPS, пункт 25.*
   - **Гора не отделялась:** щебень из `pile_at` ложился в щель под соседней колонкой и сшивал срез; порода блока судилась по одной средней колонке. Срез, кончившийся внутри горы, рвёт её вверх по краям (BREAK-UP).
   - **Гора ждала 4 с** (аварийный предел): ждали коллайдеров, которые ей не нужны, и ревизий, которых никто не заказывал (`asked_edit_revision`). Теперь ~0.5 с. Очередь коллайдеров честная (COL-FAIR).
   - **Грубая земля** у обрыва лежала клином внутри блока и выталкивала его: клетки 2 м у обрывов, стенка отступает (для глыб больше не нужна, см. 19).
   - **SQUEEZED / EASE-OUT:** столкновение не даёт скорости из ничего (было до 439 м/с); нарисованный кусок плавно догоняет скачок тела. Намеренно толкать кусок — только через `VividDebris::_push`.
   - **Дальняя земля** проверяется `far_smoke.gd` (срезать гору, уйти на 640 м, сверить вершины; то же после перезапуска).
   - **Замер сессии** (RTX 4050, 160 кусков, сотня в движении): p99 12, худший 22–29 мс. Обычные сцены: p99 5–10, худший 18–32.
   - **Осталось:** p99 до 10 мс при сотне движущихся камней (это шаг физики); куски не сохраняются: после перезапуска от срезанной горы остаётся только срез.
19. ✅ **Большие тела — свой решатель (BLOCKS)** (2026-12-22, та же ветка). `src/nodes/terrain/vivid_blocks.{h,cpp}`, тесты `blocks.*`.
   - **Причина:** глыба в 1,27 млн т поднималась на 5,8 м при скорости 0,00. Камни ни при чём: оболочки и грубая земля расходятся с плоскостью среза на метры, глыба рождалась с перекрытием, Jolt убирал его подъёмом.
   - **Модель:** точки поверхности куска (по одной на участок) против настоящих вокселей земли (`LandTile`, читается воркером) и других глыб. Перекрытие, бывшее при рождении, силы не даёт (`Touch::allow`). Трение покоя и скольжения, момент инерции по вокселям, центр масс.
   - **Проверено формулами:** лежит при tg a < mu; скользит с g(sin a - mu cos a) (6,70 м против 6,63); опрокидывается при b/h < tg a; падает, когда центр масс за опорой.
   - **CRUSH:** касание держит не больше прочность x площадь (`strength` x 10 МПа, зажатый со всех сторон грунт — до 2,57 раза больше, Прандтль). Тонкий гребень под глыбой сминается, порошок уходит в пустоты рядом, глыба ложится подошвой. Сцена `edge`: вершина 60 тыс. т на гребне 4 м опускается на 3,9 м.
   - **Для Jolt глыба кинематическая:** камень её не сдвинет. Глыба — от `BIG_RADIUS` и `BIG_SAMPLES`; `freeze` у неё всегда true, покой = `FREEZE_MODE_STATIC`. Скорость — `VividDebris::_velocity`, положение — `Piece::block.at` (из движка не читать).
   - Слой `COARSE_GROUND` убран: он был нужен только глыбам.
   - **Замер** (p99 / худший, мс): сессия 11.2 / 19.8, срез горы 9.0 / 22.9, удары по куску 5.1 / 26.1, гребень 5.7 / 10.2.
   - **Осталось:** камень не передаёт глыбе импульс, даже крупный.
20. ✅ **Рывки от сохранения правок (SAVE-WORKER)** (2026-12-23, `fix/edit-save-hitch`).
   - **Причина:** чанк, ушедший из радиуса, писал свои правки на главном потоке: serialize ~20 %, ZSTD ~57 %, диск ~23 %; 3–20 мс на изрытый чанк, а выгружается их целый ряд. Один и тот же чанк переписывался целиком до 114 раз за 5 минут.
   - **Теперь:** одна запись за раз, на воркере, из снимка. Один писатель и держит порядок: старое состояние не ляжет поверх нового. Выгрузка чанка не пишет ничего — хранилище живёт в `VividTerrainPersistence`, очередь дойдёт. Чанк пишется не чаще раза в 10 с (по логу сессии 200 → ~94 МБ). Чанки рядом с игроком теперь тоже пишутся по ходу игры: раньше при падении терялось всё, что вокруг.
   - **Гарантии:** запись несёт свой путь (сид); `saved_revision` меняется после успеха, неудача повторяется; выход и смена сида ждут текущую запись и дописывают остальное; `forget_edits` вызывается ДО удаления папки мира. Файл заменяется переименованием (`VividWorldSaveSystem::replace_file`), `io_mutex` воркер не берёт. От отключения питания не защищает: кэш диска не сбрасывается.
   - **COW-EDITS:** запечённые точки (`overrides`) общие у копий, как `removed_`: снимок копировал десятки тысяч записей на главном потоке, поиск висящих кусков (`VividDebris::_dispatch`) ждал из-за этого до 150–650 мс на синтетическом изрытом мире.
   - **Замер** (`edit_persist_smoke.gd -- dig quiet`, headless, 144 к/с, по 2 прогона, до → после): p99 кадра 162–173 → 8 мс; худший 248–267 → 18–19; кадров дольше 33 мс 131–134 → 0; выгрузка 59–72 → 2–3 мс. В кадрах обе правки вместе, в выгрузке — только запись.
   - Тесты: `save.*`, `edits.snapshot*`; `seedhop` в `check.sh --smoke`.
21. ✅ **Материал земли пересобирался каждый кадр (GROUND-PARAM)** (2026-12-23, `perf/frame-cost`).
   - **Причина:** `VividGroundTraces` каждый кадр заново ставил `trace_map` — ту же самую текстуру. Для движка это новый набор ресурсов материала и обновление всех, кто им нарисован; с временным сглаживанием (TAA, FSR 2) ещё и второй проход по земле за векторами движения.
   - **Теперь:** `VividTerrainManager::set_ground_parameter` отдаёт материалу значение, только если оно изменилось.
   - **Замер** (рендер, 1920×1080, FSR 2 native, изрытый мир автора, без vsync): CPU рендера 1.47 → 0.34 мс, подготовка кадра 0.20 → 0.01, вызовов отрисовки 83 → 42. Кадр теперь держит GPU: ~2.7 мс, из них FSR 2 native ~1.5; с SMAA GPU 1.4 мс, с FSR 2 quality 2.0.
   - `[PERF]` показывает ещё `player`, `traces`, `weather` и число draws / objects / bodies.
   - Кадр ~9 мс в сессии автора 2026-12-22 воспроизведён с кучей обломков: п. 22.
   - **Следующий по цене:** коллайдеры после среза, `body_set_space` в `build_shape` (Jolt строит форму на главном потоке, бюджет 1.5 мс на кадр).
22. ✅ **Куча обломков съедала кадр (BLOCKS-WORKER)** (2026-12-23, `perf/frame-cost`).
   - **Причина:** решатель глыб шёл на главном потоке, пары искал перебором, и куча не засыпала: вмятина правила землю, земля строилась заново и будила соседей. Медленный кадр требовал до трёх шагов за раз и становился ещё медленнее.
   - **BLOCKS-WORKER:** шаг глыб целиком на воркере (`BlocksJob` владеет всем, что читает), главный поток забирает готовое (`_take_blocks`). Глыба, которую он тем временем сдвинул или остановил (`Piece::handled`), остаётся как он сказал. Не хватает 12 мс воркера: куча падает медленнее, кадр цел.
   - **Решатель:** списки соседей, независимые кучи решаются порознь, поиск касаний на нескольких потоках; результат бит в бит как на одном (`blocks.threads_change_nothing`).
   - **GROUND-WORKER:** грубую землю под камнями читает воркер; коллайдер ставится, только если грани изменились.
   - **CRUSH-ONCE:** вмятина пишется в землю, когда глыба почти встала или ушла на 2.5 м, а не по пути.
   - **Сон:** порог покоя растёт с временем бодрствования (до 3 раз); лежащую глыбу будит только удар заметно сильнее её обычной нагрузки (`Piece::load`).
   - **Замер** (средний кадр кучи / p99, мс; 1920×1080, FSR 2 native, без vsync, гора у (98, 176); между прогонами до ±30 %): 4 с срезов 10.3 / 27.6 → 3.4 / 8.8; 18 с срезов 68.7 / 94.7 → 8.8 / 28.2. Плавность падения не хуже прежней.
   - **GPU** (`--gpu-profile`, спокойный мир, ~2.9 мс): FSR 2 native 1.5, непрозрачное 0.8, тени 0.25.
   - Пики при срезе — п. 23. ~200 мс в `_dispatch` — это проверка земли при загрузке изрытого мира (0.5 с от старта: 78 чанков правок читаются с диска в одном кадре), а не первый срез. Исправлено: п. 27, EDITS-AHEAD.
23. ✅ **Земля и куски ломаются по прочности; ходьба над щелью; рывки при срезе** (2026-12-23, `perf/frame-cost`).
   - **COHESION.** Щель 18 м за секунду «заживала» до 6.6 м: SLUMP знал только угол осыпания, то есть вёл себя как сухой песок. Теперь у почвы есть сцепление: откос стоит до критической высоты Кульмана H(β) = 4c/γ · sinβ·cosφ / (1 − cos(β − φ)), для стенки это 4c/γ · tan(45° + φ/2); выше неё съезжает клин над плоскостью (β + φ)/2. c берётся из `strength`, рыхлая насыпь сцепления не имеет.
   - **BEND.** Глыба ломается от изгиба. У формы до 28 сечений (`vivid_blocks::cut_up`); каждый 4-й шаг момент в сечении складывается из опор, веса и инерции, напряжение = момент / момент сопротивления. Больше прочности — раскол: скала на плиты шириной ~1.6 вылета, который она держит, почва рассыпается кучей. Для ровной плиты это 3ρgL²/h: скала толщиной 2 м держит вылет ~5 м. В свободном падении изгиба нет.
     - Обе стороны сечения должны дать один момент; берётся меньший: невязка сил на длинном плече даёт ложный изгиб.
     - Обрубок короче толщины балкой не считается, иначе толстая глыба «ломалась» по углам.
     - Опоры решателя верны для движения, но не для изгиба: вес сначала ложится на ближайшую опору (`lean`), остаток момента раскладывается ровно.
   - **Упрощено:** нет растяжения, сдвига и накопленных трещин; прочность в изгибе = `strength` × 1.5 (`SNAP_STRENGTH`, подобрано). Куски мельче глыбы (Jolt) не гнутся: тонкие лишь легче трескаются при ударе о землю.
   - **Рыхлая земля, целиком лежащая на горизонтальном разрезе, остаётся на месте** — так задумано раньше, падать ей некуда.
   - **STRIDE.** Щель до 1.6 м игрок перешагивает: под серединой пусто, а по обе стороны есть край — стоит на высоте между ними. **BURIED-ALIVE:** кого засыпало, поднимает на поверхность (`VividTerrainManager::lift_out`; врагам пока не подключено).
   - **Рывки при срезе:**
     - COL-ONCE: `commit_collider` менял формы у тела в мире, и движок пересобирал составную форму на каждую. Тело вынимается из мира на время правки: худший commit 6.8 → 0.5 мс.
     - COW-TILES (`vivid_column_table.h`): запись одного столбца копировала всю таблицу слоёв чанка, если её держал снимок воркера. Теперь копируется плитка: слои 2.8 → 0.65 мс.
     - FRAME-SHARE: у сеток, коллайдеров, кусков, осыпи и дальней земли общий бюджет кадра 3 мс (`take_turn` / `share_left`); отложенная очередь ждёт не больше 3 кадров.
     - SPARSE-SPIN: `process_pending_sparse_free` возвращал запись «на следующий кадр» в очередь, которую сам же опустошал, и вешал игру навсегда: заявку на чанк снимает главный поток. Ловушка старая, FRAME-SHARE сделал её частой (телепорт от свежего среза; нашёл `far_smoke`). Теперь каждая запись — раз в кадр.
     - FREE-UNSEEN: сцена, созданная и удалённая без входа в дерево, роняла игру: чанки у менеджера уже есть, дети удаляются до деструктора, а `begin_shutdown` ходил по ним из него. Теперь он идёт по `NOTIFICATION_PREDELETE`. Это и был «редкий» сбой проверки ресурсов.
     - Сетки кусков и дальней земли собирает воркер (`ArrayMesh`, которого больше никто не видит).
   - **Замер** (срезы 9 с, 1600×900 в видимом окне, без vsync, мир автора; было — `ef99b65`; по два прогона): худшие кадры (p99) среза 15–18 → 12–13 мс, кучи 16–29 → 12–14 мс. Средний кадр при срезе ~3 мс, как и был.
   - **Источники:** σ = M / W — Wikipedia, Euler–Bernoulli beam theory (открыто); Salençon 2024, doi 10.5802/crmeca.276 (открыта аннотация): классическая высота стенки годится, пока прочность на растяжение не близка к нулю; arXiv 2305.06291 (аннотация): у консоли под своим весом изгиб главный. Формула Кульмана и 3ρgL²/h — из курса механики по памяти, проверены тестами на согласованность.
   - **Проверка:** `statics.culmann`, `statics.trench_stands`, `blocks.sheet_snaps_over_a_cliff`; `tests/walk_smoke.gd`; съёмка `tools/play.sh -s res://tests/debris_film.gd -- scene=sheets mat=rock`.
24. **Физика земли: что слабо и что дальше** (оценка 2026-12-23, сверено с кодом; порядок — предложение, не решение автора).
   - **Держится хорошо:** глыбы от 8 м (свой решатель: вес, трение, центр масс, опрокидывание, смятие опоры, излом), навесы и осыпь по прочности, срез без потери материала, правки сохраняются.
   - **Слабо, по важности для игры:**
     1. **Разрушение без пыли и звука.** Частиц и звука у обломков нет вообще (частицы есть только у погоды). Без них верное движение выглядит игрушечным, и масштаб не читается. Туда же — бегущий фронт разреза, который должен прятать расчёт (`SPELLCRAFT` §11).
     2. **Обломки никого не ранят.** Упавшая глыба не наносит урона ни игроку, ни врагу: `take_damage` зовут только удар, луч и враг.
     3. **Враги не знают новых правил ходьбы.** Перешагивание щели (`VividPlayer::_step_over_crack`) и подъём засыпанных (`VividTerrainManager::lift_out`) есть только у игрока.
     4. **Почва от горизонтального среза не двигается:** срезанный пласт лежит, пока его не толкнут. Правило старое и намеренное, но удара не видно. Путь «почва рассыпается от излома» в съёмке ни разу не сработал, проверен только тестом на скале.
     5. **Куски меньше 8 м не гнутся** (Jolt, жёсткое тело): тонкая плита 5 × 1 м пролежит на одном краю. Они лишь легче трескаются от удара о землю.
     6. **Излом упрощён:** нет растяжения, сдвига, накопленных трещин и ударной волны; сечения только прямые, 4 направления × 7 мест. `SNAP_STRENGTH`, `SNAP_SHARDS`, `strength` почвы подобраны на глаз.
     7. **Куски не сохраняются** (TECH_STATUS §5 п. 36): после выхода упавшая вершина исчезает. Нужны постоянные ID (п. 33).
     8. **Рез обрывается у края загруженных чанков**, ~128 м (п. 37): главное препятствие для удара на сотни метров.
   - **Рывки, что осталось:** создание тела из ~32 оболочек до 3 мс; ~200 мс при загрузке изрытого мира — исправлено, п. 27; худшие кадры среза 12–13 мс — цели 144 FPS (6.9 мс) ещё нет.
   - **Предлагаемый порядок:** проверка автором руками → пыль, звук, фронт (1) → урон и ходьба врагов (2, 3) → почва и средние куски (4, 5) → сохранение кусков (7) → дальний рез (8).
   - **Как судить:** `tools/play.sh -s res://tests/debris_film.gd -- scene=… mat=…` и глаза автора. Зелёные тесты говорят, что формула соблюдена, а не что это красиво.
25. 🟡 **Большие пласты: сон кучи, пузырь, раскол, снег** (2026-12-23, `feat/ground-big-slabs`; замечания автора после игры).
   - **Стенд:** `tools/play.sh -s res://tests/debris_film.gd -- scene=slabs world=3716 at=0,120 perf` на копии мира автора, итог — `tools/ground_perf.py <frames.csv> <vividflux.log>`.
   - **Показ форм.** 30–60 мс на кусок у автора — это **Debug → Visible Collision Shapes**, включённый в редакторе: сетка на каждую оболочку. Теперь одна сетка линий на тело, с воркера; оболочки идут прямо в физический сервер. С включённым показом: худший вызов 36.6 → 3.3 мс, отрисовок 3256 → 514.
   - **PROPS** (вместо SUPPORT-TEST). Кусок, ложась, запоминает точки, на которых лежит, и будится, только когда их не хватает вокруг середины. Раньше любое шевеление рядом звало пробное движение (до 17.6 мс), а глыбы будило вовсе без проверки. Опору в земле щупать вглубь по нормали касания, не вниз.
   - **DRIFT.** Покой — ещё и «не сошёл с места 1.2 с»: дрожь и ползучесть в куче порога скорости не проходят никогда.
   - **ROOM.** Больше 120 кусков — мельчайшие лежащие сливаются с землёй, по нескольку за раз; раскол считает, сколько кусков ещё родится (`_expected`). На пределе 160 куски исчезали на глазах.
   - **PULL.** `VividGravityZone` при появлении, движении и уходе зовёт `VividTerrainManager::pull_changed`: лежащее отпускается. Глыба чувствует зону по доле массы внутри.
   - **Раскол от удара:** скорость берётся за последние шаги (`peak`), а не за один; порог размера 60 → 30 м³.
   - **Дальняя оболочка:** её гнала осыпь (шаг раз в 0.2 с), а не вмятины. Теперь не чаще раза в 1.5 с, если никто её не ждёт (`hurry`).
   - **Снег и влага** на обломках — по нынешней нормали и высоте, рисунок породы — по прежнему месту. Только вид: веса и скольжения снег не меняет.
   - **Замер** (40 с, показ форм выключен; до — один прогон, после — три): p99 15.5 → 9.2–9.6 мс; кадров дольше 16.7 мс 82 → 7–23; бодрствуют на 35-й секунде 75 → 2–7, на 40-й 76 → 2–15; худший вызов обломков 17.6 → 3.3 мс (создание до 3.2, удар до 3.3 — чуть выше цели 3).
   - **Не добито:** за 40 с куча не замирает совсем, последние куски ещё шевелятся; «driven» 204 → 47–56, но не ноль.
   - **Не объяснено:** одиночные долгие кадры, при которых все наши участки короче 7 мс. Худший кадр по прогонам: до 50, после 189, 20 и 42 мс. Были и раньше, есть и в логах автора (15–40 мс). 189 мс встретился один раз и не повторился.
   - **Свои допущения:** 0.12 м сдвига опоры, 1.2 с покоя, предел 120 — подобраны. **Источник:** box2d.org, Simulation Islands (открыт); правило сфер Jolt — по выдержке из документации в поиске.
   - **Проверка:** `tests/bubble_smoke.gd`.
26. Далее — план производительности TECH_STATUS §4 (воксели только где нужно → occluder'ы/тени/visibility_range → GPU-срез → брики меша).
27. ✅ **Ночь 2026-12-25** (`chore/night-water-perf`; вода — `WATER.md`, OPEN-WAY).
   - **LOD-GRID-Y.** Грубая сетка (шаг 2 и 4) начиналась на высоте, не кратной шагу, и у соседних чанков вершины на границе не совпадали: 62 из 283 при шаге 2, 32 из 135 при шаге 4. Юбка прятала щель. Начало сетки теперь кратно шагу. Тесты `ground.grid_bounds`, `ground.seam_is_closed`.
   - **EDITS-AHEAD.** Файлы правок читают и распаковывают воркеры заранее, поиск оторванной земли ждёт их. Худший кадр после старта в изрытом мире автора (копия): 717–741 → 272–289 мс.
   - **SMALL-SAVES.** Часы мира, `water.json` и `blows.log` пишет один воркер по очереди: запись часов 2.2 → 0.3 мс раз в 10 с. `finish_writes()` — перед чтением, удалением мира и выходом.
   - **OLD-LAYER.** Чанк менял воксельный слой, старый слой в том же кадре видел заявку нового и ждал всех воркеров: 6–11 мс на каждом новом ряду чанков. Ждёт только действующий слой.
   - **Отмотка на волосок.** Время удара сравнивалось как `float`: миг чуть раньше удара округлялся до самого удара, и удар оставался в земле (через час игры шаг `float` 0.2 мс, через сутки 8 мс). Сравнивается как `double`. Тест `edits.undo_a_hair_before`.
   - **`perf_tour.gd`, 1152×648, по два прогона** (средний / p99, мс): stand 1.69 / 2.7 → 1.69 / 2.6, run 1.78 / 3.3 → 1.76 / 2.9, dig 2.08 / 5.1 → 2.06 / 5.0, slide 2.55 / 6.7 → 2.51 / 6.8, вода и дождь 1.6–1.7 / 2.4–2.9. В обычных сценах разница в пределах разброса; выигрыш — загрузка и рывки на границах участков.
   - **Видеокарта** (`--gpu-profile`, slide, lake, rain; 45 отчётов): 1.4, худший 1.7 мс, из них непрозрачное 0.55, глубина 0.07–0.21, тени 0.15–0.19, прозрачное с водой 0.16–0.18.
   - **Осталось:** тело куска ~2 мс при входе в мир (32 оболочки, по одному за кадр); первый кадр запуска ~360 мс.

---

*Единственный источник порядка работ по ландшафту. Отмечать статус по мере закрытия пунктов.*
