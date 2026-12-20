# Tech Status — состояние кода

Сверено с живым `cpp/src` 2026-12-19. Обновлять при каждом крупном изменении; если док противоречит коду — прав код, чинить док.
История до 2026-09: `../archive/VISION_tech_sections_2026-09.md` (старые §5–§12 VISION), `TERRAIN_REPAIR_PLAN.md` §3–§11 (day logs).

---

## 1. Стек и сборка

- Godot **4.6** (проект `game/project.godot`, `config/features = 4.6`; редактор `C:\games\pypipy\Godot_v4.6.1-stable_mono_win64`). GDExtension `compatibility_minimum = 4.3`.
- C++17, godot-cpp (сабмодуль `cpp/godot-cpp`, ветка 4.3). ~13.5k строк в `cpp/src`.
- Сборка: `cd cpp && scons platform=windows target=template_debug -j8` → `game/bin/libvividflux.dll`.
- ⚠ debug, release и editor пишут **один и тот же** `libvividflux.dll` (`game/vividflux.gdextension`) — сборка release молча затирает debug.
- Тестов: **0**.

## 2. Карта кода (кто чем владеет)

`cpp/src/nodes/terrain/` — ландшафт:

| Файл | Владеет |
|---|---|
| `vivid_terrain_manager` | фасад: свойства инспектора, `active_chunks`, кэши высот, вход терраформинга (`_apply_brush`, `deform_sphere/box`), `get_player_position` (мемо на кадр) |
| `vivid_voxel_jobs` | **конвейер мешинга**: очереди voxelize / lod-upgrade, их мьютексы и дедуп, **claim-gate** (CAS 0→1 на `worker_task_count`), воркер-задачи, обработка результатов, барьер `workers_in_flight`, отложенное освобождение sparse-чанков |
| `vivid_terrain_chunk` | чанк: heightmap-меш, `worker_task_count` (claim), владение sparse-слоем |
| `vivid_sparse_voxel_chunk` | воксельный слой чанка: `generate_voxel_mesh_data` (воркер), `finalize_voxel_mesh` (main), правки (`edits`), брик-коллизия `_setup_voxel_collision` |
| `vivid_voxel_sampler` | heightmap → 3D density grid (гало, Y-размещение грида) |
| `vivid_voxel_edits` | правки игрока как разреженные signed distance поверх аналитической плотности; CSG-кисти, габариты в решётке, общее дно (`require_floor_y`) |
| `vivid_brick_grid` | разбиение грида чанка на брики 8³ (ключи, габариты) |
| `vivid_surface_nets_mesher` / `vivid_marching_cubes_mesher` | два мешера, переключатель `voxel_mesh_algorithm` (по умолчанию MC) |
| `vivid_chunk_streamer` / `vivid_terrain_generator` | стриминг, генерация heightmap — **ложное расщепление** (функции над `manager->*`), не углублять |
| `vivid_collision_manager` | heightmap-коллизия (своё состояние — образец владения) |
| `vivid_terrain_persistence` / `vivid_world_save_system` | отложенные save-джобы / диск |
| `vivid_world_lifecycle` | смена сида/размера, полная пересборка мира |
| `vivid_terrain` | **DEPRECATED** одномешевый ландшафт, только для старых сцен |

Остальное: `nodes/player` (`VividPlayer`: движение, рывок+i-frames, ближний бой, луч, стена, Overload, вынос/abort, debug HUD+телепорт+debug-деформация), `nodes/enemy` (`VividEnemy`: аггро, телеграф, атака), `nodes/poi` (`VividPickup`, `VividExtractionPoint`), `nodes/magic` (`VividMagicWall`), `data/` (`VividBiomeData`, `VividRune`, `VividElementData`), `core/` (регистрация, `vivid_log.h`).

Правила потоков и claim-gate — `../../../CLAUDE.md` §2 и `adr/ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`.

## 3. Состояние подсистем

| Подсистема | Статус |
|---|---|
| Terrain: генерация / стриминг / LOD / persistence высот | работает; самая зрелая часть |
| Terrain: мешинг | async-воркеры, MC + Surface Nets (QEF-резкость), швы чанков SN закрыты; швы между LOD — открыто |
| Terrain: терраформинг | **работает частично**: CSG-кисти, общее дно на стыках, брик-коллизия (пересборка только изменённых бриков). Меш при этом пересчитывается **целиком** (брики для меша — не сделаны). Есть баги — §5 |
| Боёвка | примитивы: удар startup/active/recovery, рывок, HP + abort_run, враг с телеграфом, луч, стена, Overload |
| Индекс Отклонения, набеги, детали заклинаний, ввод-комбинации | не начато (дизайн — `../design/SPELLCRAFT_AND_PROGRESSION.md`) |
| VFX | луч на GPU-частицах (GDScript + шейдер), пула нет |
| Слепки / сеть | нет (сеть — non-goal) |

## 4. Канон представления ландшафта и принципы производительности

**Цель:** 144 FPS на RTX 4050 6 ГБ (6.9 мс/кадр), без FG/DLSS. Экономим там, где глаз не видит.

Канон (из VISION §5, сохраняется):
1. Дешёвая основа — heightmap (2D). 2. Density volume — heightmap + cave noise. 3. Полная детализация — на видимой оболочке и в зоне боя. 4. Вглубь/невидимое — грубее вплоть до пропуска меша и коллизии.
- Near/combat ring: step=1, полная оболочка + коллизия. Mid ring: огрубление всего чанка. Far ring: heightmap-прокси.
- Главный визуальный враг — швы LOD, а не низкополи (skirts / Transvoxel + density-halo).

**План производительности (2026-12-19, по приоритету; код ещё не начат):**
0. **Замер:** время кадра по частям в debug HUD (финализация мешей, коллизия, draw calls, тени); бюджеты **в мс**, а не в штуках (`MAX_*_PER_FRAME`).
1. **Не рисовать невидимое:** воксели только там, где heightmap не справится (правки / пещеры у поверхности), остальное — сетка высот; `ArrayOccluder3D` из heightmap (горы закрывают долины); тени выключены у дальних чанков; `visibility_range` с fade для LOD-переходов. Сейчас в коде нет ни `visibility_range`, ни occluder'ов, ни настройки теней.
2. **Прятать вычисления за магией:** мгновенный срез на GPU (SDF кисти в шейдере, светящийся край, настоящий меш догоняет через 50–150 мс); отваливающийся кусок горы как RigidBody с пулом; мерцание при появлении меша.
3. **Правки по стоимости удара:** брики для меша (ADR_TERRAFORM §2.2), раскладка треугольников по брикам на воркере, `finalize_voxel_mesh` без лишнего `call_deferred`, бюджет на `process_voxelization_results`.
4. **Массовка/набеги:** полная физика только у ближних, дальние — по аналитической высоте + пространственный хэш, рендер через `MultiMesh` + vertex animation textures.

## 5. Открытый техдолг (проверено по коду 2026-12-20)

| # | Пункт | Где | Суть |
|---|---|---|---|
| 1–4 | ~~потеря ударов, коллизия не по тому мешу, правки не сохраняются, воркер читает поле узла~~ | — | **закрыто 2026-12-19**, см. `TERRAIN_REPAIR_PLAN.md` §12 п.1–3 |
| 14 | ~~signal 11 на выходе / при освобождении чанков~~ | — | **закрыто 2026-12-20** (F1): UAF в `~VividSparseVoxelChunk` (DTOR-UAF) + генерация высот за краем прегена на воркере с сырым `this` (HM-WORKER). Регрессия `edit_persist_smoke.gd -- quitfar`: было ~1/6 прогонов, стало 0/24 |
| 5 | `VividBiomeData::heightmap_cache` без лимита | `vivid_biome_data.cpp` | заполняется из воркеров, ключ без `grid_size`. Фикс — свести 4 владельцев кэша высот в один, не второй LRU |
| 6 | 14 `std::mutex` в заголовках terrain | — | многие охраняют состояние только главного потока; сжимать по одному, отдельным ADR |
| 7 | Ложное расщепление streamer/generator | — | не углублять; отдать им данные или свернуть обратно |
| 8 | Швы между LOD | мешеры | Transvoxel / skirts |
| 9 | Один DLL для debug/release | `game/vividflux.gdextension` | разнести имена |
| 10 | Unit-тесты — покрытие | `src/tests/vivid_self_test.cpp` | есть (F1): 32 проверки `VividVoxelEdits` + Surface Nets + MC, внутри движка (debug-only `VividSelfTest`, `game/tests/unit_tests.gd`, ~1 с). Нет: сэмплер плотности, швы между чанками (два соседа → совпадение граничных вершин), LOD |
| 12 | ~~Пересборка коллизии FULL_VOXEL~~ | `VividCollisionManager::process_voxel_colliders` | **закрыто 2026-12-20 (F2)**. Цена была не в узлах: Jolt строит дерево треугольников формы при попадании тела в мир, ~1.2 мкс/треуг. (`shape_set_data` 0.2 мс, вставка 3–9 мс; одна большая форма дороже кирпичей). Теперь: тела/формы через `PhysicsServer3D` (COL-SERVER), сборка по кирпичам с «прогревом» формы на временном теле в бюджете 1.5 мс/кадр и дешёвой подменой (~0.05 мс) в конце (COL-QUEUE). Маршрут: `collider` ≤1.8 мс/кадр (было 3–7). Visible Collision Shapes эти коллайдеры больше не рисует |
| 13 | Синхронный I/O на главном потоке | `save/load_voxel_edits`, `spawn_chunk`→`load_chunk` | правки: stat+read при создании sparse-слоя, запись при выгрузке изменённого чанка (~2 мс). Высоты: чтение файла чанка вне кэша (~0.2 мс). Лишнее чтение в `update_streaming` и пересохранение высот при выгрузке убраны (F1). Остаток — в очередь, когда станет заметен в `[PERF]` |
| 15 | ~~Коллайдеры не в бюджете кадра~~ | — | **закрыто 2026-12-20 (F2)**, см. п.12. Исключение по бюджету — только чанк под игроком без коллизии вообще (строится целиком сразу) |
| 16 | LOD-смена высотного меша — мёртвая | `generation_queue` → `generate_chunk_optimized` | метод выходит сразу при `MESH_BUILT`, т.е. смена LOD у готового чанка ничего не перестраивает; очередь держит сырые `VividTerrainChunk*`. Решить: удалить или сделать настоящий rebuild |
| 11 | `water_level` не используется | `VividBiomeData` | мёртвая ручка инспектора |
| 17 | Godot-слой: поиск игрока обходом дерева | `VividEnemy::_ensure_player`, `VividPlayer` (менеджер), `magic_beam_vfx.gd` | `find_children("*", "VividPlayer")` по всей сцене — каждый кадр, пока игрок не найден (×число врагов). Заменить группой (`add_to_group("player")` + `get_first_node_in_group`) или ссылкой, выданной спавнером. Плюс жёсткий путь `../../VividTerrainManager` в игроке |
| 18 | Debug-HUD перестраивается каждый физический кадр | `VividPlayer::_update_debug_hud` | конкатенация строк + `get_terrain_info` (шум) + `Label::set_text` (перешейпинг текста) на каждом тике. Троттлинг ~10 Гц |
| 19 | Ввод — сырые keycode, InputMap пуст | `VividPlayer::_input` (17 `KEY_*`) | в `project.godot` только `ui_*`. Ребайнд, геймпад и BDO-комбо требуют действий InputMap; нужно до системы комбо |
| 20 | Конфиг мира встроен в сцену | `node_3d.tscn` → `sub_resource VividBiomeData` + 5 `FastNoiseLite` | 3 файла `.tres` биомов (`data/MainBiome`, `new_vivid_biome_data`, `resources/biomes/test_biome`) лежат рядом, главной сценой не используются. Вынести рабочий биом в один `.tres`, лишние — в архив |
| 21 | Легаси-сцены и классы | `vivid_flux_node.tscn` ×2, `VividTerrain`, `VividFluxNode`, `VividSpawner` | старый монолитный террейн/демо-сцены; корневая копия ссылалась на несуществующий `res://fire_element.tres` (починено 2026-12-20, нашёл `tests/resource_check.gd`). Решить: удалить или пометить как демо |
| 22 | Пулинга эффектов нет | `VividPlayer::cast_wall` → `memnew(VividMagicWall)` + `queue_free` по таймеру в `_process` | при частых кастах — аллокации нод/мешей. Пул + Timer/Tween вместо `_process` — вместе с F4 (VFX-пул) |
| 24 | Игрок на слое земли | `node_3d.tscn`: `VividPlayer collision_layer=3, mask=3` | код ставит слой 1 / маску 2, инспектор переопределяет на 1+2. Свои лучи игрок исключает, но враги (маска 2) и любые запросы «только земля» видят игрока как землю (нашёл смоук-тест коллизии). Решить, задумано ли |
| 25 | Пики GPU-времени рвут vsync — **не подтверждено** | рендер | замеры F1/F2 (2026-12-20) шли при параллельно запущенной игре Wardogs (~3.7 ГБ, делит GPU/CPU): `render gpu` макс. 6–7 мс и p99 кадра 9–14 мс — вероятно, конкуренция, а не наш рендер. Перемерить маршрут `walk` на чистой машине; только если повторится — разбирать тени/загрузку мешей в F4. Цифры террейна (CPU главного потока) по сравнениям «до/после» в одних условиях остаются в силе |
| 23 | Секция `[dotnet]` при отсутствии C# | `project.godot` | mono-сборка Godot без единого `.cs`; не ошибка, но тянет .NET. Можно перейти на обычную сборку |

## 6. Технические non-goals

GPU compute для density/мешинга, SVO, DLSS3/FSR3 motion vectors, прямой `RenderingServer`/RID вместо нодовых чанков, переписывание иерархии мьютексов одним проходом, новые подсистемы поверх terrain-ядра без удаления старого. Не трогать до реального профайла.

## 7. Definition of Ready для роста среза

- [ ] 0 крашей за 30-минутный прогон; быстрый телепорт ×10 за 5 с через границу LOD — без signal 11.
- [x] Серия ударов по одному чанку: каждый удар виден и проходим (headless smoke; в игре глазами — не проверено).
- [x] Срез переживает уход и возврат (headless smoke teleport).
- [x] Логи не в консоль (файл `game/logs/vividflux.log`).
- [ ] Главный поток на ландшафт ≤ 1 мс/кадр в бою. Инструмент есть: `[PERF]` в логе (F1). Маршрут walk (2026-12-20, рендер, vsync 144): terrain ср. 0.05–0.1 мс, пик ~5 мс на пересечении границы чанка (коллайдеры, п.15); кадр p99 ~11.5 мс. После F2: коллайдер ≤1.8 мс/кадр, пик террейна 2–5 мс — теперь это `stream` (спавн 9 чанков за кадр); p99 тех прогонов искажён параллельно запущенной игрой (п.25).
- [x] Unit-тесты мешера/правок проходят за < 5 с (32 проверки, ~1 с).
