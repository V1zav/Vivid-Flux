# Vivid Flux — Current Vision & State of the Project

Дата: 2026-08-05  
Обновлено: 2026-08-09 (documentation freeze, audit round 4)  
Обновлено: 2026-09-06 (design-canon merge: Индекс Отклонения §3.4, баланс стилей §3.5, боевые контракты §3.6, бесшовные переходы §4.1, принципы оптимизации §5.7; влиты и удалены `update_manifest.md` + `godot_voxel_optimization_guidelines.md`)

---

## 0. Executive summary

**Vivid Flux** — 3D Action-RPG / Bullet Hell / Rogue-lite, где магия — это физика преломления света сквозь кристалл «Великая Линза». Игрок собирает уникальные боевые конфигурации из оружий и заклинаний-преломлений, отправляется в долгие забеги под давлением нарастающего «таймера», и через метапрогрессию очищает Призму Истока по спектру от Пепельного до Белого.

> **Продуктовая рамка (2026-08-13, важно для приоритетов terrain):** Vivid Flux — **не** voxel-копалка и **не** бесконечный survival. Это action / extraction-ish **забеги** в Арках: мрачная база, яркое преломление света как магия, оружие равноправно магии, вынос добычи в Хаб (руны, прогресс стихий/оружия), длина забега гибкая (короткий вынос ↔ дольше под растущим риском). Арка проходима за 1–2 попытки навыком/везением/сонастройкой, реиграбельна до сытости — не wall на 40 смертей. **Воксели — ради выразительного рельефа** (уступы, каньоны, позже пещеры/нависания) и точечных магических следов, **не ради Minecraft-loop**. Terrain обслуживает забеги, а не становится второй игрой.

**Где мы технически (обновлено 2026-08-13):** terrain — самая зрелая часть. Гибридный пайплайн (heightmap → density grid → Marching Cubes), стриминг/пул/LOD/persistence. За последние сессии закрыто: Y-рассинхрон воксель/heightmap (surface authority), z-fighting DEPTH_AWARE, тёмный near-mesh (материал+нормали), LOD-thrash (детерминированный target-LOD), **горные пустоты и вертикальные щели** (высокий Y-грид при scale=1). Добавлено: региональный fantasy-рельеф (террасы/плато/каньоны как связные регионы с ratio-долями), debug-HUD+телепорт. **Открыто:** шов освещения на границах чанков (нужен density-halo для градиентных нормалей), foundation воксель-правок (`apply_modification` off-by-one + координаты под `grid_h`), heightmap-прокси из воксель-поля (для динамики). Боёвка/оружие/руны/Призма/Слепки — **0% gameplay** (только data-классы/enum).

**Главный риск:** утонуть в бесконечном polish генератора вместо vertical slice. Terrain уже «достаточно хорош» для арены — следующий крупный рубеж после foundation правок должен быть геймплейный срез (движение + один боевой/магический пульс + вынос), не новый виток рельефа.

**Главный шанс:** пайплайн концептуально правильный (surface shell + material fill). Осталось: закрыть foundation под правки, вывести прокси из вокселей, затем переключиться на геймплей.

> **Устаревшие RC-статусы (RC-1..RC-4) ниже по документу — исторические;** актуальное состояние см. в таблице техдолга §7 (обновляется по датам). RC-3 (UAF) закрыт; RC-2 (flat-zero) в значительной мере снят высоким Y-гридом; RC-1 (DEPTH_AWARE step) и RC-4 (collision flag) — см. §7.

> **Аудит round 5 (2026-08-20) — co-dev verdict (по живому `cpp/src`, не по устаревшему дампу):** pre-alpha база **живая**; gameplay-слой (`player`/`enemy`/`poi`) относительно чистый и самодостаточный; данные (`biome_data`) — правильный богатый Resource. Главные проблемы **terrain core — не «мало классов», а:**
> 1. **Гонка (RC-5):** `_voxelize_chunk_task` ∥ `_lod_upgrade_task` на **одном** `VividSparseVoxelChunk`. `worker_task_count` = lifetime, **не** exclusive access → интермиттентный signal 11 (тот же класс, что латал P0-LIFE). Fix: claim-gate (CAS 0→1).
> 2. **Мёртвый sync voxel pipeline** (`upgrade_to_voxel` → `generate_voxel_mesh*` → `generate_sparse_voxels*`, 0 callers) + часть dead API chunk/save. Второй мешер в тех же файлах мешает рассуждать о потоках.
> 3. **Ложное расщепление `streamer`/`generator`** — мешки функций над `manager->*` (8-арг вызовы, «caller holds the lock»), без владения. `collision_mgr`/`persistence` — образец владения.
> 4. **Перезалочено vs недозалочено:** ~10 мьютексов вокруг main-thread-состояния, при этом на chunk-worker нет claim.
>
> **Порядок:** DEAD-PIPE (0 behaviour change) → RACE-EXCL (claim-gate) → позже: player_pos раз/кадр, `load_voxel_deltas` если save уже пишет, схлопывание height-cache owners. **Не:** доизвлекать streamer/generator, rewrite lock hierarchy пачкой, трогать biome math/MC, data-drive статов игрока до второй оси билда. Детали: `docs/ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`, `docs/TERRAIN_REPAIR_PLAN.md`.

---

## 1. Идентичность игры

### Pitch
Мрачный Souls-like базовый мир внутри бесконечного кристалла «Великая Линза», сквозь который пульсирует Белый Поток (White Flux). Масштаб окружения грандиозен: огромные подавляющие процедурные массивы на горизонте сочетаются с глубоко проработанными тактическими низинами. Магия = физика преломления света, не mana из ниоткуда. Яркие refractive / prismatic VFX поверх grim-базы.

### Тон / визуал
«Vivid Flux style: dark souls-like grim base world combined with extremely vivid, refractive, prismatic, painful-beauty magical effects». База — тёмная, монументальная, подавляющая. Магия — ослепительная, преломляющая, болезненно-красивая. Контраст — суть эстетики.

### Что должно ощущаться в бою и исследовании
- **Исследование:** грандиозность масштаба (горизонты гор), тактическая глубина низин (пещеры, уступы, нависания). Мир живой и реагирует на присутствие игрока.
- **Бой:** «это мой уникальный билд» — не +10% damage, а характер поведения: траектории, триггеры, преломления, статусы, паттерны bullet-hell, оружейные «личности». Давление таймера заставляет балансировать между жадностью и выживанием.

### Чем игра НЕ является
- Не чистый Mage-only roguelite. Оружие = равноправный столп билда.
- Не копия референсов 1:1 (Echoes of Mystralia, Hell Clock — по духу, не механике).
- Не перегруженный node-graph ценой интуитивности. Сборка проста на входе, глубока на мастерстве.
- Не voxel-sandbox. Воксели ради выразительного фэнтезийного мира, не ради копания.

---

## 2. Лор-канон

> **Полный лор-документ:** `docs/LORE_CANON.md` (на основе `lore.txt`, `1.txt`, `py.txt`).

### Линза / White Flux / Призма / спектр / пути / Слепки

**Великая Линза** — бесконечный кристалл, сквозь который пульсирует **Белый Поток** (White Flux). Чистый Поток смертелен для живого; жизнь возможна только в «тенях» Линзы.

**Арки (The Facets)** — гигантские слои-грани, каждая со своим индексом преломления, формирующим биомы (базальтовые пустоши Огня, застывшие ледники, парящие архипелаги Вектора).

**Эфир** — не ресурс для сбора, а среда, определяющая правила существования в Арке (Время, Пространство, Жизненная энергия).

**Призма Истока** — внутренний артефакт Проводника, эволюционирующий по спектру: Пепельный → Лазурный → Янтарный → Киноварь → Ультрамарин → Белый. Чем выше чистота, тем больше Потока можно пропустить без «треска» (перегрузки).

**4 Стихийных Пути** (Инферно, Прилив, Шквал, Монолит) + **3 Высших Пути Эфира** (Континуум, Вектор, Эссенция). Высшие Пути — «взлом» реальности, изменение правил Эфира.

**Асуры** — существа с идеальным спектром, принимают формы мистических зверей (Драконы, Кирины).

**Слепки / Light Echo** — при завершении экспедиции (победа или смерть) создаётся Слепок билда. Отправляется в миры других игроков как «Искажённый Проводник», охраняет рунные жилы и входы в Арки. Эволюция Эхо: больше побед = выше ранг в Архиве = бонусы основному персонажу.

**Парадокс Проводника:** каждое использование Эфира навсегда тратит частицу Потока. Линза тускнеет. Главная угроза — тепловая смерть света. Игрок — спаситель (очищает Арки от Искажённых) и паразит (ускоряет угасание).

**Core loop (задумка):** Сонастройка → Экспедиция (долгие забеги с давлением «таймера») → Поиск Рун → Очистка Призмы (метапрогрессия) → Формирование Слепка.

### Что уже намечено в data/code, что пока только дизайн

| Лор-система | Статус в коде | Доказательство |
|---|---|---|
| Призма Истока / спектр | **partial** | `VividSpectrum` enum: `SPECTRUM_INFERNO`...`SPECTRUM_ESSENCE` (7 путей). `RuneFrequencyColor` enum: `RUNE_COLOR_ASH`...`RUNE_COLOR_WHITE` (5 частот). Нет логики эволюции. |
| 4 Стихийных Пути | **partial** | `SPECTRUM_INFERNO`, `SPECTRUM_TIDE`, `SPECTRUM_SQUALL`, `SPECTRUM_MONOLITH` в `VividSpectrum` enum. `get_spectrum_at()` в `VividBiomeData`. Нет gameplay-логики. |
| 3 Высших Пути Эфира | **partial** | `SPECTRUM_CONTINUUM`, `SPECTRUM_VECTOR`, `SPECTRUM_ESSENCE` в enum. Нет gameplay-логики. |
| Руны | **partial** | `VividRune` — Resource с `RuneType` (Passive/Elemental), `RuneFrequencyColor` (Ash...White), `power_multiplier`. Нет системы применения. |
| Слепки / Light Echo | **missing** | Нет класса, нет сетевого кода |
| White Flux / преломление | **missing** | Нет системы преломления света как gameplay-механики |
| Великая Линза / Арки / Эфир | **missing** | Только в лоре, нет в коде |
| Таймер забега | **missing** | Нет системы нарастающего давления |
| Метапрогрессия | **stub** | `VividInventoryComponent` хранит массив `Ref<VividRune>`. Нет логики прокачки. |
| Сонастройка (The Alignment) | **partial** | `RefractionMode` enum: `REFRACTION_ORIGIN`/`CHAOS`/`HARMONY`/`ANOMALY`. Свойство `refraction_mode` в `VividBiomeData`. Нет pre-expedition UI. |
| Биомы (Distribution) | **confirmed** | `plains_ratio=60`, `hills_ratio=30`, `mountains_ratio=10` в `VividBiomeData`. Smoothstep переходы. |
| Асуры / Искажённые | **missing** | Нет классов врагов/боссов |

---

## 3. Combat Fantasy & Meta-Progression (критично)

### 3.1. Референсы

Кратко (по духу, не копия):
- **Echoes of Mystralia:** модульная магия — базовые spell archetypes + Memories/Runes, triggers/materializations запускают вложенные эффекты. Свобода сборки, интуитивность.
- **Hell Clock (по духу):** глубокая метапрогрессия, открывающая новые слои возможностей с каждым возвращением в хаб. Таймер забега, заставляющий балансировать между выживанием и жадностью.

### 3.2. Как Vivid Flux похож
- Свобода создания боевых конфигураций: интуитивно на входе, глубоко на мастерстве.
- Синергии между оружием и заклинаниями-преломлениями.
- Давление таймера: забег не бесконечен, нахождение в Арке становится опаснее со временем.
- Рост между забегами: метапрогрессия решающая, каждый забег — вклад в макро-билд.

### 3.3. Как Vivid Flux отличается
- **Не mage-only.** Оружие = равноправный столп билда, не вторичный к магии.
- **Deep craft в хабе, limited craft в забеге.** Спокойная сборка между забегами, ограниченные слоты/модули/импровизация под давлением времени внутри забега.

### 3.4. Две шкалы + отказ от плоских HP (Индекс Отклонения) — canon 2026-09-06

Плоских полосок HP нет ни у игрока, ни у врагов (диегетический UI, см. `LORE_CANON` §13). Урон и давление сведены в **две раздельные шкалы** — не путать:

| Шкала | Что | Растёт от | Падает от | Роль | Статус |
|---|---|---|---|---|---|
| **Overload** | жар магии в бою | каст преломления | самовентиляция /сек | greed-риск внутри боя: пробил cap → **OVERHEAT lockout** | **реализовано** (метр в `VividPlayer`) |
| **Индекс Отклонения** | замена HP + давление забега + мета | пропущенный урон, падение, **время в Арке**, глубина | точный агрессивный бой + парирование | пробил порог (напр. `5.000000%`) → **Сверхновая**: линия аннигилирует, вылет в Хаб, лут забега кристаллизуется в Слепок | **to build** (сейчас в коде сырой HP + `abort_run`) |

Отклонение — это заимствование механики мировых линий из *Steins;Gate*, переложенное на канон (`LORE_CANON` §5, §15 guardrails: термин **«Отклонение»**, не «дивергенция»). Оно закрывает три ранее флагнутых пробела разом: HP→смерть, **run-pressure нарастающий со временем/глубиной**, «оставаться дольше = дороже». Экстракшн снижает глобальное Отклонение в Хабе; гибель — повышает (детали цикла удача/неудача — `LORE_CANON` §5).

**Визуализация:** наручный Рефракционный Хронометр (лампы Nixie) на предплечье. Рост Отклонения → лампы лихорадочно перещёлкиваются, по краям экрана — шейдер хроматического расщепления (двоение, деградация обзора). См. `LORE_CANON` §13.

### 3.5. Баланс стилей: любой билд жизнеспособен — canon 2026-09-06

Лечение = не только агрессивное комбо (иначе оборонительные/дальние билды мертвы by design). Пути стабилизации Отклонения, интегрированные в единую систему (Отклонение ↔ здоровье ↔ комбо/навыки/удары):

- **Парирование** — точный блок в окне снижает Отклонение (награда за навык, доступна всем стилям).
- **Заклинатели (дальний магический):** щиты/барьеры преломления как активная защита (уже есть примитив — `cast_wall`, layer 2 space-control; расширить в персональный щит).
- **Стрелки / дальнее оружие:** мобильность как выживание (кайт, рывки, позиционирование) — компенсирует отсутствие лечения-в-упор.
- **Доп. пути лечения** — точечные, чтобы каждый стиль имел хотя бы один надёжный способ держать Отклонение в норме (не только «бей в упор»).

Правило интеграции: любой новый способ лечения/защиты **обязан** влиять на Отклонение через тот же метр (не вводить параллельную шкалу), и иметь читаемый риск/стоимость (Overload, кулдаун, окно). Гармония systemс важнее числа механик.

### 3.6. Контракты боевых/движковых подсистем — canon 2026-09-06

Из нарративного манифеста (влито). Стандартные, здравые; часть уже в коде. Это код-контракты боевого слоя (терейн-контракты — в `BASELINE_BEHAVIOR` §6):

1. **Буфер ввода (Input Buffer):** опрос атак/преломлений — кольцевой буфер 10–15 кадров. Команда, нажатая в фазе Recovery текущей анимации, сохраняется и активируется в первый доступный кадр следующего окна. Отзывчивость боевых искусств. **to build.**
2. **Физические слои (Collision Layers):** жёсткая изоляция. Игрок=1, Террейн=2, Хитбоксы=3, Враги=4, Временные барьеры=5. При Dash C++ на время i-frames отключает коллизию **Слой1↔Слой4** (нет урона), сохраняя опору на Слой2. **Частично реализовано** (layers 1/2/4 есть, dash i-frames есть; 3/5 + toggle доформить).
3. **Камера-манипулятор:** `SpringArm3D` + динамическая коллизия со слоем террейна (мягкое прижатие к Vela, без скачков). Camera Shake, амплитуда ∝ текущему Индексу Отклонения и силе критов. **to build.**
4. **Пул VFX (Particle Pool):** вспышки преломления, следы ударов, искры ламп — из предсозданных эмиттеров. **Запрещено** `instance()`/`queue_free()` нод частиц в горячем пути боя; переиспользовать из пула, перемещая по координатам. **to build** (сейчас beam VFX = one-shot GPUParticles, см. §7).

---

## 4. Core Loop

| Phase | Описание | Code status | Что нужно для vertical slice |
|---|---|---|---|
| **Сонастройка** | Выбор оружия + рун + носителей перед забегом | **partial** | `RefractionMode` enum есть, UI нет |
| **Экспедиция** | Долгий забег в процедурном мире под давлением таймера | **partial** (terrain only) | Terrain stabilization, enemy AI, timer, VFX, evacuation |
| **Поиск Рун** | Нахождение рун в мире | **partial** | `VividRune` data-структура, нет спавна/лута/применения |
| **Очистка Призмы** | Метапрогрессия: эволюция Призмы по спектру | **partial** | Enum'ы есть, gameplay-логики нет |
| **Формирование Слепка** | Асинхронный PvP-след | **missing** | Net code, snapshot serialization |

### 4.1. Бесшовные переходы (нет экранов загрузки) — canon 2026-09-06

Экранов загрузки нет. Вместо них — стильные диегетические переходы:
- **Гибель:** мир вокруг физически разрушается (Сверхновая, аннигиляция линии) → игрок появляется в Хабе. Без чёрного экрана.
- **Старт рана:** физический шаг во Врата Арки → игрок плавно оказывается в мире.

**Технический контракт (параллельная предгенерация):** первый кадр мира не ждёт вокселей. Порядок — сначала быстрый **heightmap** (дешёвая 2D-основа) для мгновенного появления, затем **воксели обретаются в параллельных потоках от ближних чанков к дальним** (near→far), поверх уже видимого heightmap-прокси. Это ложится на существующий async-пайплайн (worker meshing, LOD-ринги) — см. §5.7. Переход маскирует догрузку вокселей, экран загрузки не нужен.

---

## 5. Terrain Representation Canon

### 5.1. Зачем воксели (монументальный масштаб мира)

Воксели нужны **НЕ** ради voxel-sandbox, а ради фэнтезийного выразительного мира: пещеры, плато, уступы, нависания, читаемые силуэты. Эпический, подавляющий масштаб гор и проработанные низины. 2D heightmap не покрывает пещеры и нависания — нужен 3D density volume.

### 5.2. Пайплайн (канонический)

1. **Дешёвая основа:** heightmap / field / biome map (2D).
2. **Density / occupancy volume:** 3D density grid из heightmap + cave noise.
3. **Max detail на SURFACE SHELL:** видимая поверхность + зона боя/движения игрока — полная детализация.
4. **Вглубь / в невидимой solid-породе:** merge / coarsen, вплоть до одного solid-блока на чанк (например 32³), либо skip mesh/collision/sim, если объём невидим и неинтерактивен.

**Принцип стоимости:** pay for visible shell + interactable volume, not for uniform full-resolution voxels everywhere.

### 5.3. Surface shell / deep merge policy

- **Surface shell:** зона вокруг видимой поверхности (±surface_depth) получает step=1 (полная детализация).
- **Deep merge:** невидимая solid-порода под поверхностью — sparse coarse grid + trilinear interpolation. В идеале — merge до одного solid-блока на чанк, skip mesh/collision/sim для полностью невидимого объёма.

### 5.4. Что реально в коде (confirmed / partial / not found)

| Канон-пункт | Статус | Доказательство |
|---|---|---|
| Дешёвая основа (heightmap) | **confirmed** | `VividBiomeData::calculate_height()` + `precompute_heightmap_for_chunk()` |
| Density / occupancy volume | **confirmed** | `VividMarchingCubesMesher::generate_density_grid()` — 3D grid из heightmap + cave noise |
| Max detail на surface shell | **partial** | `generate_density_grid()` имеет `surface_y` + `surface_depth` параметры. Surface zone: step=1. Но `surface_depth=8` (хардкод) — не настраиваемый. |
| Deep merge / coarsen | **partial** | Underground zone: sparse coarse grid + trilinear interpolation. Без merge до solid-блока. |
| Skip mesh/collision/sim для невидимого объёма | **partial** | Greedy meshing имеет face-culling. Без skip collision/sim для невидимого. |
| Pay for visible shell + interactable volume | **not found** | Depth-Aware LOD — ближайшая реализация, но не полностью каноническая. |

### 5.5. Known baseline issues

- **Видимые фризы/хитчи при генерации/стриминге:** маскируются агрессивным throttling (`MAX_*_PER_FRAME=1`).
- **Коллизии и видимый меш не совпадают идеально:** `HeightMapShape3D` (2D) + `ConcavePolygonShape3D` (trimesh). Двойная система.
- **Seam stitching отсутствует:** edge sync синхронизирует высоты, но при разном LOD на границе видны разрывы.

### 5.6. What is still broken (audit round 4)

> **ВАЖНО:** Текст ниже заменяет все ранее乐观ичные утверждения о "Seam Fix" и "Y-Space Unification" как о полных решениях.

| Problem | Root cause | Status | See also |
|---|---|---|---|
| Grey voids on lowlands | RC-2: flat-zero height clamp + MC degeneracy | **☑ CLOSED 2026-08-10 (P0-Y)** | TERRAIN_REPAIR_PLAN P0-Y |
| DEPTH_AWARE mesh essentially empty | RC-1: density step ≠ mesh step | **OPEN** | TERRAIN_REPAIR_PLAN P0-STRIDE |
| Crash during mass chunk unload | RC-3: worker mid-execution UAF | **CLOSED 2026-08-10** (P0-LIFE in-flight guard; P0-LIFE-2 removed force-free-on-timeout) | TERRAIN_REPAIR_PLAN P0-LIFE |
| Heightmap colliders persist when flag off | RC-4: split ownership | **OPEN** | TERRAIN_REPAIR_PLAN P0-COL |

> **Update 2026-08-11 (surface authority pass):** устранены две причины расхождения воксельного и heightmap-мешей по Y и z-fighting на DEPTH_AWARE.
> 1. **Cave-шум на поверхности.** `get_density_from_heightmap` / `get_density` теперь зануляют cave/overhang ровно на поверхности (`base <= 0` → чистое поле heightmap) и вводят carve плавно ниже поверхности. Раньше `surface_falloff = exp(-|base|*0.25)` достигал максимума (1.0) ровно на поверхности и применялся ещё на 2 юнита выше земли, смещая изо-0 на ±`cave_noise_strength`.
> 2. **Дискретная перезапись density-грида.** Базовые солид-воксели больше не переписывают гладкий density-грид (`generate_voxel_mesh_at_lod` / `generate_voxel_mesh_data` применяют только air-carves). Раньше жёсткий `+1` квантовал поверхность к `floor(Y)`, из-за чего heightmap был визуально выше.
> 3. **Двойной меш на DEPTH_AWARE.** `hide_heightmap_mesh` теперь управляется централизованно в `finalize_voxel_mesh` для любого режима с воксельной поверхностью (FULL_VOXEL и DEPTH_AWARE), а не только FULL_VOXEL. Раньше на DEPTH_AWARE одновременно рисовались heightmap-меш и воксельный меш → z-fighting.
>
> Правки ожидают верификации сборкой/прогоном. Не затрагивают RC-2 (дыры на плоской местности) и повторную low→high воксельизацию (LOD-thrash) — они следующие в очереди.

**Ранее заявленное "Seam Fix устранило стыки" — частично верно:** edge-synced heights устранили mismatch высот между соседними чанками. **Но** это не解決ило (1) дыры на плоской местности (RC-2) и (2) collapse DEPTH_AWARE меша (RC-1).

**Ранее заявленное "P0-round3 Y-Space Unification покрывает всю поверхность" — частично верно:** работает для high relief. **Дегенерирует** на flat terrain где min=max=0 (RC-2).

### 5.7. Принципы оптимизации вокселей — canon 2026-09-06 (влито из удалённого `godot_voxel_optimization_guidelines.md`)

**Цель производительности:** плавно, ориентир **144 FPS**. DLSS/Frame-Gen нет (Godot 4.3 не умеет FG; таргет RTX 4050 6 ГБ). Следствие: **всё делать максимально эффективно, но без просадки визуального качества** — экономим там, где глаз не видит, не там, где видит.

**Depth/occlusion coarsening (это и есть «дальние воксели покрупнее», не greedy meshing).** Greedy meshing мержит осепараллельные квады кубов — к Marching Cubes (гладкая изоповерхность) неприменим. Правильное направление — то же, что §5.2–5.3:
- **Near/combat ring (0–3 чанка):** step=1 всегда, полный shell + коллизия. Тут воксели видны вблизи — **не экономим** (иначе низкополи).
- **Mid ring:** коарсить **весь** чанк, включая поверхность — на дистанции экранный размер мал, низкая детализация незаметна.
- **Far ring:** heightmap-прокси без вокселей (§5.2).
- **Вглубь / полностью невидимый solid-объём (любой ring):** merge вплоть до одного solid-блока на чанк; **skip mesh целиком**, если чанк полностью окклюдирован (все грани solid-adjacent). Коллизию держать **только** в радиусе взаимодействия игрока. (Твоя идея «чанк под террейном, близко, но невидим» = этот пункт.)

**Реальный визуальный враг — не низкополи, а LOD-швы** между рингами (см. §5.5, chunk-boundary lighting seam в §7). Приоритетнее плотности: skirts (юбки по краям чанка) или Transvoxel на границе LOD + density-halo для градиентных нормалей.

**Параллельная предгенерация (для бесшовного старта, §4.1):** heightmap первым (мгновенное появление) → воксели в воркерах near→far поверх прокси. Уже ложится на async-пайплайн.

**НЕ делать (противоречит §11 Non-goals):** GPU compute для density/MC, SVO, DLSS3/FSR3 motion vectors, прямой `RenderingServer`/RID вместо нодовой модели чанков. Это переписывание, не оптимизация; не трогать до стабильного фундамента и реального профайла.

> Порядок: это поток **B (representation)** — **после** боевого среза и после пилота персонажа (§9). Сейчас гнать = риск утонуть в polish генератора (главный риск, §0).

---

## 6. Техсостояние подсистем

| Подсистема | Статус | Качество | Главные риски |
|---|---|---|---|
| **Terrain (генерация)** | partial | Среднее | `calculate_height()` clamp-to-0 → lowland holes (RC-2) |
| **Streaming (чанки)** | partial | Низкое | Data race `active_chunks` (fixed). Pool без лимита. |
| **Collisions** | partial | Низкое | Split ownership (RC-4). Двойная система heightmap + trimesh. |
| **Biomes** | partial | Среднее | `heightmap_cache` unbounded (утечка). |
| **Player** | stub | Низкое | WASD + прыжок + камера. 0% боёвки. |
| **Combat** | missing | — | 0% реализовано. |
| **Weapons** | missing | — | 0% реализовано. |
| **Runes / Prism** | partial | Низкое | Data-структуры есть. 0% gameplay-логики. |
| **Snapshots / Light Echo** | missing | — | 0% реализовано. |
| **VFX** | stub | Низкое | Один шейдер. Не prismatic, не refractive. |
| **Save** | partial | Среднее | Двойной дисковый кэш. |

---

## 7. Подтверждённый техдолг

| Audit item | Статус | Доказательство |
|---|---|---|
| Data race `active_chunks` | **FIXED ✅** | Worker uses ObjectID, not direct HashMap access |
| Race `sparse_voxel_chunk` pointer | **FIXED ✅** | Created only in main thread before dispatch |
| Race `height_data_cache` | **FIXED ✅** | Copied under mutex before dispatch |
| God Object `VividTerrainManager` | **OPEN** | 2203 lines, 10+ mutexes |
| Unbounded caches | **PARTIALLY OPEN (re-scoped 2026-09-06)** | `VividTerrainManager::heightmap_cache` **is** bounded — `MAX_CACHE_SIZE = 2000` + `heightmap_cache_lru` + `_evict_old_cache_entries()`. The leak is `VividBiomeData::heightmap_cache`: no cap, no LRU, cleared only on biome-param change, and filled **from worker threads** via `precompute_heightmap_for_chunk` (called by the MC mesher per voxelize/lod-upgrade). Latent extra: its key is `coords` only, ignoring `grid_size`, so an LOD change misses the size check and overwrites the entry. Correct fix is the "four height-data cache owners" collapse below, not a second LRU. |
| Dual disk cache | **OPEN** | Two save paths |
| Dead / legacy code | **☑ CLOSED 2026-09-06** | DEAD-PIPE (2026-08-20) took the sync pipeline; the 2026-09-06 sweep took the last two: edge-voxel-sync deleted (−108 lines, 0 refs remain), and `queue_lod_upgrade` — callerless but a duplicate of the passive scan's inline enqueue — kept and wired as that scan's single enqueue owner. `TERRAIN_REPAIR_PLAN` §11. |
| **RC-1: step mismatch** | **☑ CLOSED 2026-08-10 (P0-STRIDE)** | Row was stale until 2026-09-06. Sources: `TERRAIN_REPAIR_PLAN` §3/§4, `BASELINE_BEHAVIOR` §1.8. |
| **RC-2: flat-zero degeneracy** | **☑ CLOSED 2026-08-10 (P0-Y)** | Row was stale until 2026-09-06. Sources: `TERRAIN_REPAIR_PLAN` §3/§4, `BASELINE_BEHAVIOR` §1.8. |
| **RC-3: worker mid-exec UAF** | **CLOSED 2026-08-10** | Signal 11 during cleanup |
| **RC-4: collision flag split** | **☑ CLOSED 2026-08-10 (P0-COL)** | Row was stale until 2026-09-06. Sources: `TERRAIN_REPAIR_PLAN` §3/§4, `BASELINE_BEHAVIOR` §1.8. |
| `water_level` unused | **OPEN** | Dead inspector knob |
| Voxel/heightmap Y mismatch (surface authority) | **FIX VERIFIED IN-GAME 2026-08-11** | Cave term peaked at surface + base solid voxels overwrote density grid. Fixed in `get_density_from_heightmap`/`get_density` (cave fades to 0 at surface) + `generate_voxel_mesh_*` (air-carves only). User confirmed "почти все работает верно". |
| DEPTH_AWARE double-mesh z-fighting | **FIX VERIFIED IN-GAME 2026-08-11** | Heightmap mesh now hidden for any voxel-surface render mode (was FULL_VOXEL only); centralized in `finalize_voxel_mesh`. |
| Repeated low→high voxel re-mesh (LOD thrash) | **FIX APPLIED 2026-08-11 (pending run verify)** | Chunks now mesh DIRECTLY at the distance-target LOD; `queue_voxelize_chunk` is idempotent (skips converged chunks); LOD maintenance steps ±1 from current toward target (refine on approach, coarsen on recede). No more restart-from-coarsest. |
| LOD/render-mode distances hardcoded | **DONE 2026-08-11** | Exposed `full_voxel_distance` / `depth_aware_distance` / `voxel_lod_distance` to the Inspector. |
| Voxel collision teardown gap under player | **FIX APPLIED 2026-08-11 (pending verify)** | `_setup_voxel_collision` now adds the new StaticBody before freeing old ones (no zero-collision frame on re-mesh). |
| Race `current_voxel_lod`/`is_low_lod_mesh` | **FIXED 2026-08-11** | Made `std::atomic` (worker writes, main reads). |
| DEPTH_AWARE step mismatch (RC-1) | **☑ CLOSED 2026-08-10 (P0-STRIDE)** | Duplicate of the RC-1 row above; both were stale until 2026-09-06. |
| Voxel mesh had no material (dark/untextured) | **FIX APPLIED 2026-08-12 (pending run verify)** | `set_material_override` ran before `mesh_instance` existed (assigned pre-`add_child`). Now cached and applied in `NOTIFICATION_ENTER_TREE`. |
| Inverted / placeholder voxel normals (dark FULL_VOXEL) | **FIX APPLIED 2026-08-12 (pending verify)** | MC winding made cross-product normals point into the solid; low-LOD used flat (0,1,0). Now real per-vertex normals for every LOD, negated to outward. |
| Wasted base-voxel fill per voxelize | **REMOVED 2026-08-12** | `generate_sparse_voxels_from_heightmap` output was ignored by the mesh after surface-authority. Call removed from `_voxelize_chunk_task`. |
| **Mountain voxel voids** + vertical slope crack | **FIX APPLIED 2026-08-12 (pending run verify)** | v1 used adaptive `y_scale` (stretch): closed voids but the per-chunk stretch put Y sample planes at different positions → thin vertical crack on slopes. v2 (current): non-cubic **taller** grid — X/Z stay `full_res`, Y uses an adaptive cell count `grid_h` at **scale=1**. Every chunk samples the same integer world-Y planes → voids closed AND no vertical cross-chunk crack; surface Y is exact (no quantization). `generate_mesh`/`generate_density_grid` take `grid_size_y`; non-cubic `grid_index(x,y,z,gx,gy)`. |
| Shutdown crash (signal 11) | **LIKELY CLOSED 2026-08-20 (via RACE-EXCL)** | Same class as RC-5 (voxelize ∥ lod-upgrade overlap). After the claim gate landed, the 2026-08-20 user soak saw no signal 11 (gameplay or exit). Treat as closed; if it ever recurs, do a symbol build (`debug_symbols=yes`) for a real backtrace before reopening. |
| Dead voxel code paths | **☑ DONE 2026-08-20 (DEAD-PIPE): −694 lines, clean build** | `upgrade_to_voxel`, `generate_voxel_mesh`, `generate_voxel_mesh_at_lod`, `_upgrade_voxel_lod`, `generate_heightmap_only_mesh`, `generate_sparse_voxels_from_heightmap/_background` unreachable (0 callers; live path: worker → `generate_voxel_mesh_data`). Removed with their `_bind_methods` bindings (zero-behaviour). Remaining follow-up: edge-voxel-sync (`compute_edge_voxel_data`/`get`/`set_edge_voxel_data_from_neighbor`) is now provably dead (its only caller was the removed `generate_sparse_voxels_from_heightmap`) — deferred, out of that sweep's scope. |
| **RC-5: voxelize ∥ lod-upgrade exclusive-access race** | **☑ FIXED 2026-08-20 (RACE-EXCL) · user soak OK, no signal 11** | Two worker paths run on the **same** `VividSparseVoxelChunk`; `worker_task_count` = lifetime, not exclusive access; per-queue dedup doesn't prevent overlap → concurrent write/read of `height_data_cache` (`set_heightmap_data` vs `generate_voxel_mesh_data`) + torn `world_offset.y` → intermittent signal 11. Fix = claim-gate (CAS 0→1). ADR: `ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`. Reframes the still-"OPEN" shutdown-crash row below (same class, not teardown-only). |
| False split: `streamer`/`generator` | **OPEN (round 5, don't fix yet)** | Extracted by size, not ownership — read/write `manager->*` by reference (8-arg calls, "caller holds the lock"). `collision_mgr`/`persistence` = correct ownership model. Do **not** re-extract; either give them their data or fold back. Not a near-term task. |
| Over-locked vs under-locked terrain core | **OPEN (round 5, after RACE-EXCL)** | ~10 mutexes with documented lock-order around largely main-thread-only state (likely vestigial from an older threading model), yet no exclusive-access claim on chunk workers. Direction: shrink to the 2–3 command-queue mutexes — but per-mutex verification, separate ADR, **not** a single-pass rewrite. |
| Four height-data cache owners | **OPEN (round 5, later)** | `VividBiomeData::heightmap_cache` + `VividTerrainChunk::height_data_cache` + `VividSparseVoxelChunk::height_data_cache` + `VividTerrainManager::heightmap_cache`. Up to 4 copies/chunk; two HashMaps (biome + manager) hold essentially the same data — the "second cache" reuse-hazard. Collapse to one authority. |
| `save_voxel_deltas` without `load_voxel_deltas` | **OPEN — unfinished persist, NOT dead (round 5)** | Voxel edits are written to disk but never read back on load (`load_voxel_deltas` = 0 callers). Do not delete: wire the loader when digging lands, or mark deferred. |
| Dead save API | **☑ MOSTLY REMOVED 2026-08-20 (DEAD-PIPE)** | `save_mesh_bin`/`load_mesh_bin`/`has_mesh_bin`/`get_missing_chunks` deleted (0 callers). `migrate_old_heightmaps_to_voxel_deltas` **kept on purpose** — it is the sole caller of the protected `save_voxel_deltas` (unfinished persist); decide its fate together with wiring `load_voxel_deltas`, not as dead-code. |
| Fantasy relief shaping (terraces/plateaus/canyons) | **DONE 2026-08-12** | Added to `calculate_height` as pure functions of (x,z,seed); Inspector knobs `terrace_*`/`plateau_*`/`canyon_*`, all default OFF. Included in `compute_biome_hash` so tuning regenerates the world. Edge-sync/streaming unaffected. |
| Chunk-boundary lighting seam | **OPEN — needs density halo (2026-08-13)** | Per-chunk geometry normals differ across the shared edge. Proper fix = density-GRADIENT normals, but the gradient needs a 1-cell halo AROUND the chunk grid (central diff at the boundary reads a neighbour cell the grid doesn't hold). So it's a grid-halo change, not a 1-liner. Scoped as its own session. |
| Region-based relief (terraces/plateaus/canyons) | **DONE 2026-08-13 v2** | `_region_weights()` places features in large, connected, variable-size regions (domain-warped low-freq masks sampled at 3 decorrelated offsets); `*_ratio` = share of world (coverage via threshold). Canyons = ridge corridors (connected) gated by a canyon-land region; per-canyon varied width/depth, flat floor (low-freq macro), dig BELOW surface (final clamp -128). Shared helper used by `calculate_height` + `get_terrain_info` (no drift). In biome hash; edge-sync safe. v1 per-point partition replaced (looked speckled). |
| Debug HUD + teleport (on FPSLabel) | **DONE 2026-08-13** | `VividPlayer` extends the existing Label: world pos, chunk coords, biome + feature region + ground height (via new `VividBiomeData::get_terrain_info`). Hotkeys: [1/2/3] teleport to nearest Plains/Hills/Mountains chunk (deterministic ring search), [0] origin, [T] unstuck, [H] toggle. No new framework. |
| Dead dup `compute_render_mode_for_chunk` (generator) | **REMOVED 2026-08-13** | Was an unused copy with stale hard-coded 1.5/8.0 thresholds. |
| Player gameplay layer — first slice | **STARTED 2026-08-13** | `VividPlayer`: sprint (hold Shift, `sprint_multiplier`); run-loot layer (`pickup_run_item`/`extract_run`/`abort_run` + signals `run_item_picked`/`run_extracted`/`run_failed`, run loot lost on fail, meta untouched); interact ray (`on_player_interact(player)` convention → loot/POI nodes call `pickup_run_item`). Debug keys E/X/Z; no Hub scene (extract is a stub via signals). Terrain untouched. |
| Extraction loop entities + dash | **DONE 2026-08-13** | C++ `VividPickup` (StaticBody3D; `item_id`; on interact → `player.pickup_run_item` + free) and `VividExtractionPoint` (on interact → `player.extract_run`), new `src/nodes/poi/` (registered in SConstruct). Bare nodes auto-add a box collision so a test scene works. Player `dash` (Q, i-frames via `is_invulnerable()`, cooldown). Closes "подобрал → вынес" + "уклонился" end-to-end. |
| Combat minimum (primitives) | **DONE 2026-08-13** | Player melee: LMB → startup/active/recovery windows + child `Area3D` hitbox (mask=enemy layer 4), one hit per target per swing. Player HP + `take_damage` (negated while dashing) → ≤0 = `_die()` → `abort_run()` (run loot lost) + HP reset + safe reposition. `VividEnemy` (CharacterBody3D, `src/nodes/enemy/`): HP/`take_damage`/death→`queue_free`; gravity rests it on terrain; one telegraphed attack (idle→telegraph→active→cooldown) that whiffs vs `is_invulnerable()`. Layers: enemy=4, terrain=2, player=1. Closes "ударил / уклонился / умер→потерял лут". |
| Enemy aggro-approach + visible body | **DONE 2026-08-13** | `VividEnemy` now walks toward the player's XZ when within `aggro_range` and outside `attack_range` (no navmesh — physics blocks it, so **magic walls (layer 2) stop it**); commits (stops) during telegraph/active. `enable_attack=false` = stationary target dummy. Visible: auto crimson `CapsuleMesh` (`StandardMaterial3D`) so it reads in-world without collision debug. Props `aggro_range`/`move_speed`. Makes dash/wall meaningful in motion. |
| Magic minimum — refraction beam | **DONE 2026-08-13** | Third build axis. RMB → `cast_magic()`: hitscan light beam from the camera that PIERCES enemies (calls their `take_damage`) and stops at terrain. Resource is a single **OVERLOAD** meter (not mana): fills per cast, vents/sec; hitting the cap = **OVERHEAT lockout** (the greedy-cast risk). Params (`magic_range/damage`, `overload_*`, `cast_cooldown`) are the tunables that will distinguish future FORMS. Signals `magic_beam(from,to)` (for a GDScript visual — no C++ VFX) + `overheated`. No terrain edits yet (lands with the voxel-mod foundation). |
| Magic form 2 — conjured wall | **DONE 2026-08-13** | F → `cast_wall()`: spawns a `VividMagicWall` (`src/nodes/magic/`) ahead of the player, dropped onto the ground, yawed to block your facing. Visible **box mesh + box collision** (borrows the terrain material for now), self-frees after `wall_lifetime`. On terrain layer 2 → blocks player, enemies and beams (space control). Same OVERLOAD resource, higher cost (`wall_overload_cost`). Params `wall_size/distance/lifetime`. |
| Beam VFX — element-driven GPU particles | **DONE 2026-08-13 (needs in-editor check)** | C++: added `cast_element` (0..4) + `magic_beam(from,to,element)` signal (key **C** cycles element; HUD shows it). Presentation is GDScript+shader (per tech course, GPU): `game/vfx/magic_beam_vfx.gd` (drop a Node3D with it in the scene) auto-finds the player, on cast fires a one-shot `GPUParticles3D` streaming from player→hit, shaped per element (spread/gravity in a `ParticleProcessMaterial`) and tinted via `game/vfx/magic_beam_particle.gdshader` (additive billboard, one shader, `element_color` uniform). Cheap: no per-frame CPU. Runtime VFX not verified from here — tune `visual_speed`/colours in-editor. |
| O(N) `get_player_position()` per pass | **☑ CLOSED 2026-09-06** | `get_chunk_distance_to_player` resolved `player_node_path` by scene-tree walk on every call, and its consumers (`_compute_render_mode_for_chunk` / `_compute_target_voxel_lod`) run once or twice **per chunk** in the passive LOD scan, in `queue_voxelize_chunk` and in the streamer prefetch loop — several hundred `NodePath` resolutions per pass at rd=6. Now memoized per process frame inside `get_player_position()` (frame stamp + cached value); fallback chain and `last_valid_player_position` semantics unchanged; all callers verified main-thread. `TERRAIN_REPAIR_PLAN` §11. |
| Stale §7 rows (RC-1/RC-2/RC-4) | **☑ FIXED 2026-09-06** | This table claimed OPEN for three RCs that `TERRAIN_REPAIR_PLAN` §3/§4 and `BASELINE_BEHAVIOR` §1.8 both recorded as closed 2026-08-10. Rows synced to the two code-facing docs. Remaining doc drift, not fixed here: `BASELINE_BEHAVIOR` still describes functions DEAD-PIPE deleted (e.g. the `effective_step` note naming `generate_voxel_mesh_at_lod`) — own doc-sync session. |
| 0 tests | **OPEN** | Every refactor = roulette |

### Gameplay direction lock (2026-08-13)
Vivid Flux = **extraction-ish забеги**: build-crafting × dynamic combat × greed-vs-extract, on an expressive Arca. Two build axes: **weapon** (attack patterns / skill) ⟂ **magic = refraction** (forms/params, not a mana bar). **Runes** = a run-luck layer (one element + one readable mod). **Enemies** = one AI contract (idle → detect → **telegraph** → attack → recovery/punish-window); spectrum attribute is a *skin* (damage type + VFX colour + weakness/resist), not a per-enemy game.

**Combat scope guardrail (avoid overreach):** the first slice ships **one** of each — one dodge (dash i-frames, done), one attack with startup/active/recovery windows, one enemy with one telegraph, one magic form. Parry, cancel-into-cast, multi-element combos come only after the base read→punish loop feels good. Magic resource stays a single meter (e.g. heat/overload) until proven.

**Missing tension knobs (flagged, not built):** player **health/death → `abort_run()`**; **run pressure** that escalates with time/depth; **loot value tied to danger** (canyon/mountain-edge = better runes). Without these, "stay longer" has no cost. Build these with the combat slice.

**Enemy spawn scheme (lean target):** spawn points as data, tagged by region affinity + threat weight + role (**guardian** near loot POIs = risk gate on reward; **patrol** roams a region; **ambush** at canyon chokepoints). Per-run **threat budget** scaled by seed+region+run-pressure: plains = low (arena), hills = medium, canyon/mountain-edge = high. Budget grows the longer you stay (the greed cost); extraction resets it.


> **Doc cleanup TODO:** fold the historical RC-1..RC-4 narrative + "surface shell / deep merge" voxel-sandbox phrasing in §5 into the current framing (material-fill scene serving extraction runs, not a digging sim). Not urgent.

---

## 8. Canon vs Implementation gap

### Где замысел и код совпадают
- **Гибридный terrain-pipeline** — канон (heightmap → density → mesh) реализован.
- **Persistence** — канон (сохранение мира по seed) реализован.
- **Edge sync** — канон (бесшовные границы) частично реализован (высоты синхронизированы, меши — нет).
- **Biome Distribution** — канон реализован: `plains_ratio=60`, `hills_ratio=30`, `mountains_ratio=10`.
- **Лор-структуры** — канон реализован как enum'ы: `VividSpectrum`, `RuneFrequencyColor`, `RefractionMode`.

### Где замысел и код расходятся
- **Deep merge / shell-detail:** канон = «pay for visible shell + interactable volume». Код = depth-aware LOD с trilinear, без merge до solid-блока, без skip collision/sim.
- **Lowland terrain stability:** канон = «tactical lowlands» first-class. Код = systematic holes on flat terrain (RC-2).
- **Combat identity:** канон = модульная сборка оружия + заклинаний. Код = 0% gameplay-логики.
- **Thread-safety:** канон = «worker не трогает Godot Object API». Код = mid-execution UAF remains (RC-3).
- **Collision correctness:** канон = «collision matches visible/gameplay ground». Код = flag split allows phantom colliders (RC-4).
- **VFX:** канон = «extremely vivid, refractive, prismatic». Код = один шейдер с пульсацией.

---

## 9. Три потока работ (не смешивать)

### A. Stabilization / thread-safety
Закрыть RC-1–RC-4, разрезать God Object, добавить тесты. **P0 — блокер всего остального.**

### B. Representation & optimization (shell / deep merge)
Доработать terrain-pipeline до канона: surface shell с привязкой к зоне игрока, deep merge, skip collision/sim, seam stitching. **После P0, до combat.**

### C. Combat identity & Meta (weapons + flux assembly + timer progression)
Оружейная система, spell/flux assembly, таймер, метапрогрессия, руны, Призма. **После A и B.**

**Важно:** P0 safety не подменять combat redesign и не подменять SVO rewrite. Три потока не смешивать.

---

## 10. Near-term plan (2 недели)

Только порядок. Сначала safety. **Round-4 P0 (P0-Y/STRIDE/LIFE/COL) закрыты 2026-08-10 — исторические.** Текущий backlog (round 5):

1. **DEAD-PIPE:** удалить мёртвый sync voxel pipeline + биндинги, zero-behaviour коммит (сначала — это сжимает поверхность под гонку).
2. **RACE-EXCL:** claim-gate (CAS 0→1 на `worker_task_count`, оба dispatch-сайта) — один meshing-воркер на чанк. Убирает RC-5 / shutdown signal 11.
3. **Позже (по одному, не пачкой):** `player_pos` раз/кадр через passive scan; `load_voxel_deltas` если save уже пишет дельты (недоделанный persist); схлопнуть 4 owners height-cache в один.
4. **НЕ сейчас:** доизвлекать streamer/generator (ложное расщепление); rewrite lock hierarchy пачкой; biome math/MC; data-drive статов игрока до второй оси билда; tests остаются желательны, но не блокируют DEAD-PIPE.

Подробнее — `docs/TERRAIN_REPAIR_PLAN.md`, `docs/ADR_WORKER_CLAIM_GATE_AND_DEAD_PIPELINE.md`.

---

## 11. Non-goals сейчас

- **Полноценная боёвка / AI как main focus до safety.**
- **Сеть Light Echo.**
- **1:1 копия референсов.**
- **Сложный node-graph ценой интуитивности.**
- **Контент-пачка биомов до стабильного фундамента.**
- **GPU compute shaders для density grid.**
- **Sparse Voxel Octree (SVO).**
- **Рефакторинг `calculate_height` / генератора биомов** (без принятия решения по water_level).
- **Новые throttling константы.**
- **Full Part C rewrite** (SVO, GPU density, spatial index service).
- **Создание нового terrain API** до закрытия P0.

---

## 12. Definition of Ready

Когда можно наращивать vertical slice:

- [ ] **0 крашей** (signal 11, Jolt overflow, UAF) за 30-минутный прогон.
- [ ] **0 обращений worker threads к Node API** (grep + TSAN).
- [ ] **0 вызовов `call_deferred` из worker-thread функций** (grep).
- [ ] **0 вызовов `UtilityFunctions::print` вне `VIVID_LOG` макроса** (grep).
- [ ] **DEPTH_AWARE mesh verts > 2000** при step=4 (RC-1 closed).
- [ ] **Beach chunk mesh verts > 1000** при height≈0 (RC-2 closed).
- [ ] **`generate_heightmap_collisions = false`** → 0 heightmap shapes after 10s (RC-4 closed).
- [ ] **Rapid teleport 10× in 5s:** 0 signal-11 (RC-3 closed).
- [ ] **≤ 3 мьютексов** в заголовках terrain-системы.
- [ ] **LRU + лимит** для `heightmap_cache` и `unused_chunks`.
- [ ] **Unit-тесты** — 0 failures, < 5 секунд.
- [ ] **Integration-тест** — 30 минут без крашей, FPS ≥ 55.

Когда все пункты отмечены — можно начинать надстройку боёвки, оружия, VFX с уверенностью, что фундамент не рухнет.

---

## 13. Open questions

1. **Как именно работает «таймер»?** Реальное время? Количество убитых? Глубина погружения?
2. **Что заставляет игрока уйти из Арки?** Шкала сложности? Босс? Истощение ресурсов?
3. **Как руны взаимодействуют с оружием?** Слоты? Модификаторы? Триггеры?
4. **Как Призма Истока эволюционирует по спектру?** Триггер перехода?
5. **Что такое «Сонастройка»?** UI в хабе? Выбор оружия + рун?
6. **Как Слепки работают технически?** Replay? Ghost player? Env modification?
7. **Какой масштаб чанка и render_distance?** Текущие: chunk_size=64, render_distance=5.
8. **Как воксельные модификации интегрируются в боёвку?** Разрушаемое окружение?
9. **Какой art-style для «grim base»?** PBR? Stylized? → **РЕШЕНО:** Stylized / NPR (тун-шейдер), не PBR; альбедо плоское, стиль рисует шейдер. Полный ответ + конвейер «лора → 3D → Godot» — `docs/ART_DIRECTION_AND_CHARACTER_PIPELINE.md`.
10. **Как балансировать «простота на входе» и «глубина на мастерстве»?**
11. **Is `max(0)` height clamp intentional?** Should `water_level` drive clamp/density/shading? **(NEW — blocks P0-Y decision)**
12. **Target DEPTH_AWARE surface step?** Always step=1 vs progressive LOD? **(NEW — blocks P0-STRIDE decision)**

---

*Source of truth. Все остальные доки в `docs/organization/` — архив или производные.*