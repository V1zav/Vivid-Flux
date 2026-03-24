# Vivid Flux — Save System Architecture

## Дата: 2026-03-23
## Статус: Production (v2)

---

## 1. Принцип разделения данных (Separation of Concerns)

Данные разделены на **три независимых слоя**, каждый со своим жизненным циклом:

```
saves/worlds/world_{seed}/
├── metadata.json                ← STATIC: seed, версия, biome_hash, chunk_list
├── biome_params.json            ← STATIC: параметры генерации (noise, ratio, etc.)
├── chunks/                      ← STATIC: сгенерированные высоты (.bin raw float32)
│   ├── chunk_0_0.bin
│   └── ...
├── player/                      ← PER-PLAYER: навыки, инвентарь, позиция (FUTURE)
│   ├── player_{uuid}.json
│   └── ...
└── world_state/                 ← DYNAMIC: постройки, флаги, квесты (FUTURE)
    ├── world_flags.json
    └── ...
```

**Ключевой принцип**: `biome_hash` валидирует ТОЛЬКО static-слой (seed + параметры генерации).
Добавление player-данных или world_state **НЕ** влияет на biome_hash и **НЕ** вызывает инвалидацию мира.

---

## 2. Структура JSON файлов

### metadata.json (v2)
```json
{
  "_schema_version": 2,
  "seed": 3717,
  "chunk_size": 32,
  "pregenerate_radius": 12,
  "biome_hash": "a1b2c3d4e5f6...",
  "generated_at": "2026-03-23 20:15:00",
  "total_chunks": 625,
  "chunk_list": ["0_0", "0_1", "1_0", "..."]
}
```

**biome_hash валидирует ТОЛЬКО**:
- seed
- height_multiplier
- plains/hills/mountains_ratio
- water_level
- overhang_intensity
- detail_weight
- erosion_weight
- base_noise параметры

**НЕ валидирует**: player_data, world_state, inventory, skills.

### biome_params.json
```json
{
  "seed": 3717,
  "height_multiplier": 20.0,
  "plains_ratio": 60.0,
  "hills_ratio": 30.0,
  "mountains_ratio": 10.0,
  "water_level": 0.0,
  "overhang_intensity": 0.0,
  "detail_weight": 0.3,
  "erosion_weight": 0.2,
  "biome_hash": "a1b2c3d4e5f6...",
  "base_noise": {
    "noise_type": 0,
    "frequency": 0.005,
    "octaves": 5,
    "lacunarity": 2.0,
    "persistence": 0.5,
    "seed": 3717
  }
}
```

### player_data.json (FUTURE)
```json
{
  "_schema_version": 3,
  "_min_compatible_version": 1,
  "player_uuid": "abc-123-def",
  "position": { "x": 10.5, "y": 5.2, "z": -3.1 },
  "spectrum": 2,
  "level": 5,
  "experience": 1250.0,
  "skills": { "mining": 5, "building": 3 },
  "inventory": [ { "id": "rune_fire", "count": 3 } ],
  "equipment": { "head": "helmet_iron", "chest": null },
  "last_saved": 1711215300
}
```

---

## 3. Архитектура версионирования

Каждый JSON-файл содержит **три версии**:

| Поле | Назначение |
|------|-----------|
| `_schema_version` | Версия структуры данных (при добавлении/удалении полей) |
| `_data_version` | Версия формата записи (при изменении формата) |
| `_min_compatible_version` | Минимальная версия для загрузки (для breaking changes) |

**Правила миграции**:
```
if (saved_version < min_compatible) → нужна миграция или ошибка
if (saved_version < current) → заполняем дефолтами для новых полей
if (saved_version == current) → загружаем как есть
```

---

## 4. Migrator Pattern (FUTURE)

```cpp
// Регистрация миграций при старте модуля
void register_save_migrations() {
    auto* migrator = VividSaveMigrator::get_singleton();
    
    // v1 → v2: добавлено поле spectrum
    migrator->register_migration(1, 2, [](Dictionary &data) -> bool {
        if (!data.has("spectrum")) {
            data["spectrum"] = 0;
        }
        return true;
    });
    
    // v2 → v3: добавлен инвентарь
    migrator->register_migration(2, 3, [](Dictionary &data) -> bool {
        if (!data.has("inventory")) {
            data["inventory"] = Array();
        }
        return true;
    });
}
```

---

## 5. Flow диаграмма: Загрузка мира

```
Start Game
    │
    ▼
load_world_metadata(seed)
    │
    ├── metadata.json не найден → Generate New World
    │
    ├── metadata.json найден
    │       │
    │       ▼
    │   validate_biome_compatibility(seed, biome_data)
    │       │
    │       ├── biome_hash совпадает → Load All Chunks → World Ready
    │       │
    │       └── biome_hash НЕ совпадает → Invalidate → Generate New World
    │
    ▼
load_player_data(uuid) [FUTURE]
    │
    ├── player_data.json найден
    │       │
    │       ▼
    │   Миграция если schema_version < current
    │       │
    │       ▼
    │   Заполнение дефолтами для новых полей
    │
    └── player_data.json не найден → Create New Player
```

---

## 6. Flow диаграмма: Изменение параметров биома

```
User changes biome_data (noise, ratio, etc.)
    │
    ▼
VividBiomeData::emit_changed()
    │
    ▼
VividTerrainManager::_on_biome_data_changed()
    │
    ▼
_do_deferred_update()
    │
    ├── save_system->invalidate_world(seed)  ← удаляет ВСЕ chunks
    │
    ├── heightmap_cache.clear()
    │
    ├── world_pregenerated = false
    │
    └── call_deferred("pregenerate_world")    ← генерирует заново
```

---

## 7. Flow диаграмма: Смена seed

```
User changes seed via Inspector
    │
    ▼
VividTerrainManager::set_seed(new_seed)
    │
    ├── save_system->invalidate_world(old_seed)  ← удаляет старый мир
    │
    ├── biome_data->set_master_seed(new_seed)    ← устанавливает шумы
    │
    ├── heightmap_cache.clear()
    │
    └── call_deferred("pregenerate_world")       ← генерирует новый мир
```

---

## 8. Формат данных: Рекомендации (2026–2028)

| Данные | Формат | Причина |
|--------|--------|---------|
| Heightmaps | .bin (raw float32) | Оптимальный размер, быстрая загрузка |
| metadata | JSON | Отладка, Git-friendly |
| biome_params | JSON | Отладка, легко мигрировать |
| player_data | JSON | Отладка, легко расширять |
| world_state | JSON | Отладка, легко расширять |

**Оптимизации когда понадобится**:
- JSON → CBOR (бинарный JSON, compact, fast)
- JSON → MessagePack (ещё compactнее)
- Heightmaps остаются .bin (уже оптимально)

---

## 9. Ключевые классы

| Класс | Ответственность |
|-------|----------------|
| `VividWorldSaveSystem` | Основная система сохранений (metadata, chunks, biome, player) |
| `VividTerrainManager` | Управление предгенерацией, кэшем, инвалидацией |
| `VividBiomeData` | Параметры биома, master seed для шумов |
| `VividPlayerSaveData` | (FUTURE) Данные игрока с миграцией |
| `VividSaveMigrator` | (FUTURE) Миграция между версиями схемы |

---

## 10. Правила инвалидации

| Событие | Инвалидация мира | Инвалидация player |
|---------|-----------------|-------------------|
| Смена seed | ✅ Да | ❌ Нет |
| Изменение biome_params | ✅ Да | ❌ Нет |
| Изменение noise | ✅ Да | ❌ Нет |
| Добавление поля в player_data | ❌ Нет | ❌ Нет (дефолт) |
| Изменение формата player_data | ❌ Нет | ⚠️ Миграция |

---

## 11. Директории и пути

### Editor mode
```
res://saves/worlds/world_{seed}/
```

### Runtime mode
```
{executable_dir}/saves/worlds/world_{seed}/
```

**Код**:
```cpp
String VividWorldSaveSystem::_resolve_base_save_dir() const {
    if (Engine::get_singleton()->is_editor_hint()) {
        return ProjectSettings::get_singleton()->globalize_path("res://") + "saves/";
    }
    return OS::get_singleton()->get_executable_path().get_base_dir() + "/saves/";
}
```

---

## 12. Checklist при добавлении нового типа данных

- [ ] Новый JSON-файл в отдельной директории (player/, world_state/)
- [ ] Добавить `_schema_version` в новый JSON
- [ ] НЕ изменять `compute_biome_hash()` (не влиять на валидацию мира)
- [ ] Добавить дефолтные значения для новых полей
- [ ] Обновить metadata.json если нужно (но не biome_hash!)
- [ ] Протестировать загрузку старых сохранений с новыми полями
- [ ] Добавить миграцию в VividSaveMigrator если breaking change

---

*Документ обновлён: 2026-03-23*
*Автор: Vivid Flux Architecture*