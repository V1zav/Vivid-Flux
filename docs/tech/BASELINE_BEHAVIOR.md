# Baseline Behavior — Vivid Flux (pre-stabilization-audit)

> **Как читать (2026-12-19):** живая часть — §6 (архитектурные правила/контракты). §0–§5 — снимок поведения на август 2026; часть упомянутых функций удалена DEAD-PIPE, claim-gate переехал в `vivid_voxel_jobs.cpp`. Текущее состояние — `TECH_STATUS.md`.

**Дата:** 2026-08-05  
**Коммит:** d1b7d5d10e84325b03e9b9c1779a3a8c6d7c2e24  
**Git tag:** `pre-stabilization-audit`

Это baseline: «известное дно», от которого меряем улучшение. Не баг-лист, а фиксация текущего поведения.

> **ОБНОВЛЕНИЕ 2026-08-05 (после code audit):** Многие проблемы из секции "Data Races" **УЖЕ ИСПРАВЛЕНЫ** в текущей версии кода. См. детальный анализ в `docs/archive/CODE_AUDIT_2026-08-05.md`.

> **ОБНОВЛЕНИЕ 2026-08-09 (P0/P1 Repair — финальный раунд):**
> - **P0-1 (Collision holes):** УБРАНА зависимость `lod_level == 0` для heightmap collision.
>   `VividCollisionManager::update_collisions()` создаёт heightmap collision для **всех**
>   активных чанков в пределах `collision_radius_chunks`. Каждый активный чанк в зоне
>   видимости имеет **ровно одну** коллизию: voxel (FULL_VOXEL, chunk_dist < 1.5) или
>   heightmap (все остальные).
> - **P0-2 (Worker-thread logs):** `generate_sparse_voxels_from_heightmap()`,
>   `generate_voxel_mesh_data()` и `generate_greedy_mesh()` —
>   все VIVID_LOG заменены на VIVID_LOG_WORKER. Нет remaining non-`_WORKER` логов
>   доступных из worker threads.
> - **P0-3 (UAF asymmetry):** `_lod_upgrade_task` использует ObjectID +
>   `ObjectDB::get_instance` (аналогично `_voxelize_chunk_task`).
> - **P1 (Worker-safety hardening):**
>   - `_lod_upgrade_task`: POD-снэпшоты (`render_mode`, `target_lod`, `needs_upgrade`)
>     вычисляются на main thread. Worker вызывает только `ObjectDB::get_instance` +
>     CPU-only `generate_voxel_mesh_data`. Убраны `is_inside_tree()`, `is_queued_for_deletion()`.
>   - `_voxelize_chunk_task`: Убраны `is_inside_tree()` и `is_queued_for_deletion()`.
>   - **Distance-driven LOD discovery:** Каждые ~30 кадров passive scan проверяет
>     активные чанки и добавляет нуждающиеся в upgrade в `lod_upgrade_queue`.
>     Чанки сортируются по расстоянию до игрока при диспатче.

> **ОБНОВЛЕНИЕ 2026-08-09 (Documentation freeze — audit round 4):**
> Документ зафиксирован по состоянию аудита Claude round-4.
> Добавлены: текущая реальность гибридного пайплайна, known broken / degraded,
> superseded claims, architecture rules (contracts).
> См. также: `docs/tech/TERRAIN_REPAIR_PLAN.md` (рабочий план), `docs/design/VISION.md` (видение).

---

## 0. Current Hybrid Pipeline Reality (2026-08-09)

### 0.1. Hybrid LOD modes and approximate distance thresholds

| VoxelRenderMode | Порог (chunk_dist) | Mesh step | Mesh path | Collision |
|---|---|---|---|---|
| `FULL_VOXEL` | `chunk_dist < 1.5` | step=1 | MC (Marching Cubes) | `ConcavePolygonShape3D` |
| `DEPTH_AWARE` | `1.5 ≤ chunk_dist < 8.0` | step=4/8 (LOD-dependent) | MC (post-Seam Fix) | `HeightMapShape3D` |
| `HEIGHTMAP_ONLY` | `chunk_dist ≥ 8.0` | heightmap resolution | heightmap mesh only | `HeightMapShape3D` |

**Примечание:** `effective_step` в `generate_voxel_mesh_at_lod` может принудительно установить step=1 если `distance_to_player < chunk_size * 2.0f` — но `generate_mesh()` по-прежнему получает **оригинальный** `step` (не `effective_step`). См. **RC-1** ниже.

### 0.2. Height pipeline: cache, edge sync, clamp-to-0

1. **`VividBiomeData::calculate_height()`** — вычисляет высоту: форма из `vivid_landform::height_at` (рельеф × регионы) + три шума инспектора (base, erosion, detail).
   - Ключевая деталь: **`return std::max(0.0f, final_y)`** — clamp к нулю.
   - Плоские прибрежные регионы: `min_height == max_height == 0` на больших площадях.
2. **`VividTerrainManager::heightmap_cache`** — высоты чанка (2D array [33×33]); считает воркер `VividVoxelJobs::queue_heightmap` или предгенерация.
   - Edge-synced: `height_data_cache` используется как единый источник для границ между чанками.
3. **`sync_chunk_edges()`** — синхронизирует высоты на границах соседних чанков.
   - **Только высоты, не меши** — при разном LOD соседей на границе видны разрывы.

### 0.3. Voxel Y window: world_offset.y interaction

- `world_offset.y = floor(min_height_in_chunk)` — сетка вокселей сдвигается по Y.
- При `min_height == 0` (плоская местность): `world_offset.y = 0`.
- **Проблема:** `surface_depth=8` не может создать "ниже поверхности" слои если поверхность на Y=0.
  - `surface_min_y` хочет отрицательный local Y, но clamp ≥0 → нет solid клеток под поверхностью.
  - Marching Cubes дегенерирует (все corners на iso / все air) → пропущенная геометрия.
- **См. RC-2** ниже.

### 0.4. Mesh paths (post-Seam Fix)

- **FULL_VOXEL:** MC path (iso=0.0), step=1 → полная детализация.
- **DEPTH_AWARE:** MC path (iso=0.0), step=4/8 → coarse lattice.
- **Seam Fix intent:** оба path используют edge-synced `height_data_cache` → единственный источник высот.
- **`hide_heightmap_mesh(true)`** вызывается когда voxel mesh активен (предотвращает z-fighting).

### 0.5. Collision: dual paths, flag gap

- `VividCollisionManager::update_collisions()` — создаёт/удаляет collision nodes.
- `VividTerrainChunk::setup_chunk_collision()` — создаёт heightmap collision при спавне.
- **Флаг `generate_heightmap_collisions`** проверяется в `vivid_terrain_chunk.cpp` (несколько сайтов),
  но **НЕ** в `VividCollisionManager::update_collisions` / `setup_chunk_collision`.
  → Manager может пересоздать heightmap colliders на throttled passes пока пользователь считает флаг выключенным.
  - **См. RC-4** ниже.

### 0.6. Threading: worker boundaries

- **Worker thread может:** `ObjectDB::get_instance()`, CPU-only mesh generation (`generate_voxel_mesh_data`).
- **Worker thread НЕ может:** Godot Node/Object API (кроме ObjectDB).
- **Гарантия ObjectID:** валидность проверяется **до** вызова heavy work. Если объект удалён после dispatch — ObjectDB::get_instance вернёт nullptr.
- **Risks:** (1) `queue_free()` во время выполнения worker body (mid-execution UAF); (2) `get_player_position()` в `_lod_upgrade_task` через Node API (A.3).

### 0.7. Logging signatures (triage)

- `VOX-MESH mode=2 verts=...` → FULL_VOXEL, substantial mesh.
- `VOX-MESH mode=1 verts=96-261` → DEPTH_AWARE, essentially empty (matches coarse MC lattice).
- `cleanup_resources()` burst → mass unload, potential crash if workers in flight.
- `generate_heightmap_collisions set to: DISABLED` → flag says disabled but collision manager may still create colliders.

---

## 1. Data Races (подтверждены)

> **СТАТУС ИСПРАВЛЕНИЙ:** См. детальный анализ в `docs/archive/CODE_AUDIT_2026-08-05.md`.

### 1.1. `active_chunks` data race — **ИСПРАВЛЕНО ✅**
- **Где (оригинал):** `VividTerrainManager::_voxelize_chunk_task` читал `manager->active_chunks.has(coords)` без блокировки.
- **Кто пишет:** `update_streaming`, `spawn_chunk`, `despawn_chunk`, `update_collisions` (main thread).
- **Последствия (оригинал):** UB — signal 11, тихая порча данных, use-after-free.
- **Исправление:** Worker thread больше НЕ обращается к `active_chunks`. Использует `ObjectDB::get_instance(chunk_id)`.
- **Остаточный риск:** `active_chunks` всё ещё не защищён мьютексом в main thread (хрупко для будущих изменений).

### 1.2. `sparse_voxel_chunk` pointer race — **ИСПРАВЛЕНО ✅**
- **Где (оригинал):** `VividTerrainChunk::get_or_create_sparse_voxel_chunk()` вызывался из worker и main thread.
- **Исправление:** `sparse_voxel_chunk` создаётся **только в main thread** перед dispatch worker task.

### 1.3. `height_data_cache` race (main↔worker) — **ИСПРАВЛЕНО ✅**
- **Где (оригинал):** `get_cached_heightmap()` читался в worker thread, модифицировался в main thread.
- **Исправление:** Heightmap копируется в `task_data->height_data` под мьютексом **перед** dispatch.
- **⚠️ ОСТАТОК (round 5):** закрыт только путь main→worker. Путь **worker∥worker** НЕ сериализован: `_voxelize_chunk_task` вызывает `voxel_chunk->set_heightmap_data(...)` (**пишет** `height_data_cache` на воркере), а параллельный `_lod_upgrade_task` того же чанка **читает** его в `generate_voxel_mesh_data`. См. **RC-5** ниже.

### 1.4. Godot API из worker threads — **ИСПРАВЛЕНО ✅**
- **Где (оригинал):** `UtilityFunctions::print` и `Time::get_singleton()->get_ticks_msec()` в worker threads.
- **Исправление:** Заменено на макрос `VIVID_LOG_WORKER`.
- **Остаточный риск:** Если `VIVID_VERBOSE` определён, `VIVID_LOG` может вызваться в worker thread.

### 1.5. `call_deferred` из worker thread — **ИСПРАВЛЕНО ✅**
- **Исправление:** Command queue pattern (`VoxelizationResult`, `LodUpgradeResult`).

---

## 1.6. Позитивные находки из Code Audit

**Command Queue Pattern — РЕАЛИЗОВАНО:**
- `VoxelizationResult` queue (worker → main)
- `LodUpgradeResult` queue (worker → main)
- Main thread processing: `process_voxelization_results()`, `process_lod_upgrade_results()`

**RAII для Task Data:**
- `unique_ptr` с custom deleter: `std::unique_ptr<VoxelizationTaskData, void(*)(VoxelizationTaskData*)>`

---

## 1.7. Collision Invariant (P0-1 + P0-round2, 2026-08-09)

**Инвариант (финальный):** Для каждого активного чанка внутри `collision_radius_chunks`
**всегда** существует ровно один collider. Никакой активный чанк не может не иметь коллизии.

### Collision matrix

| VoxelRenderMode | Collision тип | Порог (chunk_dist) |
|---|---|---|
| `FULL_VOXEL` | Voxel (ConcavePolygonShape3D) | `chunk_dist < 1.5` |
| `DEPTH_AWARE` | Heightmap (StaticBody3D) | `1.5 <= chunk_dist` |
| `HEIGHTMAP_ONLY` | Heightmap (StaticBody3D) | `chunk_dist >= 8.0` |

### Temporal safety

FULL_VOXEL chunk сначала получает heightmap collision (сразу при спавне/финализации),
а затем `update_collisions()` **подтверждает** наличие voxel collision через
`has_voxel_collision()` и **только после этого** удаляет heightmap collision.

```cpp
// update_collisions (simplified)
if (is_full_voxel && chunk->has_voxel_collision() && chunk->has_collision_node()) {
    chunk->remove_collision();  // safe — voxel collision exists
}
```

**Ключевые изменения (P0-round2):**
- `lod_level == 0` **удалён** из `setup_chunk_collision`, `finalize_chunk_mesh`,
  `build_mesh_from_cache`, `_finalize_chunk_generation`.
- `VividTerrainChunk::voxel_collision_active` — флаг, выставляется
  `_setup_voxel_collision(true)` / `_cleanup_voxel_collision(false)` из
  `VividSparseVoxelChunk`.
- `MAX_COLLISION_PER_FRAME = 6`, `COLLISION_FRAME_INTERVAL = 2`.

**P0-3 — UAF fix:** `_lod_upgrade_task` теперь использует ObjectID для `sparse_voxel_chunk`.

**P1 — Heavy LOD upgrade off main thread:** `_lod_upgrade_task` выполняет
`generate_voxel_mesh_data()` на worker thread. `process_lod_upgrade_results()`
только финализирует: `finalize_voxel_mesh()`.

### P0-round3 — Y-Space Unification (mesh holes fix, 2026-08-09)

**Исправление:**
1. **`world_offset.y = floor(min_height)`** — сетка вокселей сдвигается по Y.
2. **Dynamic surface band** — `generate_density_grid` CASE 2 сканирует heightmap для min/max.
3. **Local Y conversion** — конвертация world height → local Y с bounds clamping.

**Конвенция (единое Y-пространство):**
- `world_offset.y = floor(min_height_in_chunk)`
- Heightmap values = мировые координаты Y
- Конвертация: `local_y = (world_height - world_offset.y) / scale`

### Seam Fix (2026-08-09) — Edge-synced heights + MC path

**Intent:**
- Edge-synced `height_data_cache` как единый источник высот для heightmap mesh и voxel density.
- FULL_VOXEL переключён с greedy на MC path (common iso level 0.0).
- `hide_heightmap_mesh(true)` при voxel mesh active.

**Status:** Partially effective. Edge seams устранены. **Но:**
- LOWLAND HOLES remaining (see RC-2).
- DEPTH_AWARE mesh collapse remaining (see RC-1).

---

## 1.8. Known Broken / Degraded (2026-08-09 Audit Round 4 · updated round 5)

> **RC-1..RC-4 ниже — CLOSED (2026-08-10).** Активный P0 после round 5 — **RC-5** (exclusive-access race) + мёртвый sync pipeline (§2.4). Порядок работ: `docs/tech/TERRAIN_REPAIR_PLAN.md` (DEAD-PIPE → RACE-EXCL).

### RC-5 — voxelize ∥ lod-upgrade on the SAME sparse chunk (exclusive-access race) — ☑ FIXED 2026-08-20 · user soak OK (behaves as before, no signal 11)

**Суть:** `worker_task_count` защищает *время жизни* (не фрини чанк, пока воркер им пользуется), но **НЕ** взаимоисключение. `_voxelize_chunk_task` и `_lod_upgrade_task` могут лететь **одновременно на одном** `VividSparseVoxelChunk`:
- `generate_voxel_mesh_data` пишет `world_offset.y` (обычный `Vector3`, без лока) и `current_voxel_lod`, читает `height_data_cache`.
- `_voxelize_chunk_task` дополнительно **пишет** `set_heightmap_data` (мутирует тот же CoW-массив) на воркере.
- Дедуп **пораздельный** (`is_queued_for_voxelize` vs `is_queued_for_upgrade`) → не мешает перекрытию двух путей.

**Достижимость (трасса по коду, не TSan):** чанк вокселизован → passive-scan диспатчит lod-upgrade (тяжёлый LOD0 weld) → игрок подошёл, следующий scan видит смену режима → `queue_voxelize_chunk` → второй воркер на том же чанке. Итог: одновременные read/write `height_data_cache` (гонка рефкаунта) + torn-write `world_offset.y` → UB → интермиттентный signal 11. Это тот же класс, что «RC-3 P0-LIFE» латал через lifetime; здесь — корневая причина (exclusive access), не teardown-only.

**Fix (RACE-EXCL):** claim-gate — `worker_task_count.compare_exchange_strong(0→1)` на обоих диспатч-сайтах; при неудаче coords возвращаются в очередь. Один meshing-воркер на чанк. Release без изменений; `process_pending_sparse_free` (count==0 = safe) не трогается. ADR: `docs/tech/adr/ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`. Делать **после** удаления dead sync pipeline (сначала убрать второй мешер из тех же файлов).

**Файлы:** `vivid_terrain_manager.cpp` (`_voxelize_chunk_task`, `_lod_upgrade_task`, `process_voxelization_queue`, `process_lod_upgrade_queue`), `vivid_sparse_voxel_chunk.cpp` (`generate_voxel_mesh_data`, `set_heightmap_data`).

---

### RC-1 — DEPTH_AWARE mesh collapse: density step ≠ mesh step — ☑ FIXED (2026-08-10)

**Суть (original):** В `generate_voxel_mesh_at_lod`:
- `effective_step` (step=1 если близко к игроку) передавался в `generate_density_grid()`.
- Но `step` (оригинальный, 4/8) передавался в `generate_mesh()`.
- Density построен с step=1, но mesher interprets его с step=4/8 → 5×5×5 coarse cubes → tens–low hundreds of vertices.

**Fix (P0-STRIDE, 2026-08-10):** Removed `effective_step` hack. Both `generate_density_grid()`
and `generate_mesh()` now receive the same `step` value. Worker path was already consistent.

**Доказательство:** Log pattern `VOX-MESH mode=1 verts=96-261` — несовместимо с полной 32³ surface mesh (ожидается ~5k-14k как в mode=2).

**Worker path:** `generate_voxel_mesh_data` может не иметь `effective_step` вообще → всегда coarse.

**Последствие (original):** DEPTH_AWARE mesh визуально пуст/дыряв до тех пор пока игрок не войдёт в FULL_VOXEL расстояние.

**Файлы:** `vivid_sparse_voxel_chunk.cpp` (lines ~464-569), `vivid_marching_cubes_mesher.cpp`

---

### RC-2 — Low-elevation-only holes: height clamp at 0 + grid origin on the surface — ☑ FIXED (2026-08-10)

**Суть (original):**
- `calculate_height()` ends with `return std::max(0.0f, final_y)` → clamp к 0.
- Flat coastal regions: `min_height == max_height == 0` → `world_offset.y = 0`.
- Density на нижнем слое ≈ `surface - world_y ≈ 0` (iso); выше → air.
- **Нет solid клеток ниже поверхности** потому что сетка не расширяется под perfectly flat min.
- `surface_depth=8` не создаёт "ниже surface" строк: `surface_min_y` хочет negative local Y → clamped ≥0.

**Marching Cubes degeneracy:** все corners на iso level / все air → missing geometry **систематически** на low clamped terrain.

**High relief:** обычно OK потому что min < max внутри чанка → vertical slack под поверхностью.

**Fix (P0-Y, 2026-08-10):** `world_offset.y = floor(min_height) - surface_depth` (both main
thread and worker paths). Grid origin now always sits below surface by `surface_depth` (8),
guaranteeing solid samples even when min_height == 0. Reused existing `surface_depth` parameter
name — no new symbols introduced.

**Open question remaining:** clamp-to-0 — intentional sea floor, или unfinished `water_level`?
(`water_level` существует как property но **unused** в height/density paths — dead inspector knob.)

**Файлы:** `vivid_biome_data.cpp` (calculate_height), `vivid_sparse_voxel_chunk.cpp` (world_offset.y),
`vivid_marching_cubes_mesher.cpp` (surface band scan)

---

### RC-3 — Unload vs in-flight workers (crash class) — ☑ FIXED (2026-08-10)

**Суть (original):**
- `cleanup_resources` → `sparse_voxel_chunk->queue_free()` без ожидания in-flight
  `_voxelize_chunk_task` / `_lod_upgrade_task`.
- ObjectID checks защищают **task start**, не **mid-execution** use of `this`.
- Removing `is_queued_for_deletion` reads reduces visible races но **не** убирает UAF
  если free происходит во время worker body.

**Доказательство:** Log burst of dozens of cleanups then hard stop → consistent with crash during unload.

**Fix (P0-LIFE, 2026-08-10):** Added `std::atomic<int> worker_task_count` to VividTerrainChunk.
`cleanup_resources()` defers `sparse_voxel_chunk->queue_free()` when count > 0.
Dispatch increments, result drain decrements; `process_pending_sparse_free()` called each frame.

**P0-LIFE-2 (2026-08-10) — force-free removed:** The previous 30-frame timeout force-freed
`sparse_voxel_chunk` even when `worker_task_count > 0`, bypassing the guard under mass
cleanup / queue backlog → signal 11. Now on timeout the manager logs a warning and KEEPS
waiting; free completes when workers drain. No cancellation framework added. All drain
paths (including early-invalid-ObjectID exits) decrement `worker_task_count` so the
counter can never strand a chunk permanently.

**Файлы:** `vivid_terrain_chunk.h`, `vivid_terrain_chunk.cpp`, `vivid_terrain_manager.h`, `vivid_terrain_manager.cpp`

---

### RC-4 — Split ownership of heightmap collision flag — ☑ FIXED (2026-08-10)

**Суть (original):**
- `generate_heightmap_collisions` checked in `vivid_terrain_chunk.cpp` (multiple sites)
  но **НЕ** в `VividCollisionManager::update_collisions` / `setup_chunk_collision`.
- Manager может пересоздать heightmap colliders на throttled passes
  пока пользователь считает флаг выключенным.

**Доказательство:** `generate_heightmap_collisions set to: DISABLED` в logs
while collision manager path may still create heightmap colliders.

**Fix (P0-COL, 2026-08-10):** Added `heightmap_collisions_enabled` flag to `VividCollisionManager`.
Both `update_collisions()` and `setup_chunk_collision()` gate `create_collision()` on the flag.
`VividTerrainManager` syncs the flag each frame and sets it immediately on toggle-off.
FULL_VOXEL voxel collision path unchanged.

**Файлы:** `vivid_collision_manager.h`, `vivid_collision_manager.cpp`, `vivid_terrain_manager.cpp`

---

## 1.9. Superseded Claims

| Старое утверждение | Статус | Коррекция |
|---|---|---|
| "Seam Fix устранил все дыры" | **FALSE** | Edge sync устранил стыки между чанками. LOWLAND HOLES (RC-2) и DEPTH_AWARE collapse (RC-1) remaining. |
| "P0-round3 Y-Space Unification покрывает всю поверхность" | **PARTIALLY FALSE** | Работает для high relief. Дегенерирует на flat terrain где min=max=0 (RC-2). |
| "Worker threads полностью безопасны (ObjectID)" | **PARTIALLY FALSE** | ObjectID защищает task start. Mid-execution UAF остаётся (RC-3). |
| "`height_data_cache` race полностью исправлен" | **PARTIALLY FALSE** | Закрыт main→worker (копия под мьютексом до dispatch). Путь worker∥worker (voxelize пишет `set_heightmap_data`, lod-upgrade читает) НЕ сериализован — **RC-5**. |
| "P0-LIFE закрыл класс signal 11" | **PARTIALLY FALSE** | `worker_task_count` закрыл *lifetime* (deferred free). Exclusive access между двумя worker-путями не закрыт — **RC-5**. |
| "Collision invariant guarantees exactly one collider" | **CORRECT with caveats** | Invariant верен по design. Но RC-4 (split ownership) может нарушить его на практике. |
| "FULL_VOXEL uses greedy meshing" | **SUPERSEDED** | Post-Seam Fix: FULL_VOXEL использует MC path. |

---

## 2. Архитектурные проблемы

### 2.1. God Object — **НЕ ИСПРАВЛЕНО ❌**
- `VividTerrainManager` — 2203 строки, 10+ мьютексов без иерархии, 7+ очередей.
- **Требуется:** Разбиение на подкомпоненты (см. Roadmap Фаза 3).

### 2.2. Unbounded caches — **НЕ ИСПРАВЛЕНО ❌**
- `VividBiomeData::heightmap_cache` — без LRU и без лимита размера.
- `VividTerrainManager::unused_chunks` — без лимита.

### 2.3. Двойной дисковый кэш — **ТРЕБУЕТ ПРОВЕРКИ ⚠️**
- `VividTerrainChunk::load_from_cache` / `save_to_cache` → `user://terrain_cache/`
- `VividWorldSaveSystem` → `saves/world_{seed}/chunks/`

### 2.4. Мёртвый код — **☑ УДАЛЕНО 2026-08-20 (DEAD-PIPE): −694 строки, чистая сборка**

> Ниже — что было удалено. Осталось лишь несколько пояснительных комментариев внутри живых функций, ссылающихся на удалённые имена (безвредно, можно причесать позже). `save_voxel_deltas`/`load_voxel_deltas` + их единственный вызыватель `migrate_old_heightmaps_to_voxel_deltas` СОХРАНЕНЫ (недоделанный persist).

**Синхронный voxel mesh pipeline (0 callers, GDScript не ссылается — только DLL):**
- `VividTerrainChunk::upgrade_to_voxel()` — **0 вызовов**; единственный вызыватель `generate_voxel_mesh()`.
- `VividSparseVoxelChunk::_upgrade_voxel_lod()` — **0 вызовов**; единственный вызыватель `generate_voxel_mesh_at_lod(next)`.
- `generate_voxel_mesh()` / `generate_voxel_mesh_at_lod()` / `generate_heightmap_only_mesh()` — достижимы **только** через два мёртвых входа выше.
- `generate_sparse_voxels_from_heightmap()` — только внутри мёртвого `upgrade_to_voxel` + `generate_sparse_voxels_background()` (**0 вызовов**).
- **Живой путь один:** dispatch → worker `generate_voxel_mesh_data` → main `finalize_voxel_mesh`.
- **Удалять с биндингами `_bind_methods`, отдельным zero-behaviour коммитом, ПЕРЕД RACE-EXCL.**

**Прочий dead-код (низкий риск, тем же/следующим проходом):**
- `VividTerrainChunk::create_chunk_mesh_optimized()`, `apply_generated_data()` (пустое тело) — 0 вызовов.
- `VividWorldSaveSystem`: `save_mesh_bin`/`load_mesh_bin` (0/0 — «кэш готовых мешей на диск» объявлен, не подключён), `migrate_old_heightmaps_to_voxel_deltas` (0), `get_missing_chunks` (0).
- `is_near_player()` + `VividBiomeData::NEAR_VOXEL_RADIUS` — функция вызывается только в собственном определении; режим давно считается через `full_voxel_distance`.
- `_log_mesh_ready()`, `_log_chunk_spawned()` — пустые тела.

**НЕ мёртвый код (не удалять молча):**
- `save_voxel_deltas` **пишет**, а `load_voxel_deltas` — **0 вызовов** → правки вокселей персистятся, но не читаются при загрузке. Это **недоделанный persist**, не мусор: либо подключить `load_voxel_deltas` (когда появится копание), либо явно пометить deferred.

### 2.5. `chunk_data_mutex` — **ИСПОЛЬЗУЕТСЯ ✅**
- Используется в `process_voxelization_queue()` для защиты копирования heightmap.

---

## 3. Известные краши / фризы

| Симптом | Причина | Частота |
|---|---|---|
| signal 11 при стриминге | `active_chunks` data race / RC-3 UAF | При быстром перемещении |
| Jolt job overflow | `MAX_*_PER_FRAME=1` слишком агрессивны | При большом render_distance |
| use-after-free при смене seed | `queue_free` while workers in flight (RC-3) | При смене seed во время генерации |
| Фриз при первом открытии чанка | `generate_chunk_data()` в worker + sync Godot API | Каждый новый чанк |

---

## 4. Ограничения текущей сборки

- **0 тестов** — любой рефакоринг = russian roulette
- **40+ `UtilityFunctions::print`** в hot path
- **Нет seam stitching** при разном LOD соседних чанков
- **`voxel_migration.gd`** ссылается на несуществующие методы
- **DEPTH_AWARE mesh collapse** (RC-1) — mode=1 даёт 96-261 verts вместо surface
- **Lowland holes** (RC-2) — flat terrain с height=0 систематически теряет геометрию
- **Worker mid-execution UAF** (RC-3) — queue_free during worker body
- **Collision flag split** (RC-4) — heightmap colliders создаются даже когда флаг disabled
- **`water_level` property unused** — dead inspector knob, clamp-to-0 не объяснён

---

## 5. Что работает стабильно

- Heightmap generation (`VividBiomeData::calculate_height`)
- Edge sync (`sync_chunk_edges`)
- Chunk pooling (`unused_chunks`)
- Persistence (`VividWorldSaveSystem`)
- Biome hash validation (`compute_biome_hash`)
- Greedy meshing (`VividMarchingCubesMesher::generate_greedy_mesh`)
- Fast polynomial approximations (`sin_approx`, `exp_approx`)
- **Command queue pattern** (worker → main) ✅
- **RAII task data management** ✅
- **ObjectID-based worker thread safety** ✅ (task start only)
- **enable_voxelization decoupled from heightmap pipeline** ✅
- **generate_heightmap_collisions respected by chunk paths** ✅
- **Voxel prefetch radius +4 chunks** ✅
- **Voxel collision independent of heightmap collision flag** ✅
- **Collision invariant: exactly one collider per visible chunk** ✅ (design intent)
- **Worker threads: ObjectDB-only Godot API access** ✅
- **LOD upgrade: heavy work on worker, POD snapshot on main** ✅
- **Distance-driven LOD upgrade discovery** ✅
- **Edge-synced height_data_cache** ✅
- **Heightmap mesh auto-hide when voxel mesh active** ✅
- **FULL_VOXEL uses MC path for surface continuity** ✅

---

## 6. Architecture Rules (Contracts)

These rules must be obeyed by all future code, even before code changes are made.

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

### Contracts 1–8

1. **Single height authority for shared edges:** edge-synced `height_data_cache` is the source for both heightmap mesh and voxel density on boundaries.
2. **Single Y-origin for a chunk:** one computation of voxel grid origin after edge sync; stored/passed as POD to workers; mesh paths must not independently invent divergent formulas.
3. **Stride contract:** the step used to interpret/build density for meshing and the step passed to `generate_mesh` must be the same unless an **explicit** dual-parameter API exists and is documented.
4. **Vertical slack:** grid origin must leave solid samples *below* surface even when min==max (flat clamped terrain); `surface_depth` / margin must be one named concept, not three literals.
5. **Collision invariant:** within `collision_radius_chunks`, every active chunk has exactly one authoritative collider matching the *gameplay* surface policy; flag `generate_heightmap_collisions` enforced by the **single owner** (`VividCollisionManager` preferred).
6. **Worker lifetime contract:** no `queue_free`/`memdelete` of objects a worker may still call into; in-flight counter or equivalent barrier; results drained on main thread only for Godot API.
7. **Distance policy:** prefer one distance/tier snapshot per chunk per pass for mode, collision, and upgrades (full DistanceTier service may be Part C — document as optional later). Corollary: resolve `player_pos` **once per frame** and thread it through the passive scan — do not call `get_player_position()` (node-path lookup) per chunk.
8. **Reuse existing knobs:** `render_distance`, `chunk_size`, `collision_radius_chunks`, existing queues/modes — no parallel shadow systems without ADR.
9. **One worker per chunk (exclusive access, not just lifetime).** A `VividSparseVoxelChunk` has **at most one** meshing worker (voxelize *or* lod-upgrade) in flight. `worker_task_count` is the claim (CAS 0→1 at dispatch), not only a free-deferral counter. The two worker paths must never touch the same sparse chunk concurrently (RC-5). See ADR `ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`.
10. **Don't split a subsystem without moving its state.** `collision_mgr` / `persistence` **own** their state — good. `streamer` / `generator` read/write `manager->*` by reference (8-arg calls, "caller holds the lock") — that is false decomposition: indirection without encapsulation. Do not extract further for file-size reasons; a new subsystem must own its data or stay a private section of the facade.

---

## 7. Следующие Шаги

> **См. также:** `docs/tech/TERRAIN_REPAIR_PLAN.md` — полный рабочий план  
> с sequential implementation order (P0-Y → P0-STRIDE → P0-LIFE → P0-COL → ...).

1. **P0-Y (Vertical slack / flat-zero origin):** Исправить RC-2 — lowland holes на flat terrain. **☑ DONE 2026-08-10**
2. **P0-STRIDE (Unified density/mesh step):** Исправить RC-1 — DEPTH_AWARE mesh collapse. **☑ DONE 2026-08-10**
3. **P0-LIFE (Worker lifetime vs despawn):** Исправить RC-3 — mid-execution UAF crashes. **☑ DONE 2026-08-10**
4. **P0-COL (Collision flag single owner):** Исправить RC-4 — flag DISABLE actually disables colliders. **☑ DONE 2026-08-10**
5. **Tests:** Thread-safety test, determinism test, edge sync test, ObjectID validity test.

---

*Для детального анализа исправлений см. `docs/archive/CODE_AUDIT_2026-08-05.md`.*
*Для рабочего плана см. `docs/tech/TERRAIN_REPAIR_PLAN.md`.*
*Для видения проекта см. `docs/design/VISION.md`.*