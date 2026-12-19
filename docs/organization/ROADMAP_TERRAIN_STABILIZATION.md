# Vivid Flux — Roadmap: стабилизация Terrain / GDExtension

Дата: 2026-08-05
Статус: после аудита, первая успешная сборка libvividflux.dll

---

## 1. Цель этапа

Сделать terrain-систему детерминированно стабильной: ни одного краша (signal 11 / Jolt job overflow / use-after-free) при стриминге чанков, вокселизации, LOD-переключениях и смене seed в течение 30 минут активного перемещения игрока. После этого этапа можно безопасно надстраивать геймплей (игрок-боёвка, враги, VFX, руны) поверх terrain API, не боясь, что каждый новый обращение к `get_chunk_at` или `get_density` уронит движок. «Готово» = фундамент, на котором можно строить вертикальный срез без постоянного тушения пожаров в многопоточности.

---

## 2. Принципы

- **Worker threads не трогают Godot Object напрямую.** Worker thread не вызывает методы `Node`, `MeshInstance3D`, `ObjectDB::get_instance` с последующим обращением к полям. Вся коммуникация worker → main — через command queue (POD-структуры, не Object*).
- **Минимум мьютексов, документированная иерархия.** Цель: 2–3 мьютекса на всю terrain-систему с чётко заданным порядком блокировки. Запрет nested locking без явного обоснования.
- **Сначала стабильность, потом фичи.** Никаких новых генераторов, биомов, рун, врагов до закрытия P0-блокеров. Фичи на нестабильном фундаменте = удвоение техдолга.
- **Каждый пункт — проверяемый результат.** Нет «улучшить», «оптимизировать», «рефакторить». Только: «крашей 0 за N прогонов», «мьютексов ≤ 3», «print в hot path = 0».
- **Не переписываем с нуля.** Эволюционный рефакторинг: изолируем проблемы, чиним точечно, сохраняя рабочую сборку на каждом шаге.

---

## 3. Фазы (по порядку)

### Фаза 0 — Защита текущего состояния

**Цель:** зафиксировать работающую точку, чтобы любой регресс был виден.

- `git tag pre-stabilization-audit` на текущем коммите (d1b7d5d). Это baseline: если после рефакторинга что-то сломалось сильнее — откатываемся сюда.
- Зафиксировать в `docs/BASELINE_BEHAVIOR.md` (отдельный файл, не здесь): текущее поведение — краш при X, фриз при Y, OOM при Z. Это не баг-лист, это «известное дно», от которого меряем улучшение.
- Скопировать `TODO_CODE_REVIEW.md` в `docs/archive/TODO_CODE_REVIEW_2026-04-03.md` — историческая справка, больше не правится. Текущий `TODO_CODE_REVIEW.md` с самооценкой «10/10» — удалить из корня, он вводит в заблуждение.
- Снапшот `game/bin/libvividflux.dll` — рабочая сборка, чтобы сравнивать regression.

**Критерий «готово»:** git tag создан, baseline-документ зафиксирован, старый self-congratulatory review убран из active контекста.

---

### Фаза 1 — P0: Thread-safety (блокеры крашей)

Эта фаза — **блокер всего остального**. Пока здесь не закрыто, любые новые фичи — минирование поля.

#### 1.1. `active_chunks` data race

- **Проблема:** `HashMap<Vector2i, VividTerrainChunk*> active_chunks` в `VividTerrainManager` модифицируется в main thread (`update_streaming`, `spawn_chunk`, `despawn_chunk`, `update_collisions`) и читается в worker thread (`_voxelize_chunk_task`, строка ~1763: `manager->active_chunks.has(coords)`) **без блокировки**. `chunk_data_mutex` объявлен, но нигде не используется для защиты `active_chunks`. Это UB — возможен signal 11, тихая порча данных, use-after-free.
- **Целевой результат:** Worker threads **не обращаются** к `active_chunks` напрямую. Worker получает `ObjectID` чанка в `VoxelizationTaskData` (уже есть), но не делает `manager->active_chunks.has(coords)`. Вместо этого worker кладёт результат в command queue, main thread забирает и сам ищет чанк в `active_chunks`.
- **Критерий «готово»:** `grep -r "active_chunks" --include="*.cpp"` показывает обращения к `active_chunks` **только** в методах, вызываемых из `_process` / `_ready` / `_notification` / timer callback (main thread). В `_voxelize_chunk_task` / `_lod_upgrade_task` — 0 обращений к `active_chunks`.
- **Риски:** Если worker'у нужен chunk для записи результата — он должен использовать `ObjectID` + `ObjectDB::get_instance` (уже есть паттерн), но **не** `active_chunks`. Проверить, что `ObjectDB::get_instance` + `is_queued_for_deletion` достаточно; если chunk уже удалён — worker молча завершается (уже реализовано, проверить корректность).

#### 1.2. `sparse_voxel_chunk` pointer race

- **Проблема:** `VividTerrainChunk::sparse_voxel_chunk` — raw pointer, создаваемый в `get_or_create_sparse_voxel_chunk()`. Этот метод вызывается из worker thread (`_voxelize_chunk_task`, строка ~1855) и из main thread (`process_lod_upgrade_queue`, строка ~1939). Нет мьютекса на `sparse_voxel_chunk`. Worker может создать объект, а main thread в этот момент читает `chunk->sparse_voxel_chunk` — race на pointer. Дополнительно: `call_deferred("add_child", sparse_voxel_chunk)` — объект возвращается до того, как он в дереве. Worker обращается к нему до `add_child` — UB.
- **Целевой результат:** `sparse_voxel_chunk` создаётся **только в main thread**. Worker thread не вызывает `get_or_create_sparse_voxel_chunk()`. Вместо этого: main thread заранее создаёт `VividSparseVoxelChunk` при спавне чанка (если включён voxel mode), worker только заполняет его данными (через command queue или напрямую в POD-поля, не трогая Godot API).
- **Критерий «готово»:** `grep -r "get_or_create_sparse_voxel_chunk" --include="*.cpp"` — вызов только из main-thread методов (`spawn_chunk`, `_ready`, `force_editor_refresh`). В `_voxelize_chunk_task` / `_lod_upgrade_task` — 0 вызовов.
- **Риски:** Если worker'у нужен `VividSparseVoxelChunk*` для записи density grid — передавать его через `ObjectID` (как chunk), но density grid должен быть POD-структурой (`std::vector<float>`), не Godot Object. Проверить, что `generate_sparse_voxels_from_heightmap` и `generate_voxel_mesh` не вызывают Godot API (они должны быть CPU-only).

#### 1.3. Модель command queue (worker → main)

- **Проблема:** Текущая коммуникация worker → main — через `background_generation_queue` (с мьютексом) и `call_deferred`. Но `call_deferred` из worker thread на Godot Object, который может быть удалён — небезопасен (TOCTOU). `background_generation_queue` хранит `ChunkGenerationData` с `ObjectID` — правильно, но `process_background_queue` в main thread делает `ObjectDB::get_instance` + `cast_to` + `is_queued_for_deletion` — это правильно, но проверка `chunk->generation_state.load() != DATA_READY` делается **после** получения указателя, что всё ещё race (state может измениться между проверкой и использованием).
- **Целевой результат:** Единая `TerrainCommandQueue` (POD-структуры: `FinalizeMeshCommand { ObjectID chunk_id; MeshData mesh_data; }`, `VoxelizeCompleteCommand { ObjectID chunk_id; DensityGrid data; }`). Worker кладёт команды, main thread в `_process` забирает и выполняет. Никаких `call_deferred` из worker на Godot Object. Никаких прямых обращений worker'а к полям chunk, кроме POD-данных, переданных в task data.
- **Критерий «готово»:** В worker-thread функциях (`_voxelize_chunk_task`, `_lod_upgrade_task`, lambda в `generate_chunk_optimized`) — 0 вызовов `call_deferred`, 0 обращений к Godot API (`UtilityFunctions::print`, `mesh_instance->set_mesh`, `add_child`). Только CPU-работа + push в command queue.
- **Риски:** `MeshData` (vertices/normals/indices) — большие массивы, копирование в command queue = аллокации. Решение: `std::move`-семантика или pre-allocated buffer pool. Не критично для P0, но учесть в Фазе 3.

#### 1.4. `height_data_cache` на chunk — data race

- **Проблема:** `VividTerrainChunk::height_data_cache` (`PackedFloat32Array`) читается в worker thread (`_voxelize_chunk_task`, `chunk->get_cached_heightmap()`, строка ~1847) и модифицируется в main thread (`set_cached_heightmap`, `cleanup_resources`, `finalize_chunk_mesh`). `PackedFloat32Array` — не atomic, внутренний `Vector<float>` с COW. Race на внутренний pointer.
- **Целевой результат:** Worker thread получает heightmap **копией** в `VoxelizationTaskData` (или POD-структуре), не через `chunk->get_cached_heightmap()`. Main thread не модифицирует heightmap, пока worker держит копию.
- **Критерий «готово»:** `get_cached_heightmap()` не вызывается из worker-thread функций. В `VoxelizationTaskData` есть поле `PackedFloat32Array height_data` (копия), передаваемое при создании task.
- **Риски:** Копирование 1089 float (~4.3 KB) на каждый voxelize task — приемлемо. Для LOD upgrade — тоже копия, но меньше.

#### 1.5. Nested locking / deadlock потенциал

- **Проблема:** `_evict_old_cache_entries` берёт `heightmap_cache_mutex`, затем внутри — `edge_cache_mutex`. Если где-то блокировка в обратном порядке — deadlock. `_reset_terrain_for_new_seed` берёт `cache_mutex` для очистки обоих кэшей, но остальные методы используют раздельные мьютексы — несогласованность.
- **Целевой результат:** Документированная иерархия: `cache_mutex` (общий для heightmap + edge cache) > `generation_queue_mutex` > `voxelization_queue_mutex`. Запрет nested locking: если нужно взять два мьютекса — брать в порядке иерархии, отпускать в обратном.
- **Критерий «готово»:** В коде нет nested `lock_guard` (один `lock_guard` внутри другого) без комментария `// LOCK HIERARCHY: ...`. `cache_mutex` заменяет `heightmap_cache_mutex` + `edge_cache_mutex` (или наоборот — один мьютекс на оба кэша).
- **Риски:** Объединение мьютексов может увеличить contention. На P0-этапе это приемлемо — стабильность важнее скорости.

---

### Фаза 2 — Быстрые wins

Низкорисковые изменения, дающие немедленный эффект. Можно делать параллельно с Фазой 1, но не до закрытия P0.

#### 2.1. `UtilityFunctions::print` → verbose macro

- **Проблема:** ~40+ вызовов `UtilityFunctions::print` в hot path (`spawn_chunk`, `update_streaming`, `process_voxelization_queue`, `update_collisions`, `_pregen_process_chunk`). `print` синхронизирован, блокирует main thread при большом объёме. В release-сборке это убьёт FPS при добавлении врагов/пуль.
- **Целевой результат:** Макрос `VIVID_LOG(msg)` — раскрывается в `UtilityFunctions::print` только при `#ifdef VIVID_VERBOSE` (или `#ifdef DEBUG`). В release — no-op. Уровни: `VIVID_LOG`, `VIVID_WARN`, `VIVID_ERR` (err всегда включён).
- **Критерий «готово»:** `grep -r "UtilityFunctions::print" --include="*.cpp" --include="*.h"` в `cpp/src/` — 0 совпадений вне макроса. Release-сборка (`target=template_release`) — 0 print-вызовов в бинарнике (проверить через размер / strings).
- **Риски:** Если макрос неправильно раскрывается — можно пропустить важный error. `VIVID_ERR` всегда активен.

#### 2.2. Unbounded caches — лимиты / LRU

- **Проблема:** `VividBiomeData::heightmap_cache` — `mutable HashMap<Vector2i, PackedFloat32Array>` с мьютексом, но **без LRU и без лимита размера**. Для большого мира (rogue-lite, много биомов) — линейная утечка памяти. `VividTerrainManager::unused_chunks` — тоже без лимита.
- **Целевой результат:** `VividBiomeData::heightmap_cache` — лимит 256 чанков (настраиваемый), LRU eviction. `VividTerrainManager::unused_chunks` — лимит 64 чанка, при превышении — `queue_free` лишних.
- **Критерий «готово»:** При 30-минутном перемещении игрока по миру (render_distance=5, pregenerate_radius=12) — потребление памяти стабильно (не растёт линейно). Проверить через `OS::get_static_memory_usage()` в `_process` раз в 5 секунд.
- **Риски:** LRU eviction в `VividBiomeData` может сбросить кэш, нужный соседнему чанку. Решение: eviction только для чанков вне render_distance + hysteresis.

#### 2.3. Мёртвый код — кандидаты на удаление/изоляцию

- **Проблема:** Мёртвый код засоряет кодовую базу, вводит в заблуждение при чтении.
- **Кандидаты на удаление:**
  - `VividTerrain` (legacy `StaticBody3D` с одним мешем) — удалить класс + регистрацию в `register_types.cpp`. Заменён на `VividTerrainManager` + `VividTerrainChunk`.
  - `VividTerrainChunk::create_chunk_mesh_optimized()` — дублирует `build_mesh_from_cache()`, не вызывается.
  - `VividTerrainChunk::apply_generated_data()` — пустое тело.
  - `VividTerrainChunk::_log_chunk_spawned()` — пустое тело.
  - `VividTerrainChunk::_log_mesh_ready()` — пустое тело.
  - `VividTerrainManager::_log_chunk_spawned()` — пустое тело.
  - `VividTerrainManager::get_lod_stride()` — дублирует `VividTerrainChunk::get_lod_stride()`.
  - `VividTerrainManager::save_chunk_to_disk` / `load_chunk_from_disk` / `save_world_metadata` / `load_world_metadata` / `ensure_world_directory` — дублируют `VividWorldSaveSystem`, fallback-пути не используются (save_system всегда валиден).
- **Целевой результат:** Удалить или пометить `// DEPRECATED` с `[[deprecated]]`. Fallback-пути в `VividTerrainManager` — удалить, `save_system` — единственный путь к диску.
- **Критерий «готово»:** `grep -r "create_chunk_mesh_optimized\|apply_generated_data\|_log_chunk_spawned\|_log_mesh_ready" --include="*.cpp" --include="*.h"` — 0 вызовов (только объявления, помеченные deprecated, или полное удаление).
- **Риски:** `VividTerrain` может использоваться в `.tscn` сценах. Проверить через `grep -r "VividTerrain" game/` — если есть в `.tscn`, сначала убрать из сцен, потом удалить класс.

#### 2.4. Двойной дисковый кэш

- **Проблема:** `VividTerrainChunk::load_from_cache()` / `save_to_cache()` пишут в `user://terrain_cache/chunk_X_Z.bin`. `VividWorldSaveSystem` пишет в `saves/world_{seed}/chunks/`. Два разных кэша, конфликтующих. При смене seed старый кэш в `terrain_cache/` не инвалидируется.
- **Целевой результат:** `VividTerrainChunk::load_from_cache` / `save_to_cache` — удалить. Весь дисковый I/O — через `VividWorldSaveSystem`.
- **Критерий «готово»:** `grep -r "user://terrain_cache" --include="*.cpp"` — 0 совпадений.
- **Риски:** Старые файлы в `user://terrain_cache/` останутся на диске у пользователей. Решение: migration script (один раз при запуске) или просто игнорировать — новый путь не пересекается со старым.

---

### Фаза 3 — Архитектура

Рефакторинг God Object. **Только после закрытия Фазы 1** — иначе рефакторинг на нестабильной базе = умножение багов.

#### 3.1. Разбиение `VividTerrainManager`

- **Проблема:** `VividTerrainManager` — 2006 строк, 10+ мьютексов, 7+ очередей, persistence, LOD, collisions, voxelization, pre-generation, editor mode, streaming. God Object.
- **Целевой результат:** Разбить на 4 класса (не обязательно сразу все — поэтапно):
  1. `VividChunkStreamer` — `active_chunks`, `unused_chunks`, `update_streaming`, `spawn_chunk`, `despawn_chunk`, `is_chunk_visible`. Отвечает за lifecycle чанков.
  2. `VividTerrainGenerator` — `generate_chunk_data`, `pregenerate_world`, `_pregen_process_chunk`, `process_background_queue`, `generation_queue`, `background_generation_queue`. Отвечает за генерацию данных.
  3. `VividCollisionManager` — `update_collisions`, `collision_frame_counter`, `MAX_COLLISION_PER_FRAME`, `COLLISION_FRAME_INTERVAL`. Отвечает за коллизии.
  4. `VividTerrainPersistence` — делегирование к `VividWorldSaveSystem`, `deferred_job_queue`, `enqueue_save_job`, `process_deferred_jobs`. Отвечает за сохранение.
  `VividTerrainManager` остаётся фасадом (Node3D в сцене), делегирует вызовы подкомпонентам.
- **Критерий «готово»:** `wc -l cpp/src/nodes/terrain/vivid_terrain_manager.cpp` ≤ 500 строк (фасад + bind_methods). Каждый подкомпонент — отдельный `.h`/`.cpp`, ≤ 400 строк.
- **Риски:** Разбиение может сломать инварианты (например, `spawn_chunk` обращается к `heightmap_cache` и `save_system` одновременно). Решение: подкомпоненты общаются через `VividTerrainManager` (фасад), не напрямую. Или через чётко определённые интерфейсы.

#### 3.2. Сокращение мьютексов до 2–3

- **Проблема:** 10+ мьютексов без иерархии.
- **Целевой результат:** 3 мьютекса:
  1. `streaming_mutex` — защищает `active_chunks`, `unused_chunks` (только если main thread + command queue оба обращаются; если command queue полностью убирает прямой доступ worker'ов — мьютекс не нужен, только main thread).
  2. `generation_mutex` — защищает `generation_queue`, `background_generation_queue`, `voxelization_queue`, `lod_upgrade_queue` (все очереди генерации — один мьютекс, contention приемлем).
  3. `cache_mutex` — защищает `heightmap_cache`, `edge_height_cache`, `heightmap_cache_lru` (все кэши — один мьютекс).
  `dedup_mutex` — убрать, дедупликация через флаги в `VividTerrainChunk` (atomic). `deferred_job_queue_mutex` — объединить с `cache_mutex` или `generation_mutex`.
- **Критерий «готово»:** `grep -c "std::mutex" cpp/src/nodes/terrain/*.h` — ≤ 3 на все заголовки terrain-системы. Документированная иерархия в `docs/LOCK_HIERARCHY.md`.
- **Риски:** Объединение мьютексов = больше contention. На этапе стабилизации — приемлемо. Оптимизация contention — после P0.

---

### Фаза 4 — Коллизии и геймплей-готовность

#### 4.1. Trimesh-коллизия для `FULL_VOXEL`

- **Проблема:** `HeightMapShape3D` — 2D heightmap, не покрывает пещеры, нависания, воксельную геометрию. Для `FULL_VOXEL` чанков игрок проваливается в пещеры, враги застревают в нависаниях. Бои в воксельном рельефе невозможны.
- **Целевой результат:** Для `FULL_VOXEL` чанков — `ConcavePolygonShape3D` (trimesh) из воксельного меша. Для `HEIGHTMAP_ONLY` / `DEPTH_AWARE` — `HeightMapShape3D` (как сейчас). Переключение — по `VoxelRenderMode`.
- **Критерий «готово»:** Игрок не проваливается сквозь пол пещеры. Враг (CharacterBody3D) не застревает в нависании. Проверить на тестовой сцене с пещерой.
- **Риски:** Trimesh-коллизия дороже `HeightMapShape3D`. Применять только для LOD 0 чанков рядом с игроком (как сейчас с `HeightMapShape3D` — только LOD 0). `MAX_COLLISION_PER_FRAME` может потребовать увеличения.

#### 4.2. Seam stitching / LOD borders

- **Проблема:** При разном LOD соседних чанков (stride 1 vs 2 vs 4) на границе видны разрывы геометрии. Edge sync синхронизирует высоты, но не мешы.
- **Целевой результат:** Минимум — vertex snapping на границах: чанк с более высоким LOD (stride 2/4) использует высоты соседа с stride 1 на общих вершинах. Идеал — skirt geometry (вертикальные полигоны по периметру, скрывающие разрыв).
- **Критерий «готово»:** На границе LOD 0 / LOD 1 нет видимых щелей при движении игрока. Проверить визуально.
- **Риски:** Skirt geometry добавляет вершины. Приемлемо для LOD 0/1 границы. Для LOD 2+ — не критично (далеко).

---

### Фаза 5 — Тесты и регрессия

#### 5.1. Минимальный набор unit-тестов

- **Проблема:** 0 тестов. Для многопоточной системы с Marching Cubes — любой рефакторинг russian roulette.
- **Целевой результат:** Unit-тесты (GDScript `doctest` или C++ test harness, вызываемый из editor):
  1. `VividBiomeData::calculate_height` — детерминизм: одинаковый seed → одинаковые высоты в 100 вызовах.
  2. `VividBiomeData::get_density_from_heightmap` — знак плотности: positive ниже поверхности, negative выше.
  3. `VividMarchingCubesMesher::generate_mesh` — ненулевой меш для ненулевой density grid; 0 вершин для полностью воздушной grid.
  4. `VividTerrainChunk::sync_chunk_edges` — после sync левый край чанка = правый край левого соседа.
  5. `VividTerrainManager::world_to_chunk_coords` — корректность округления для отрицательных координат.
- **Критерий «готово»:** Тесты запускаются из editor (или CI), 0 failures. Время выполнения < 5 секунд.
- **Риски:** C++ test harness в GDExtension — нетривиальная настройка. Альтернатива: GDScript-тесты, вызывающие C++ методы через ClassDB.

#### 5.2. Integration-тест: chunk lifecycle

- **Проблема:** Спавн/деспавн/пул/регенерация — сложный flow, легко сломать.
- **Целевой результат:** GDScript-тест: переместить игрока по спирали на 1000 чанков, проверить: 0 крашей, `active_chunks.size()` стабилен (±2), `unused_chunks.size()` не растёт бесконечно, потребление памяти стабильно.
- **Критерий «готово»:** 30-минутный прогон без крашей, без роста памяти, без деградации FPS ниже 55.
- **Риски:** Требует автоматизированного ввода (InputEvent generation или прямой вызов `_process`). Длительный прогон — может потребовать headless mode.

---

## 4. Порядок работ на ближайшие 2 недели

Порядок — строго последовательный для P0, параллельный для P1+ где возможно.

1. **Фаза 0:** git tag, baseline-документ, архивация старого review.
2. **Фаза 1.4:** `height_data_cache` race — передать heightmap копией в `VoxelizationTaskData`. Самый локальный фикс, наименьший риск.
3. **Фаза 1.1:** `active_chunks` race — убрать обращения worker'а к `active_chunks`, worker работает только через `ObjectID` + command queue.
4. **Фаза 1.2:** `sparse_voxel_chunk` race — создавать только в main thread, worker заполняет POD-данные.
5. **Фаза 1.3:** Command queue — формализовать `TerrainCommandQueue`, убрать `call_deferred` из worker-thread функций.
6. **Фаза 1.5:** Мьютекс-иерархия — объединить `heightmap_cache_mutex` + `edge_cache_mutex` в `cache_mutex`, задокументировать порядок.
7. **Фаза 2.1:** `UtilityFunctions::print` → `VIVID_LOG` макрос. Быстрый win, немедленный эффект на FPS.
8. **Фаза 2.4:** Убрать двойной дисковый кэш — удалить `VividTerrainChunk::load_from_cache` / `save_to_cache`.
9. **Фаза 2.3:** Удалить мёртвый код (п. 2.3) — после проверки `.tscn` на использование `VividTerrain`.
10. **Фаза 2.2:** LRU для `VividBiomeData::heightmap_cache` + лимит `unused_chunks`.
11. **Фаза 5.1:** Написать unit-тесты (п. 5.1) — **до** Фазы 3, чтобы рефакторинг был под защитой.
12. **Фаза 3.2:** Сокращение мьютексов до 3 — после P0, до разбиения God Object.
13. **Фаза 3.1:** Разбиение `VividTerrainManager` — поэтапно, начиная с `VividCollisionManager` (наиболее изолированный).
14. **Фаза 4.1:** Trimesh-коллизия для `FULL_VOXEL` — после стабилизации, перед геймплей-надстройкой.
15. **Фаза 4.2:** Seam stitching — после trimesh, можно отложить до вертикального среза.
16. **Фаза 5.2:** Integration-тест chunk lifecycle — после всех P0 + P2, как финальная проверка.

---

## 5. Что НЕ делаем на этом этапе

- **Враги, AI, боёвка.** Любой обращение к terrain из AI — усилит race conditions. Сначала стабильный API, потом враги.
- **Сетевые Слепки (Light Echo).** Сеть поверх текущей многопоточности без чёткой модели владения данными — гарантированный кошмар. Отдельный этап после стабилизации.
- **Новые биомы, стихии, руны.** Контент на нестабильном фундаменте = удвоение техдолга. Сначала фундамент.
- **GPU compute shaders для density grid.** Оптимизация, не стабильность. После P0 + P3, если CPU-путь стабилен.
- **Sparse Voxel Octree (SVO).** Замена `unordered_map` на SVO — архитектурное изменение, не делаем до закрытия P0.
- **Рефакторинг `calculate_height` / генератора биомов.** Работает — не трогаем. Оптимизация — после стабилизации.
- **Удаление `VividTerrain` (legacy) из `.tscn` сцен.** Сначала проверить, что ничего не ссылается, потом удалить. Не делаем вслепую.
- **Новые throttling константы.** Текущие `MAX_*_PER_FRAME=1` — агрессивны, но стабильны. Не трогаем до Фазы 3 (после разбиения God Object).

---

## 6. Критерий выхода из «режима стабилизации»

Фундамент считается достаточно безопасным для вертикального среза, когда выполнены ВСЕ пункты:

- [ ] **0 крашей** (signal 11, Jolt overflow, use-after-free) за 30-минутный прогон: стриминг чанков, вокселизация, LOD-переключения, смена seed.
- [ ] **0 обращений worker threads к `active_chunks`** (grep-проверка).
- [ ] **0 вызовов `call_deferred` из worker-thread функций** (grep-проверка).
- [ ] **0 вызовов `get_or_create_sparse_voxel_chunk` из worker threads** (grep-проверка).
- [ ] **0 вызовов `UtilityFunctions::print` вне `VIVID_LOG` макроса** в `cpp/src/` (grep-проверка).
- [ ] **≤ 3 мьютексов** в заголовках terrain-системы (`grep -c "std::mutex" cpp/src/nodes/terrain/*.h`).
- [ ] **Документированная иерархия блокировок** в `docs/LOCK_HIERARCHY.md`.
- [ ] **LRU + лимит** для `VividBiomeData::heightmap_cache` и `VividTerrainManager::unused_chunks`.
- [ ] **Мёртвый код удалён** или помечен `[[deprecated]]` (п. 2.3).
- [ ] **Двойной дисковый кэш устранён** — `VividWorldSaveSystem` единственный путь к диску.
- [ ] **Trimesh-коллизия для `FULL_VOXEL`** — игрок не проваливается в пещеры.
- [ ] **Unit-тесты** (п. 5.1) — 0 failures, < 5 секунд.
- [ ] **Integration-тест** (п. 5.2) — 30 минут без крашей, без роста памяти, FPS ≥ 55.
- [ ] **`VividTerrainManager.cpp` ≤ 500 строк** (после разбиения на подкомпоненты).
- [ ] **`TODO_CODE_REVIEW.md` с самооценкой «10/10» удалён** из корня (перемещён в `docs/archive/`).

Когда все пункты отмечены — можно начинать надстройку геймплея (игрок-боёвка, враги, VFX) с уверенностью, что фундамент не рухнет.