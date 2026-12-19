# VividTerrainManager Decomposition Plan
**Date**: 2026-01-06  
**Goal**: Split ~2000 LOC God Object into focused subsystems  
**Strategy**: Evolutionary split, NOT rewrite

---

## Phase 0 — Inventory Summary

### Current State
`VividTerrainManager` (2201 LOC) mixes:
- **Streaming/Lifecycle**: `active_chunks`, `spawn_chunk()`, `despawn_chunk()`, `update_streaming()`
- **Generation Pipeline**: `generation_queue`, `background_generation_queue`, `process_background_queue()`
- **Voxelization/LOD**: `voxelization_queue`, `lod_upgrade_queue`, worker task dispatch
- **Collision**: `update_collisions()`, throttling logic
- **Caches**: `heightmap_cache`, `edge_height_cache`, multiple mutexes
- **Persistence**: `save_system`, `enqueue_save_job()`, `deferred_job_queue`
- **Editor/Debug**: `force_editor_refresh()`, `regenerate_all_visible_chunks()`

### Already Extracted Components (Good!)
✅ `VividTerrainChunkPool` — chunk pooling  
✅ `VividVoxelizationDispatcher` — voxelization queue + worker coordination  
✅ `VividLodUpgradeDispatcher` — LOD upgrade queue + worker coordination  
✅ `VividTerrainCollisionManager` — collision throttling + updates  
✅ `VividWorldSaveSystem` — file I/O, metadata, biome validation  
✅ `VividTerrainStreaming` — streaming logic (PARTIAL, not integrated yet)

### Threading Model
- **Main thread only**: `active_chunks` lifecycle, scene tree ops, Godot API
- **Worker threads**: Voxelization/LOD tasks (CPU-only, no Godot API)
- **Command queues**: Worker → Main via result queues (no `call_deferred` from workers)
- **Current mutex count**: ~10 (target: 2-3 after consolidation)

---

## Phase 1 — Design the Split

### Target Architecture (Facade + Subsystems)

```
VividTerrainManager (Facade, ~500-700 LOC)
├── VividTerrainStreaming*      — spawn/despawn, visibility radius
├── VividTerrainGenerator       — generation queues, background finalize
├── VividTerrainCollisionManager* — collision throttling, shape policy
├── VividTerrainPersistence     — save/load, deferred I/O
├── VividVoxelizationDispatcher* — voxelization queue (exists)
├── VividLodUpgradeDispatcher*  — LOD upgrade queue (exists)
└── VividTerrainChunkPool*      — chunk pooling (exists)
```

*Already extracted, needs integration

### Ownership & Responsibility Map

#### 1. VividTerrainManager (Facade)
**Owns**:
- `active_chunks` (HashMap<Vector2i, VividTerrainChunk*>) — **main thread only**
- `biome_data`, `terrain_material`, `seed`, `chunk_size` — configuration
- All subsystem references (composition)
- `heightmap_cache`, `edge_height_cache` — **shared state, manager owns**

**Responsibilities**:
- GDScript API exposure (`_bind_methods`, exported properties)
- Orchestration: calls subsystems in `_process()`, `_ready()`, `_notification()`
- Configuration changes: `set_seed()`, `set_render_distance()`, `set_chunk_size()`
- Thin wrappers: delegates to subsystems, doesn't implement logic

**Does NOT**:
- Implement generation logic → `VividTerrainGenerator`
- Implement streaming logic → `VividTerrainStreaming`
- Implement collision logic → `VividTerrainCollisionManager`
- Implement persistence logic → `VividTerrainPersistence`

#### 2. VividTerrainStreaming (Extracted, Needs Integration)
**Owns**:
- Spawn/despawn logic
- Visibility radius calculation
- Throttled spawn/despawn queues

**Calls**:
- `chunk_pool->acquire_chunk()` / `release_chunk()`
- `voxel_dispatcher->queue_voxelize_chunk()`
- Manager for: `biome_data`, `terrain_material`, `add_child()`, `remove_child()`

**Thread boundary**: Main thread only (scene tree ops)

#### 3. VividTerrainGenerator (New)
**Owns**:
- `generation_queue` (main-thread finalize)
- `background_generation_queue` (worker results)
- `pregenerate_world()` logic
- `process_background_queue()`

**Calls**:
- Manager for: `active_chunks` lookup, `biome_data`, `heightmap_cache`
- Worker threads via `WorkerThreadPool`

**Thread boundary**: 
- Main thread: queue processing, chunk finalization
- Worker threads: background generation (already implemented)

#### 4. VividTerrainCollisionManager (Extracted, Needs Integration)
**Owns**:
- Collision throttling state
- `update_collisions()` logic

**Calls**:
- Manager for: `active_chunks` lookup, `chunk_size`

**Thread boundary**: Main thread only

#### 5. VividTerrainPersistence (New)
**Owns**:
- `deferred_job_queue` (save/cleanup jobs)
- `enqueue_save_job()`, `enqueue_cleanup_job()`
- `process_deferred_jobs()`

**Calls**:
- `save_system` (VividWorldSaveSystem)
- Manager for: `seed`, `heightmap_cache`

**Thread boundary**: Main thread only (I/O is synchronous, but throttled)

#### 6. VividVoxelizationDispatcher (Exists, Minor Changes)
**Owns**:
- `voxelization_queue`, `voxelization_result_queue`
- Dedup flags
- Worker task dispatch

**Calls**:
- Manager for: `active_chunks` lookup, `chunk_size`, `biome_data`

**Thread boundary**: 
- Main thread: queue processing, result finalization
- Worker threads: voxelization (CPU-only)

#### 7. VividLodUpgradeDispatcher (Exists, Minor Changes)
**Owns**:
- `lod_upgrade_queue`, `lod_upgrade_result_queue`
- Dedup flags
- Worker task dispatch

**Calls**:
- Manager for: `active_chunks` lookup, `chunk_size`

**Thread boundary**:
- Main thread: queue processing, result finalization
- Worker threads: LOD upgrade (CPU-only)

### Lock Hierarchy (Target: 2-3 mutexes)

```
Manager owns:
├── heightmap_cache_mutex (protects heightmap_cache + edge_height_cache)
└── chunk_data_mutex (protects active_chunks access from subsystems)

Subsystems are main-thread-only → no additional mutexes needed
```

**Rationale**: 
- All subsystems run on main thread (or use command queues for worker → main)
- Only shared state is `heightmap_cache` and `active_chunks`
- `active_chunks` is already main-thread-only in practice
- `heightmap_cache` needs one mutex for read/write from multiple subsystems

### Main/Worker Thread Boundary

**Main thread**:
- All Godot API calls (Node, SceneTree, PhysicsServer)
- `active_chunks` lifecycle
- Chunk spawn/despawn
- Collision create/destroy
- Mesh finalization (ArrayMesh creation)
- I/O (via VividWorldSaveSystem, throttled)

**Worker threads**:
- Voxelization: density grid + marching cubes (POD data only)
- LOD upgrade: mesh regeneration (POD data only)
- Background generation: heightmap calculation (if needed)

**Communication**:
- Worker → Main: Result queues (voxelization_result_queue, lod_upgrade_result_queue)
- NO `call_deferred` from workers
- NO Godot Object access from workers (except ObjectDB::get_instance for safety checks)

### Methods Staying on Facade (Thin Wrappers)

```cpp
// GDScript API
void pregenerate_world(const Vector3& player_pos);
void spawn_all_cached_chunks();
void set_biome_data(const Ref<VividBiomeData>& p_data);
void set_seed(int p_seed);
void set_render_distance(int distance);
void set_chunk_size(float size);
void set_terrain_material(const Ref<Material>& p_material);
// ... all exported properties

// Orchestration
void _process(double delta);
void _ready();
void _notification(int p_what);

// Thin wrappers (delegate to subsystems)
void update_streaming(const Vector2i& current_chunk); // → streaming_manager
void process_background_queue(); // → generator
void update_collisions(); // → collision_manager
void process_deferred_jobs(); // → persistence
void process_voxelization_results(); // → voxel_dispatcher
void process_lod_upgrade_results(); // → lod_dispatcher
```

### Migration Strategy

**Step 1**: Integrate already-extracted components
- Wire up `VividTerrainCollisionManager` in `_process()`
- Wire up `VividTerrainStreaming` in `update_chunks()`
- Keep existing code in manager, but delegate to subsystems

**Step 2**: Extract `VividTerrainGenerator`
- Move `generation_queue`, `background_generation_queue` to new class
- Move `process_background_queue()`, `pregenerate_world()` logic
- Manager keeps thin wrappers

**Step 3**: Extract `VividTerrainPersistence`
- Move `deferred_job_queue` to new class
- Move `enqueue_save_job()`, `process_deferred_jobs()`
- Manager keeps thin wrappers

**Step 4**: Cleanup manager
- Remove inline implementations
- Keep only orchestration + API exposure
- Target: 500-700 LOC

---

## Risks & Mitigations

### Risk 1: Breaking existing GDScript API
**Mitigation**: Keep all `bind_methods()` and exported properties on facade

### Risk 2: Threading regressions
**Mitigation**: 
- Each extract step compiles and runs before next
- Grep audits for worker thread violations
- No new `call_deferred` from workers

### Risk 3: Performance regressions
**Mitigation**:
- Keep throttling constants identical
- Profile spawn/despawn rates after each step
- No changes to generation formulas

### Risk 4: Circular dependencies
**Mitigation**:
- Subsystems hold raw pointers to manager (not ownership)
- Manager owns subsystems (composition)
- Use forward declarations aggressively

---

## Success Criteria

1. ✅ `vivid_terrain_manager.cpp` ≤ 700 LOC
2. ✅ Each subsystem has single responsibility
3. ✅ Threading rules maintained (no worker → Godot API)
4. ✅ `scons platform=windows target=template_debug` succeeds
5. ✅ Scene runs without crashes
6. ✅ All GDScript methods still work

---

## Next Steps

1. Review this plan
2. Begin Phase 2 — Extract in order:
   - A. Integrate `VividTerrainCollisionManager`
   - B. Integrate `VividTerrainStreaming`
   - C. Extract `VividTerrainGenerator`
   - D. Extract `VividTerrainPersistence`
3. After each step: compile + manual test
4. Final: Phase 3 facade cleanup + Phase 4 verification