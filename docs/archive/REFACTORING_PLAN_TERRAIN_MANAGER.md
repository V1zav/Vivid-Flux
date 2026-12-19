# Refactoring Plan: VividTerrainManager Decomposition

**Дата начала:** 2026-08-05  
**Статус:** В процессе  
**Цель:** Разбить God Object (2203 строки) на специализированные компоненты

---

## Проблема

`VividTerrainManager` отвечает за:
1. Streaming чанков вокруг игрока
2. Pooling неиспользуемых чанков
3. Диспетчеризацию worker tasks (voxelization, LOD upgrade)
4. Управление результатами из worker threads (command queues)
5. Управление коллизиями
6. Сохранение/загрузку через `VividWorldSaveSystem`
7. Управление материалами и биомами
8. Синхронизацию краёв чанков
9. Управление кэшами (heightmap, edge heights)

**Метрики:**
- 2203 строки кода
- 10+ мьютексов
- 7+ очередей команд
- ~50 методов

---

## План Декомпозиции

### Фаза 1: Выделение Streaming System

**Новый класс:** `VividTerrainStreaming`

**Ответственность:**
- `update_streaming()` — определение видимых чанков
- `spawn_chunk()` — создание новых чанков
- `despawn_chunk()` — удаление далёких чанков
- `world_to_chunk_coords()` — утилиты координат
- Управление `active_chunks` HashMap

**Зависимости:**
- Читает: `player_position`, `render_distance`, `chunk_size`
- Вызывает: `ChunkPool::acquire()`, `ChunkPool::release()`
- Оповещает: `VoxelizationDispatcher::queue_voxelize()`

**Мьютексы:**
- `active_chunks_mutex` (новый, добавим для безопасности)

---

### Фаза 2: Выделение Chunk Pool System

**Новый класс:** `VividTerrainChunkPool`

**Ответственность:**
- `unused_chunks` List управление
- `acquire_chunk()` — получить чанк из пула или создать новый
- `release_chunk()` — вернуть чанк в пул
- `cleanup_old_chunks()` — удаление старых неиспользуемых чанков (LRU)
- Лимит пула (`MAX_UNUSED_CHUNKS = 64`)

**Зависимости:**
- Создаёт: `VividTerrainChunk` через `memnew()`
- Очищает: `chunk->cleanup_resources()`

**Мьютексы:**
- `pool_mutex`

---

### Фаза 3: Выделение Voxelization Dispatcher

**Новый класс:** `VividVoxelizationDispatcher`

**Ответственность:**
- `queue_voxelize_chunk()` — добавить в очередь
- `process_voxelization_queue()` — dispatch до N tasks per frame
- `process_voxelization_results()` — обработка результатов из worker threads
- `_voxelize_chunk_task()` — static worker функция
- Управление `voxelization_queue`, `voxelization_result_queue`
- Deduplication flags (`is_queued_for_voxelize`)

**Зависимости:**
- Читает: `VividTerrainChunk::get_cached_heightmap()` через mutex
- Вызывает: `WorkerThreadPool::add_native_task()`
- Пишет: `VividSparseVoxelChunk::finalize_voxel_mesh()`

**Мьютексы:**
- `voxelization_queue_mutex`
- `voxelization_result_queue_mutex`
- `dedup_mutex`

---

### Фаза 4: Выделение LOD Upgrade Dispatcher

**Новый класс:** `VividLodUpgradeDispatcher`

**Ответственность:**
- `queue_lod_upgrade()` — добавить в очередь
- `process_lod_upgrade_queue()` — dispatch до N tasks per frame
- `process_lod_upgrade_results()` — обработка результатов
- `_lod_upgrade_task()` — static worker функция
- Управление `lod_upgrade_queue`, `lod_upgrade_result_queue`

**Зависимости:**
- Вызывает: `WorkerThreadPool::add_native_task()`
- Пишет: `VividSparseVoxelChunk::_upgrade_voxel_lod()`

**Мьютексы:**
- `lod_upgrade_queue_mutex`
- `lod_upgrade_result_queue_mutex`

---

### Фаза 5: Выделение Collision Manager

**Новый класс:** `VividTerrainCollisionManager`

**Ответственность:**
- `update_collisions()` — создание/удаление коллизий вокруг игрока
- `create_collision_at()` — создать коллизию для чанка
- Управление `collision_distance`

**Зависимости:**
- Читает: `active_chunks` (через Streaming)
- Вызывает: `VividTerrainChunk::create_collision()`

**Мьютексы:**
- Нет (только main thread)

---

### Фаза 6: Выделение Edge Sync Manager

**Новый класс:** `VividTerrainEdgeSyncManager`

**Ответственность:**
- `edge_height_cache` HashMap
- `compute_edge_heights_from_data()` — статические утилиты
- Синхронизация краёв между соседними чанками

**Зависимости:**
- Читает: `VividTerrainChunk::height_data_cache`

**Мьютексы:**
- `edge_cache_mutex`

---

### Фаза 7: Обновлённый VividTerrainManager (Orchestrator)

**Остаётся:**
- Конструктор/деструктор
- `_ready()`, `_process()`
- Ссылки на подкомпоненты:
  - `VividTerrainStreaming* streaming`
  - `VividTerrainChunkPool* chunk_pool`
  - `VividVoxelizationDispatcher* voxel_dispatcher`
  - `VividLodUpgradeDispatcher* lod_dispatcher`
  - `VividTerrainCollisionManager* collision_manager`
  - `VividTerrainEdgeSyncManager* edge_sync`
- Настройки (getters/setters):
  - `chunk_size`, `render_distance`, `collision_distance`
  - `seed`, `biome_data`, `terrain_material`
- Интеграция с `VividWorldSaveSystem`
- `_bind_methods()` для экспорта в Godot

**Мьютексы:**
- `chunk_data_mutex` (общий для межкомпонентной синхронизации)

**Размер:** ~300-400 строк (orchestration only)

---

## Порядок Реализации

### Шаг 1: Создание VividTerrainChunkPool (самый простой)
- Создать `vivid_terrain_chunk_pool.h/.cpp`
- Перенести `unused_chunks` логику
- Добавить `MAX_UNUSED_CHUNKS = 64` лимит
- Обновить `VividTerrainManager` для использования пула

### Шаг 2: Создание VividTerrainEdgeSyncManager
- Создать `vivid_terrain_edge_sync_manager.h/.cpp`
- Перенести `edge_height_cache` и `edge_cache_mutex`
- Сделать методы статическими (не требует состояния)

### Шаг 3: Создание VividTerrainCollisionManager
- Создать `vivid_terrain_collision_manager.h/.cpp`
- Перенести `update_collisions()` логику
- Принимает ссылку на `active_chunks` (read-only)

### Шаг 4: Создание VividVoxelizationDispatcher (сложный)
- Создать `vivid_voxelization_dispatcher.h/.cpp`
- Перенести все voxelization queues + мьютексы
- Перенести `_voxelize_chunk_task()` static функцию
- Обновить task data структуры

### Шаг 5: Создание VividLodUpgradeDispatcher
- Создать `vivid_lod_upgrade_dispatcher.h/.cpp`
- Перенести все LOD upgrade queues + мьютексы
- Перенести `_lod_upgrade_task()` static функцию

### Шаг 6: Создание VividTerrainStreaming (самый сложный)
- Создать `vivid_terrain_streaming.h/.cpp`
- Перенести `update_streaming()`, `spawn_chunk()`, `despawn_chunk()`
- Добавить `active_chunks_mutex`
- Интегрировать с пулом и диспетчерами

### Шаг 7: Рефакторинг VividTerrainManager (финал)
- Удалить перенесённый код
- Заменить прямые вызовы на вызовы через подкомпоненты
- Обновить `_bind_methods()`
- Проверить сборку

---

## Метрики Успеха

| Метрика | До | Цель | После |
|---------|-----|------|-------|
| Строк кода в Manager | 2203 | <400 | TBD |
| Количество мьютексов | 10+ | 2-3 | TBD |
| Количество классов | 1 | 7 | TBD |
| Среднее количество методов | 50 | <10 | TBD |

---

## Риски и Митигация

**Риск 1:** Сломать threading model при переносе
- **Митигация:** Тщательное тестирование после каждого шага, сохранение всех `PROFESSIONAL NOTE` комментариев

**Риск 2:** Регрессия производительности из-за дополнительных вызовов функций
- **Митигация:** Использование inline функций, передача по ссылке, профилирование после рефакторинга

**Риск 3:** Циклические зависимости между компонентами
- **Митигация:** Чёткая иерархия зависимостей (Manager → Dispatchers → Pool), use forward declarations

---

## Обновление Документации

После каждого шага:
1. Обновить `CODE_AUDIT_2026-08-05.md` — отметить прогресс декомпозиции
2. Обновить `BASELINE_BEHAVIOR.md` — обновить метрики God Object
3. Обновить `ROADMAP_TERRAIN_STABILIZATION.md` — отметить завершённую Фазу 3.1
4. Создать `ARCHITECTURE_TERRAIN_SYSTEM.md` — документация новой архитектуры

---

## Следующие Действия

1. **Сейчас:** Создать `VividTerrainChunkPool` (Шаг 1)
2. **Затем:** Создать `VividTerrainEdgeSyncManager` (Шаг 2)
3. **Затем:** Продолжить по плану до завершения

---

*Этот план будет обновляться по мере выполнения рефакторинга.*
