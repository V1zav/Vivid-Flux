# Phase 1 — Decomposition Design for VividTerrainManager
**Date**: 2026-08-06  
**Engineer**: Senior C++ / Godot 4.3 GDExtension  
**Status**: DESIGN — awaiting approval before implementation

---

## EXECUTIVE SUMMARY

`VividTerrainManager` is ~2203 lines and violates Single Responsibility Principle across **7 distinct domains**:
1. Chunk streaming/lifecycle
2. Terrain generation pipeline
3. Voxelization/LOD upgrade
4. Collision management
5. Heightmap/edge caching
6. Persistence/deferred I/O
7. Editor/debug orchestration

**Goal**: Split into 4 focused subsystems + 1 thin facade, reducing manager to ~500-700 LOC while preserving 100% external API compatibility.

---

## CURRENT STATE INVENTORY

### Fields by Responsibility

| Field | Type | Responsibility | Lines |
|-------|------|-----------------|-------|
| `active_chunks` | HashMap<Vector2i, VividTerrainChunk*> | **Streaming** | 40 |
| `unused_chunks` | List<VividTerrainChunk*> | **Streaming** | 90 |
| `heightmap_cache` | HashMap<Vector2i, PackedFloat32Array> | **Cache** | 106 |
| `edge_height_cache` | HashMap<Vector2i, EdgeHeights> | **Cache** | 257 |
| `generation_queue` | List<VividTerrainChunk*> | **Generation** | 186 |
| `background_generation_queue` | List<ChunkGenerationData> | **Generation** | 189 |
| `voxelization_queue` | List<Vector2i> | **Voxelization** | 267 |
| `lod_upgrade_queue` | List<Vector2i> | **Voxelization** | 301 |
| `deferred_job_queue` | List<DeferredJob> | **Persistence** | 243 |
| `spawn_queue` | List<Vector2i> | **Editor** | 173 |
| `pregen_queue` | List<Vector2i> | **Generation** | 129 |
| `save_system` | VividWorldSaveSystem* | **Persistence** | 136 |

### Mutex Inventory (Current: 11 mutexes — target: 2-3)

| Mutex | Protects | Owner | Priority |
|-------|----------|-------|----------|
| `heightmap_cache_mutex` | heightmap_cache + LRU | Manager | HIGH |
| `edge_cache_mutex` | edge_height_cache | Manager | HIGH |
| `cache_mutex` | bulk cache clear | Manager | MEDIUM |
| `chunk_data_mutex` | chunk->height_data_cache reads | Manager | HIGH |
| `generation_queue_mutex` | generation_queue | Manager | HIGH |
| `background_generation_queue_mutex` | background_generation_queue | Manager | HIGH |
| `voxelization_queue_mutex` | voxelization_queue + dedup | Manager | HIGH |
| `lod_upgrade_queue_mutex` | lod_upgrade_queue | Manager | MEDIUM |
| `voxelization_result_queue_mutex` | voxelization_result_queue | Manager | HIGH |
| `lod_upgrade_result_queue_mutex` | lod_upgrade_result_queue | Manager | MEDIUM |
| `deferred_job_queue_mutex` | deferred_job_queue | Manager | MEDIUM |

### Threading Boundaries

**Main Thread Only** (Godot API):
- `active_chunks` lifecycle (spawn/despawn)
- `unused_chunks` pool management
- `add_child()` / `remove_child()`
- `ObjectDB::get_instance()` lookups
- `process_voxelization_results()` — finalize meshes
- `process_lod_upgrade_results()` — apply LOD changes
- `update_collisions()` — create/remove collision bodies

**Worker Thread** (CPU-only, no Godot API):
- `_voxelize_chunk_task()` — density grid + marching cubes
- `_lod_upgrade_task()` — compute target LOD only
- Heightmap generation (biome sampling)

**Shared State** (thread-safe queues):
- `voxelization_queue` → `voxelization_result_queue` (worker → main)
- `lod_upgrade_queue` → `lod_upgrade_result_queue` (worker → main)
- `background_generation_queue` (main → worker, main consumes)

---

## PROPOSED ARCHITECTURE

### Class Diagram (Conceptual)

```
VividTerrainManager (Facade, Node3D)
    ├── VividChunkStreamer
    │   ├── active_chunks
    │   ├── unused_chunks
    │   ├── spawn_chunk() / despawn_chunk()
    │   └── update_streaming()
    │
    ├── VividTerrainGenerator
    │   ├── generation_queue
    │   ├── background_generation_queue
    │   ├── pregen_queue
    │   ├── process_background_queue()
    │   └── generate_chunk_data()
    │
    ├── VividCollisionManager
    │   ├── collision_radius_chunks
    │   ├── hysteresis_chunks
    │   ├── update_collisions()
    │   └── throttling logic
    │
    └── VividTerrainPersistence
        ├── save_system (VividWorldSaveSystem)
        ├── deferred_job_queue
        ├── process_deferred_jobs()
        └── enqueue_save_job() / enqueue_cleanup_job()
```

**NOT extracted (stays on manager or VividTerrainChunk)**:
- `heightmap_cache` + `edge_height_cache` → **stays on manager** (shared across all subsystems, accessed by generation + streaming)
- Voxelization queues → **stays on manager** (tight coupling with worker dispatch, result processing)
- LOD upgrade queues → **stays on manager** (same reason)

**Rationale**: Extracting caches and voxelization queues adds indirection without reducing complexity. The manager already coordinates them correctly. We can revisit in Phase B if needed.

---

## SUBSYSTEM RESPONSIBILITIES

### 1. VividChunkStreamer
**Owns**:
- `active_chunks` (HashMap<Vector2i, VividTerrainChunk*>)
- `unused_chunks` (List<VividTerrainChunk*>)
- `spawn_queue` (List<Vector2i>)
- Chunk spawn/despawn lifecycle
- Streaming radius logic
- Visibility checks

**Methods**:
- `spawn_chunk(x, z, player_pos)` → creates/activates chunk
- `despawn_chunk(x, z)` → deactivates/returns to pool
- `get_unused_chunk()` → pool allocation
- `return_chunk_to_pool(chunk)` → pool deallocation
- `update_streaming(current_chunk)` → eviction + acquisition
- `get_chunk_at(world_pos)` → lookup
- `is_chunk_visible(...)` → visibility check

**Threading**: Main thread only (Godot Node API).

**Dependencies**: VividTerrainManager (facade) for biome_data, chunk_size, terrain_material.

---

### 2. VividTerrainGenerator
**Owns**:
- `generation_queue` (List<VividTerrainChunk*>)
- `background_generation_queue` (List<ChunkGenerationData>)
- `pregen_queue` (List<Vector2i>)
- `pregen_processed`, `pregen_total`
- Generation throttling constants

**Methods**:
- `start_generation()` → kickoff pregeneration
- `process_generation_queue()` → finalize chunks (main thread)
- `process_background_queue()` → consume worker results
- `pregenerate_world(player_pos)` → spiral pregen
- `generate_chunk_spiral(center_x, center_z, radius)`
- `_pregen_process_chunk(coords)` → single chunk pregen
- `generate_chunk_data(coords)` → heightmap generation
- `reconfigure_all_chunks()` → clear + regenerate

**Threading**: 
- Main thread: queue management, finalization
- Worker thread: background_generation_queue consumer (via `process_background_queue`)

**Dependencies**: VividTerrainManager (facade) for biome_data, heightmap_cache, save_system.

---

### 3. VividCollisionManager
**Owns**:
- `collision_radius_chunks`
- `hysteresis_chunks`
- `collision_frame_counter`
- Collision throttling constants

**Methods**:
- `update_collisions()` → create/remove collision bodies
- `set_collision_radius_chunks(val)`
- `set_hysteresis_chunks(val)`
- `get_collision_radius_chunks()`
- `get_hysteresis_chunks()`

**Threading**: Main thread only.

**Dependencies**: VividChunkStreamer (to iterate active_chunks), VividTerrainManager (facade) for chunk_size, player position.

---

### 4. VividTerrainPersistence
**Owns**:
- `save_system` (VividWorldSaveSystem*)
- `deferred_job_queue` (List<DeferredJob>)
- `enqueue_save_job()` / `enqueue_cleanup_job()`
- `process_deferred_jobs()`
- World directory helpers

**Methods**:
- `enqueue_save_job(coords, data)` → thread-safe
- `enqueue_cleanup_job(coords)` → thread-safe
- `process_deferred_jobs()` → main thread drain
- `get_world_dir()` / `get_chunks_dir()`
- `ensure_world_directory()`
- `save_chunk_to_disk()` / `load_chunk_from_disk()`
- `save_world_metadata()` / `load_world_metadata()`

**Threading**: 
- `enqueue_*()` → any thread (mutex-protected)
- `process_deferred_jobs()` → main thread only

**Dependencies**: VividTerrainManager (facade) for seed, heightmap_cache.

---

## FACADE (VividTerrainManager) — Post-Split

**Owns**:
- Exported properties (render_distance, seed, chunk_size, etc.)
- `biome_data` (Ref<VividBiomeData>)
- `terrain_material` (Ref<Material>)
- `player_node_path` (NodePath)
- `heightmap_cache` + `edge_height_cache` (shared caches)
- `voxelization_queue` + result queues (worker dispatch)
- `lod_upgrade_queue` + result queues (worker dispatch)
- LOD calculation logic
- Hybrid voxel mode logic
- `_ready()`, `_process()`, `_notification()` orchestration
- `_bind_methods()` proxy to subsystems

**Methods** (thin wrappers):
- `_process(delta)` → orchestrates subsystems
- `update_chunks(player_pos)` → delegates to streamer + generator
- `spawn_chunk()` → delegates to streamer
- `despawn_chunk()` → delegates to streamer
- `start_generation()` → delegates to generator
- `process_background_queue()` → delegates to generator
- `update_collisions()` → delegates to collision manager
- `pregenerate_world()` → delegates to generator
- `generate_chunk_data()` → delegates to generator
- `enqueue_save_job()` → delegates to persistence
- `process_deferred_jobs()` → delegates to persistence

**Threading**: Main thread orchestration only.

---

## LOCK HIERARCHY (Post-Split)

**Goal**: Reduce from 11 mutexes to 3-4.

### Lock Ordering (to prevent deadlock):
1. `heightmap_cache_mutex` (HIGH priority)
2. `edge_cache_mutex` (HIGH priority)
3. `chunk_data_mutex` (HIGH priority)
4. `generation_queue_mutex` (HIGH priority)
5. `background_generation_queue_mutex` (HIGH priority)
6. `voxelization_queue_mutex` (HIGH priority)
7. `voxelization_result_queue_mutex` (HIGH priority)
8. `lod_upgrade_queue_mutex` (MEDIUM priority)
9. `lod_upgrade_result_queue_mutex` (MEDIUM priority)
10. `deferred_job_queue_mutex` (MEDIUM priority)

**Rule**: Always acquire in ascending order. Never hold multiple locks in different order.

### Consolidation Opportunities:
- `cache_mutex` → remove, use `heightmap_cache_mutex` + `edge_cache_mutex` directly
- `chunk_data_mutex` → keep (protects chunk->height_data_cache reads)
- `dedup_mutex` → merge into `voxelization_queue_mutex` (same critical section)

**Post-split mutex count**: 8 (down from 11)

---

## EXTERNAL API PRESERVATION

### GDScript-Facing Methods (UNCHANGED):
```gdscript
pregenerate_world(center_position: Vector3) → void
spawn_all_cached_chunks() → void
set_biome_data(p_data: VividBiomeData) → void
get_biome_data() → VividBiomeData
set_render_distance(distance: int) → void
get_render_distance() → int
set_chunk_size(size: int) → void
get_chunk_size() → int
set_use_voxel_mode(enabled: bool) → void
get_use_voxel_mode() → bool
set_terrain_material(p_material: Material) → void
get_terrain_material() → Material
set_seed(p_seed: int) → void
get_seed() → int
set_player_node_path(p_path: NodePath) → void
get_player_node_path() → NodePath
set_collision_radius_chunks(val: int) → void
get_collision_radius_chunks() → int
set_hysteresis_chunks(val: int) → void
get_hysteresis_chunks() → int
set_lod_levels(levels: int) → void
get_lod_levels() → int
set_lod_threshold(threshold: float) → void
get_lod_threshold() → float
generate_chunk_data(coords: Vector2i) → PackedFloat32Array
queue_voxelize_chunk(coords: Vector2i) → void
```

### Exported Properties (UNCHANGED):
- `biome_data` (VividBiomeData)
- `render_distance` (int, 1-20)
- `chunk_size` (int, 16-256)
- `voxel_grid_resolution` (int, read-only)
- `use_voxel_mode` (bool)
- `terrain_material` (Material)
- `seed` (int, 0-999999)
- `player_node_path` (NodePath)
- `collision_radius_chunks` (int, 2-12)
- `hysteresis_chunks` (int, 3-15)
- `lod_levels` (int, 1-4)
- `lod_threshold` (float, 0.1-1.0)

---

## IMPLEMENTATION ORDER (Phase 2)

### Step 1: VividCollisionManager (Easiest, most isolated)
**Why first**: Minimal dependencies, only touches active_chunks (read-only iteration), no queues.

**Changes**:
1. Create `vivid_collision_manager.h/.cpp`
2. Move collision fields + methods from manager
3. Manager holds `VividCollisionManager* collision_manager` (composition)
4. Update `_process()` to call `collision_manager->update()`

**Risk**: LOW — collision logic is self-contained.

---

### Step 2: VividChunkStreamer (Core streaming)
**Why second**: Central to all chunk lifecycle, but well-defined interface.

**Changes**:
1. Create `vivid_chunk_streamer.h/.cpp`
2. Move active_chunks, unused_chunks, spawn/despawn logic
3. Streamer holds reference to manager (facade) for biome_data, chunk_size
4. Manager delegates `spawn_chunk()`, `despawn_chunk()`, `get_chunk_at()`

**Risk**: MEDIUM — spawn_chunk() touches many manager fields (heightmap_cache, save_system, voxelization). Need careful refactoring to pass dependencies explicitly.

---

### Step 3: VividTerrainGenerator (Generation pipeline)
**Why third**: Depends on streamer (for active_chunks lookups) and persistence (for save_system).

**Changes**:
1. Create `vivid_terrain_generator.h/.cpp`
2. Move generation_queue, background_generation_queue, pregen logic
3. Generator holds references to manager (facade) + streamer
4. Manager delegates `start_generation()`, `process_background_queue()`, `generate_chunk_data()`

**Risk**: MEDIUM — background_generation_queue interacts with worker threads. Must preserve thread-safe boundaries.

---

### Step 4: VividTerrainPersistence (I/O)
**Why last**: Depends on save_system (already separate class), but touches heightmap_cache.

**Changes**:
1. Create `vivid_terrain_persistence.h/.cpp`
2. Move save_system, deferred_job_queue, enqueue/process methods
3. Persistence holds reference to manager (facade) for seed, heightmap_cache
4. Manager delegates `enqueue_save_job()`, `process_deferred_jobs()`

**Risk**: LOW — persistence is already encapsulated in VividWorldSaveSystem.

---

## PHASE 3: FACADE CLEANUP

After extraction:
- Manager ~500-700 LOC (down from 2203)
- `_process()` becomes orchestrator:
  ```cpp
  void VividTerrainManager::_process(double delta) {
      process_deferred_jobs();
      generator->process_generation_queue();
      generator->process_background_queue();
      streamer->update_streaming_if_needed();
      collision_manager->update_collisions();
      process_voxelization_queue(); // stays on manager (worker dispatch)
      process_lod_upgrade_queue();  // stays on manager (worker dispatch)
      process_voxelization_results();
      process_lod_upgrade_results();
  }
  ```
- All low-level logic moved to subsystems
- Manager only coordinates + proxies GDScript API

---

## PHASE 4: VERIFICATION CHECKLIST

- [ ] `scons platform=windows target=template_debug` succeeds
- [ ] No worker function reads `active_chunks` (grep check)
- [ ] No worker function calls `get_or_create_sparse_voxel_chunk()` (grep check)
- [ ] No `call_deferred` from worker threads (grep check)
- [ ] SConstruct/Glob picks up new .cpp files
- [ ] Scene launches without errors
- [ ] Spawn/despawn works (player movement)
- [ ] Seed change triggers regeneration
- [ ] Voxelization still works (if enabled)
- [ ] Collision still works (player stands on terrain)

---

## RISKS & MITIGATIONS

| Risk | Likelihood | Impact | Mitigation |
|------|-----------|--------|------------|
| Circular dependency (manager ↔ subsystems) | MEDIUM | HIGH | Use forward declarations, pass facade as `VividTerrainManager*` to subsystems |
| Threading regression (data race) | LOW | HIGH | Preserve existing mutex boundaries, add grep checks in Phase 4 |
| Performance regression (virtual calls) | LOW | MEDIUM | Use composition (pointers), not inheritance (virtual) |
| GDScript API breakage | LOW | HIGH | Keep all `bind_methods()` on facade, never move to subsystems |
| Build system breakage | LOW | LOW | Add new .cpp to SConstruct Glob, verify with scons |

---

## TODO AFTER APPROVAL

1. Create `vivid_collision_manager.h/.cpp` (Step 1)
2. Create `vivid_chunk_streamer.h/.cpp` (Step 2)
3. Create `vivid_terrain_generator.h/.cpp` (Step 3)
4. Create `vivid_terrain_persistence.h/.cpp` (Step 4)
5. Refactor `vivid_terrain_manager.cpp` → facade (~500-700 LOC)
6. Update `vivid_terrain_manager.h` → thin interface
7. Verify compilation + runtime behavior

---

## NEXT STEPS

**Awaiting user approval of this design before proceeding to Phase 2 implementation.**

If approved, I will:
1. Create the 4 subsystem files incrementally
2. After each extraction, verify compilation
3. After all extractions, run full verification checklist
4. Provide final report with metrics (LOC reduction, mutex count, etc.)