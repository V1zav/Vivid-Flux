# VividTerrainManager — Phase 2 Implementation Design (2026-08-06)

## Цель

Превратить God Object (`vivid_terrain_manager.cpp`, 2203 строки) в тонкий фасад + 4 подсистемы + кэш-хаб. Эволюционный split, без rewrite.

## Классы

| Класс | Файлы | Владение | Thread |
|---|---|---|---|
| `VividTerrainManager` (фасад) | vivid_terrain_manager.h/.cpp | сцена, exported properties, `_ready/_process/_notification`, bind_methods | main only |
| `VividTerrainCacheHub` | vivid_terrain_cache_hub.h (header-only) | heightmap_cache + heightmap_cache_lru, edge_height_cache, мутексы | слой данных для worker |
| `VividChunkStreamer` | vivid_chunk_streamer.h/.cpp | active_chunks, unused_chunks, spawn/despawn, visibility, pool | main only |
| `VividTerrainGenerator` | vivid_terrain_generator.h/.cpp | generation_queue, background finalize, voxelization/LOD очереди, worker tasks, deferred jobs | worker → main (POD/queue) |
| `VividCollisionManager` | vivid_collision_manager.h/.cpp | collision create/destroy, throttling, shape policy | main only |
| `VividTerrainPersistence` | vivid_terrain_persistence.h/.cpp | save/load через VividWorldSaveSystem, deferred save jobs, pregen save | main only |

## Владение полями (карта)

- `active_chunks`, `unused_chunks`, `spawn_queue`, `last_player_chunk` → **Streamer**
- `generation_queue`, `background_generation_queue`, `voxelization_queue`, `lod_upgrade_queue`,
  `voxelization_result_queue`, `lod_upgrade_result_queue`, `deferred_job_queue`, dedup maps,
  worker task data structs → **Generator**
- `heightmap_cache`, `heightmap_cache_lru`, `edge_height_cache` + мутексы → **CacheHub**
- `collision_radius_chunks`, `collision_frame_counter`, `MAX_COLLISION_PER_FRAME`,
  `COLLISION_FRAME_INTERVAL` → **CollisionManager**
- `save_system` (Node child), seed-aware methods, load/save world → **Persistence**
- `update_timer`, biome signals, material, LOD params, seed setters, pregen orchestration → **Facade**

## Границы main/worker

- Worker задачи (`_voxelize_chunk_task`, `_lod_upgrade_task`) живут в `VividTerrainGenerator`.
  Worker НЕ трогает Godot Object API: работает только с POD/copied data (`VoxelizationTaskData`,
  `LodUpgradeTaskData`) и ObjectID. Результаты кладутся в thread-safe command queues под мутексом.
- Main thread (`_process` → `generator.process_*`) забирает результаты и применяет к
  Node/Resource (`finalize_voxel_mesh`, `_upgrade_voxel_lod`).
- Worker читает heightmap через **копию** в task_data (брать под `cache_hub->heightmap_cache_mutex`).
- `active_chunks` / `unused_chunks` lifecycle — только main thread (Streamer).

## Lock hierarchy (мутексы)

1. `cache_hub->heightmap_cache_mutex` → может захватить `cache_hub->edge_cache_mutex`
   (в `_evict_old_cache_entries`). Никогда не в обратном порядке.
2. `generator->generation_queue_mutex` / `background_generation_queue_mutex` /
   `deferred_job_queue_mutex` / `voxelization_*` / `lod_upgrade_*` / `dedup_mutex` —
   независимы друг от друга; не вложенные.
3. Цель — не плодить новые мутексы сверх уже существующих (переносим 1-в-1).

## Фасад — thin wrappers

- `spawn_all_cached_chunks`, `_spawn_batch` → streamer
- `pregenerate_world`, `generate_chunk_data`, `queue_voxelize_chunk` → generator/persistence
- `reconfigure_all_chunks`, `force_editor_refresh`, `regenerate_all_visible_chunks`,
  `_clear_all_chunks`, `_reset_terrain_for_new_seed` → оркестрация через подсистемы
- Сеттеры (`set_seed`, `set_biome_data`, `set_render_distance`, `set_chunk_size`,
  `set_terrain_material`, `set_hysteresis_chunks`, `set_collision_radius_chunks`) —
  остаются на фасаде (GDScript API), внутренне делегируют подсистемам.