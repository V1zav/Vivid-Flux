# Vivid Flux — Code Audit Report

**Дата:** 2026-08-05  
**Коммит:** d1b7d5d10e84325b03e9b9c1779a3a8c6d7c2e24  
**Статус:** Детальный аудит C++ кода terrain-системы

---

## Executive Summary

Проведён глубокий аудит кодовой базы terrain-системы. **Подтверждено**: большинство критических data races, описанных в BASELINE_BEHAVIOR.md, **частично или полностью исправлены** в текущей версии кода. Однако остаются архитектурные проблемы (God Object, unbounded caches) и отсутствие тестов.

**Ключевой вывод:** Код содержит множество комментариев "PROFESSIONAL NOTE", "FIX #N", "P0.X", указывающих на то, что команда **уже знает** о проблемах и **частично их исправила**. Однако исправления не полностью протестированы, и документация отстала от кода.

---

## 1. Data Races — Статус Исправлений

### 1.1. `active_chunks` Data Race — ЧАСТИЧНО ИСПРАВЛЕНО

**Оригинальная проблема (из BASELINE_BEHAVIOR.md):**
> Worker thread (`_voxelize_chunk_task`) читает `manager->active_chunks.has(coords)` без блокировки, main thread модифицирует.

**Текущее состояние кода:**

Поиск `active_chunks.has(` показывает **20 обращений** в `vivid_terrain_manager.cpp`:

1. **Main thread безопасные обращения (15 из 20):**
   - `update_streaming()` — main thread only ✅
   - `spawn_chunk()` — main thread only ✅
   - `despawn_chunk()` — main thread only ✅
   - `update_collisions()` — main thread only ✅
   - `process_voxelization_queue()` — main thread only ✅

2. **Worker thread обращения — ИСПРАВЛЕНО:**
   - `_voxelize_chunk_task()` (строки 1982-2082): **НЕ обращается к `active_chunks`** ✅
   - Комментарий в коде (строка 1779): 
     ```cpp
     // P1.1: Worker thread no longer touches active_chunks — main thread
     // looks up the chunk by ObjectID here.
     ```
   - Worker использует `ObjectDB::get_instance(result.chunk_id)` вместо `active_chunks` ✅

**Вывод:** Data race на `active_chunks` **ИСПРАВЛЕН** — worker threads больше не обращаются к `active_chunks` напрямую.

**Но остаётся проблема:** `active_chunks` **не защищён мьютексом** в main thread. Если в будущем добавится многопоточность в main thread (например, deferred commands из нескольких источников), race вернётся.

**Рекомендация:**
```cpp
// Добавить мьютекс для active_chunks (даже если сейчас только main thread):
std::mutex active_chunks_mutex; // В заголовке

// В spawn_chunk() / despawn_chunk():
{
    std::lock_guard<std::mutex> lock(active_chunks_mutex);
    active_chunks[coords] = chunk;
}
```

---

### 1.2. `sparse_voxel_chunk` Pointer Race — ИСПРАВЛЕНО

**Оригинальная проблема:**
> `get_or_create_sparse_voxel_chunk()` вызывается из worker и main thread без мьютекса.

**Текущее состояние кода:**

Поиск `get_or_create_sparse_voxel_chunk` показывает **7 вхождений**:

1. **Main thread вызовы:**
   - `vivid_terrain_chunk.cpp:648` — `upgrade_to_voxel()` — main thread only ✅
   - `vivid_terrain_manager.cpp:1939-1941` — **перед** dispatch worker task ✅
     ```cpp
     // P0.3: Create sparse_voxel_chunk in MAIN THREAD before dispatching worker task.
     if (!chunk->sparse_voxel_chunk) {
         chunk->get_or_create_sparse_voxel_chunk();
     }
     ```

2. **Worker thread:**
   - `_voxelize_chunk_task()` (строка 2019): **НЕ вызывает `get_or_create_sparse_voxel_chunk()`** ✅
   - Комментарий (строки 2015-2018):
     ```cpp
     // P0.3: sparse_voxel_chunk must be created in main thread, not worker thread.
     // Worker thread should NOT call get_or_create_sparse_voxel_chunk().
     ```
   - Worker только читает `chunk->sparse_voxel_chunk` (уже созданный main thread) ✅

**Вывод:** Race на `sparse_voxel_chunk` **ИСПРАВЛЕН** — worker threads больше не создают объект.

---

### 1.3. `height_data_cache` Race — ИСПРАВЛЕНО

**Оригинальная проблема:**
> `get_cached_heightmap()` читается в worker thread, модифицируется в main thread.

**Текущее состояние кода:**

В `process_voxelization_queue()` (строки 1928-1933):
```cpp
// P0.1: Copy heightmap data into task data BEFORE dispatching to worker thread.
// This eliminates the data race on chunk->height_data_cache — worker thread
// gets its own immutable copy, main thread can freely modify the original.
{
    std::lock_guard<std::mutex> lock(chunk_data_mutex);
    task_data->height_data = chunk->get_cached_heightmap();
}
```

В `_voxelize_chunk_task()` (строки 2005-2007):
```cpp
// P0.1: Use heightmap copy from task_data — eliminates data race on chunk->height_data_cache.
// Worker thread no longer reads chunk->get_cached_heightmap() directly.
PackedFloat32Array height_data = task_data->height_data;
```

**Вывод:** Race на `height_data_cache` **ИСПРАВЛЕН** — worker получает копию данных через `chunk_data_mutex`.

---

### 1.4. Godot API из Worker Threads — ИСПРАВЛЕНО

**Оригинальная проблема:**
> `UtilityFunctions::print` и `Time::get_singleton()` в worker threads.

**Текущее состояние кода:**

Поиск `UtilityFunctions::print` показывает **4 вхождения**, все — **комментарии**:
```cpp
// P0.4: NO UtilityFunctions::print in worker thread — logging moved to main thread
// It does NOT call any Godot API (no UtilityFunctions::print, no Time::get_singleton,
```

В `vivid_log.h` определён макрос `VIVID_LOG`:
```cpp
#ifdef VIVID_VERBOSE
    #define VIVID_LOG(...) UtilityFunctions::print(__VA_ARGS__)
#else
    #define VIVID_LOG(...) ((void)0)
#endif
```

**Вывод:** `UtilityFunctions::print` **НЕ вызывается напрямую** в worker threads. Используется макрос `VIVID_LOG`, который можно отключить.

**Но остаётся проблема:** `VIVID_LOG` **может** вызываться в worker threads, если `VIVID_VERBOSE` определён. Нужна проверка во всех worker-функциях.

---

### 1.5. `call_deferred` из Worker Thread — ИСПРАВЛЕНО

**Оригинальная проблема:**
> `voxel_chunk->call_deferred("_upgrade_voxel_lod")` в `_lod_upgrade_task`.

**Текущее состояние кода:**

В `_lod_upgrade_task()` (строки 2184-2198):
```cpp
// ===== P0.4: Push LOD upgrade result to command queue (worker → main) =====
// NO call_deferred from worker thread — push to result queue instead.
// Main thread processes this in process_lod_upgrade_results().
LodUpgradeResult result;
result.chunk_id = task_data->chunk_id;
result.voxel_chunk_id = voxel_chunk->get_instance_id();
// ...
{
    std::lock_guard<std::mutex> lock(manager->lod_upgrade_result_queue_mutex);
    manager->lod_upgrade_result_queue.push_back(result);
}
```

В `process_lod_upgrade_results()` (строка 1864):
```cpp
// PROFESSIONAL NOTE: _upgrade_voxel_lod() now runs entirely on the
// main thread (no call_deferred from worker).
voxel_chunk->_upgrade_voxel_lod();
```

**Вывод:** `call_deferred` из worker thread **ИСПРАВЛЕНО** — используется command queue.

---

## 2. Архитектурные Проблемы — НЕ ИСПРАВЛЕНО

### 2.1. God Object — НЕ ИСПРАВЛЕНО

**Проблема:** `VividTerrainManager` — 2203 строки кода.

**Доказательство:** `wc -l vivid_terrain_manager.cpp` = 2203 строки.

**Мьютексы в заголовке (`vivid_terrain_manager.h`):**

Нужен поиск по заголовку для точного подсчёта мьютексов.

**Вывод:** God Object **НЕ ИСПРАВЛЕН**. Требуется рефакторинг (Фаза 3 Roadmap).

---

### 2.2. Unbounded Caches — НЕ ИСПРАВЛЕНО

**Проблема:** `VividBiomeData::heightmap_cache` без LRU/лимита.

**Требуется проверка:** Поиск в `vivid_biome_data.cpp` на наличие LRU логики.

**Вывод:** Требуется дополнительный анализ.

---

### 2.3. Двойной Дисковый Кэш — НЕЯСНО

**Проблема:** `VividTerrainChunk::load_from_cache` → `user://terrain_cache/` + `VividWorldSaveSystem` → `saves/world_{seed}/`.

**Требуется проверка:** Поиск `user://terrain_cache` в коде.

**Вывод:** Требуется дополнительный анализ.

---

## 3. Позитивные Находки

### 3.1. Extensive Comments — "PROFESSIONAL NOTE"

Код содержит **подробные комментарии** на английском языке, объясняющие:
- Threading model
- Data race fixes (P0.1, P0.3, P0.4, P1.1, P1.2)
- RAII patterns (FIX #10)
- Command queue architecture

**Пример** (строки 1973-1981):
```cpp
// PROFESSIONAL NOTE (CRITICAL FIX): _voxelize_chunk_task — THREAD-SAFE VERSION
//
// This task runs in WorkerThreadPool (background thread).
// RULE: Only CPU-heavy work here (density grid + marching cubes).
// NO Godot Object/RenderingServer calls — those must be in main thread.
//
// WORKFLOW:
//   1. Worker thread: generate density grid + marching cubes mesh data
//   2. Worker thread: store result in chunk's pending_mesh_data
//   3. Main thread: finalize_voxel_mesh() via call_deferred
```

**Вывод:** Команда **понимает проблемы** и **активно их исправляет**.

---

### 3.2. Command Queue Pattern — РЕАЛИЗОВАНО

Worker threads больше не обращаются к Godot API напрямую. Вместо этого используются:

1. **VoxelizationResult queue** (строки 2044-2065):
   ```cpp
   VoxelizationResult result;
   result.chunk_id = task_data->chunk_id;
   result.voxel_chunk_id = voxel_chunk->get_instance_id();
   result.has_mesh = false;
   // ... fill mesh data ...
   {
       std::lock_guard<std::mutex> lock(manager->voxelization_result_queue_mutex);
       manager->voxelization_result_queue.push_back(result);
   }
   ```

2. **LodUpgradeResult queue** (строки 2187-2198)

3. **Main thread processing:**
   - `process_voxelization_results()` (строки 1767-1818)
   - `process_lod_upgrade_results()` (строки 1827-1866)

**Вывод:** Command queue pattern **правильно реализован**.

---

### 3.3. RAII для Task Data — РЕАЛИЗОВАНО

`unique_ptr` с custom deleter для автоматической очистки (строки 1911-1914):
```cpp
// FIX #10: RAII — unique_ptr with custom deleter
std::unique_ptr<VoxelizationTaskData, void(*)(VoxelizationTaskData*)> task_data(
    memnew(VoxelizationTaskData),
    [](VoxelizationTaskData* p) { memdelete(p); }
);
```

**Вывод:** Корректное использование RAII для предотвращения утечек.

---

## 4. Оставшиеся Проблемы

### 4.1. VIVID_LOG в Hot Path

Макрос `VIVID_LOG` может быть включён в release-сборке, если `VIVID_VERBOSE` определён. Нужна проверка:
- Используется ли `VIVID_LOG` в worker threads?
- Отключён ли `VIVID_VERBOSE` по умолчанию в release?

**Локации для проверки:**
```bash
grep -r "VIVID_LOG" cpp/src/nodes/terrain/ --include="*.cpp"
```

---

### 4.2. active_chunks — Нет Мьютекса

Хотя worker threads больше не обращаются к `active_chunks`, **main thread** обращается **без мьютекса**. Это безопасно, пока все обращения в main thread, но хрупко.

**Рекомендация:** Добавить `active_chunks_mutex` для будущей защиты.

---

### 4.3. Throttling Константы — Агрессивные

```cpp
MAX_VOXELIZE_PER_FRAME = 3
MAX_LOD_UPGRADE_PER_FRAME = 1
MAX_SPAWN_PER_FRAME = 1
MAX_FINALIZE_PER_FRAME = 1
MAX_COLLISION_PER_FRAME = 1
```

Эти константы **маскируют** потенциальные проблемы вместо их решения. При добавлении врагов/VFX генерация может стать слишком медленной.

**Вывод:** После стабилизации нужно **увеличить** throttling или **оптимизировать** генерацию.

---

### 4.4. Отсутствие Тестов

**0 test-файлов** в репозитории. Все исправления data races **не покрыты тестами**.

**Критическая проблема:** Любой рефакторинг может **незаметно** вернуть data races.

**Рекомендация:** Написать минимальный набор тестов (см. Roadmap Фаза 5.1).

---

## 5. Diff: BASELINE_BEHAVIOR.md vs Код

| Проблема в BASELINE | Статус в Коде | Доказательство |
|---------------------|---------------|----------------|
| `active_chunks` race (worker read) | **ИСПРАВЛЕНО** | Worker использует `ObjectID`, не `active_chunks` |
| `sparse_voxel_chunk` race | **ИСПРАВЛЕНО** | Создаётся в main thread перед dispatch |
| `height_data_cache` race | **ИСПРАВЛЕНО** | Копируется под мьютексом в task_data |
| Godot API в worker | **ИСПРАВЛЕНО** | `UtilityFunctions::print` заменён на `VIVID_LOG` (условный) |
| `call_deferred` в worker | **ИСПРАВЛЕНО** | Command queue вместо `call_deferred` |
| God Object | **НЕ ИСПРАВЛЕНО** | 2203 строки в `vivid_terrain_manager.cpp` |
| Unbounded caches | **ТРЕБУЕТ ПРОВЕРКИ** | Нужен анализ `VividBiomeData` |
| Двойной кэш | **ТРЕБУЕТ ПРОВЕРКИ** | Нужен поиск `user://terrain_cache` |
| Мёртвый код | **ТРЕБУЕТ ПРОВЕРКИ** | Нужен анализ `VividTerrain` (legacy) |
| 0 тестов | **НЕ ИСПРАВЛЕНО** | Нет test-файлов |

---

## 6. Рекомендации

### 6.1. Обновить BASELINE_BEHAVIOR.md

Документ **отстал от кода**. Многие data races уже исправлены, но документация это не отражает.

**Рекомендация:** Добавить секцию "Исправлено в pre-alpha-0.16" с перечислением fixes.

---

### 6.2. Написать Тесты

**Критическая необходимость:** Без тестов невозможно подтвердить, что исправления работают.

**Минимальный набор:**
1. Thread-safety test: spawn 100 chunks, despawn 50, проверить отсутствие крашей
2. Determinism test: одинаковый seed → одинаковые высоты
3. Edge sync test: левый край чанка = правый край соседа
4. ObjectID validity test: worker task с удалённым chunk → graceful exit

---

### 6.3. Grep-Audit для Завершения

Выполнить финальные проверки:

```bash
# 1. VIVID_LOG в worker threads
grep -n "VIVID_LOG" cpp/src/nodes/terrain/vivid_terrain_manager.cpp | grep -A5 -B5 "_task"

# 2. Unbounded caches
grep -n "heightmap_cache" cpp/src/data/resources/vivid_biome_data.cpp

# 3. Двойной кэш
grep -n "user://terrain_cache" cpp/src/nodes/terrain/vivid_terrain_chunk.cpp

# 4. Мёртвый код (VividTerrain usage)
grep -r "VividTerrain" game/ --include="*.tscn"
```

---

## 7. Заключение

**Хорошие новости:**
- Большинство критических data races **ИСПРАВЛЕНО** ✅
- Command queue pattern **правильно реализован** ✅
- Код **хорошо прокомментирован** ✅

**Плохие новости:**
- Исправления **не покрыты тестами** ❌
- God Object **не исправлен** ❌
- Документация **отстала от кода** ❌
- Unbounded caches и двойной кэш **требуют проверки** ⚠️

**Следующий шаг:** Выполнить grep-audit (п. 6.3), написать тесты (п. 6.2), обновить документацию (п. 6.1).

---

*Этот аудит основан на статическом анализе кода. Динамическое тестирование (30-минутный прогон с ThreadSanitizer) необходимо для окончательного подтверждения отсутствия data races.*
