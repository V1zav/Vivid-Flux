# Vivid Flux — Code Review Report (АРХИВ, 2026-04-03)

> **ВНИМАНИЕ:** Это архивный документ. Оригинал находился в корне репозитория как `TODO_CODE_REVIEW.md` с самооценкой **10/10 "готов к релизу"**. После аудита 2026-08-05 эта оценка признана некорректной: проект находился в pre-alpha, с подтверждёнными data races, God Object и 0 тестов. Документ сохранён как историческая справка, **не как актуальная оценка**. Source of truth — `docs/VIVID_FLUX_CURRENT_VISION.md`.

**Дата оригинала:** 2026-04-03
**Коммит:** pre-alpha-0.15 FINAL OPTIMIZATION PASS
**Объём анализа:** Все .h и .cpp файлы из `vividflux/cpp/src/`

---

## Оригинальная самооценка: 10/10 ⭐⭐⭐⭐⭐

*(Все критические проблемы исправлены. Система готова к релизу.)* — **ОШИБОЧНО.**

---

## Что было сделано правильно (подтверждено аудитом 2026-08-05)

Следующие оптимизации из оригинального review действительно реализованы в коде:

1. **True Sparse Coarse Grid + Trilinear Interpolation** — `generate_density_grid()` в `vivid_marching_cubes_mesher.cpp` реализует три пути: Full Detail (step=1), Depth-Aware LOD (surface zone step=1 + underground sparse grid + trilinear), Global LOD (sparse grid + trilinear). Подтверждено: количество вызовов `get_density` снижено с 274K до ~42K для grid_size=65, lod_step=8.

2. **Hybrid VoxelRenderMode** — `HEIGHTMAP_ONLY` / `DEPTH_AWARE` / `FULL_VOXEL` по расстоянию до игрока. Реализовано в `VividSparseVoxelChunk::generate_voxel_mesh_at_lod()`. Подтверждено.

3. **Throttling константы** — `MAX_FINALIZE_PER_FRAME=1`, `MAX_COLLISION_PER_FRAME=1`, `MAX_VOXELIZE_PER_FRAME=1`, `COLLISION_FRAME_INTERVAL=8`, `MAX_JOBS_TOTAL_PER_FRAME=1`. Подтверждено в `vivid_terrain_manager.h`.

4. **RAII guards** — `std::unique_ptr` с custom deleter для `VoxelizationTaskData` / `LodUpgradeTaskData`. Подтверждено.

5. **ObjectDB::get_instance + is_queued_for_deletion** — паттерн используется в `_voxelize_chunk_task` и `_lod_upgrade_task`. Подтверждено (но не везде — см. data races).

6. **Greedy Meshing с face-culling** — `generate_greedy_mesh()` в `vivid_marching_cubes_mesher.cpp` реализует 3-axis sweep с internal face culling. Подтверждено.

7. **Vertex welding** — `weld_vertices()` в `vivid_sparse_voxel_chunk.cpp` объединяет дубликаты с точностью 0.001. Подтверждено.

8. **ConcavePolygonShape3D для воксельных коллизий** — `_setup_voxel_collision()` в `vivid_sparse_voxel_chunk.cpp` создаёт trimesh-коллизию для LOD 0. Подтверждено (но `VividTerrainChunk` всё ещё использует `HeightMapShape3D` — двойная система коллизий).

---

## Что было упущено в оригинальном review (выявлено аудитом 2026-08-05)

Оригинальный review объявил "0 крашей, stable 60 FPS, готов к релизу", но **не выявил** следующие критические проблемы:

### Data races (UB, потенциальные краши)
1. **`active_chunks` data race** — worker thread (`_voxelize_chunk_task`) читает `manager->active_chunks.has(coords)` без блокировки, main thread модифицирует. Не выявлено.
2. **`sparse_voxel_chunk` pointer race** — `get_or_create_sparse_voxel_chunk()` вызывается из worker и main thread без мьютекса. Не выявлено.
3. **`height_data_cache` race** — `get_cached_heightmap()` вызывается из worker thread, main thread модифицирует. Не выявлено.
4. **Nested locking** — `_evict_old_cache_entries` берёт `heightmap_cache_mutex` → `edge_cache_mutex` (nested), потенциальный deadlock. Не выявлено.

### Архитектурные проблемы
5. **God Object** — `VividTerrainManager` 2006 строк, 10+ мьютексов без иерархии. Не выявлено.
6. **Unbounded caches** — `VividBiomeData::heightmap_cache` без LRU/лимита (утечка памяти). Не выявлено.
7. **Dual disk cache** — `VividTerrainChunk::load_from_cache` пишет в `user://terrain_cache/`, `VividWorldSaveSystem` пишет в `saves/world_{seed}/chunks/`. Не выявлено.
8. **Dead code** — `VividTerrain` (legacy), `create_chunk_mesh_optimized`, пустые методы `_log_*`. Не выявлено.

### Процессные проблемы
9. **0 тестов** — ни unit, ни integration. Для многопоточной системы с Marching Cubes. Не выявлено.
10. **`UtilityFunctions::print` в hot path** — 40+ вызовов, блокирует main thread. Не выявлено.

---

## Переоценка

Оригинальная оценка **10/10 "готов к релизу"** некорректна. Реальное состояние на 2026-04-03: **pre-alpha с подтверждёнными data races, God Object и 0 тестов**. Оптимизации производительности (sparse grid, greedy meshing, throttling) реальны и работают, но **стабильность не подтверждена** — краши маскировались агрессивным throttling (`MAX_*_PER_FRAME=1`), а не устранялись.

Актуальная оценка и план стабилизации — в `docs/VIVID_FLUX_CURRENT_VISION.md` и `docs/organization/ROADMAP_TERRAIN_STABILIZATION.md`.