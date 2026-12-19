# Grep Audit Commands — Vivid Flux

**Дата:** 2026-08-05  
**Цель:** Завершить code audit с помощью grep-поиска для подтверждения оставшихся проблем

---

## 1. VIVID_LOG в Worker Threads

**Проблема:** Макрос `VIVID_LOG` может вызвать `UtilityFunctions::print` в worker thread, если `VIVID_VERBOSE` определён.

**Команда:**
```bash
cd cpp/src/nodes/terrain/
grep -n "VIVID_LOG" vivid_terrain_manager.cpp | grep -E "(_voxelize_chunk_task|_lod_upgrade_task)" -A10 -B10
```

**Ожидаемый результат:** 0 вызовов `VIVID_LOG` внутри worker-функций (`_voxelize_chunk_task`, `_lod_upgrade_task`).

**Если найдены:** Заменить на отложенное логирование через command queue или полностью убрать.

---

## 2. Unbounded Caches в VividBiomeData

**Проблема:** `heightmap_cache` без LRU/лимита → линейная утечка памяти.

**Команды:**
```bash
# Поиск heightmap_cache и проверка на LRU
grep -n "heightmap_cache" cpp/src/data/resources/vivid_biome_data.cpp

# Поиск eviction логики
grep -n "evict\|LRU\|max_cache_size\|cache_limit" cpp/src/data/resources/vivid_biome_data.cpp
```

**Ожидаемый результат:** Если `evict`/`LRU` **НЕ найдены** → cache unbounded → требуется Roadmap Фаза 2.2.

---

## 3. Unbounded Caches в VividTerrainManager

**Проблема:** `unused_chunks` без лимита → линейная утечка памяти.

**Команды:**
```bash
# Поиск unused_chunks
grep -n "unused_chunks" cpp/src/nodes/terrain/vivid_terrain_manager.cpp

# Проверка на лимит
grep -n "MAX_UNUSED_CHUNKS\|unused_chunks\.size()" cpp/src/nodes/terrain/vivid_terrain_manager.cpp
```

**Ожидаемый результат:** Если лимит **НЕ найден** → требуется добавить `MAX_UNUSED_CHUNKS = 64`.

---

## 4. Двойной Дисковый Кэш

**Проблема:** Два разных пути сохранения чанков → конфликты при смене seed.

**Команды:**
```bash
# Поиск старого пути
grep -n "user://terrain_cache" cpp/src/nodes/terrain/vivid_terrain_chunk.cpp

# Поиск методов load_from_cache / save_to_cache
grep -n "load_from_cache\|save_to_cache" cpp/src/nodes/terrain/vivid_terrain_chunk.cpp
```

**Ожидаемый результат:** 
- Если `user://terrain_cache` **найден** → двойной кэш подтверждён → требуется Roadmap Фаза 2.4.
- Если `load_from_cache` **помечены deprecated** или **удалены** → проблема решена.

---

## 5. Мёртвый Код — VividTerrain (Legacy)

**Проблема:** `VividTerrain` — legacy класс, возможно не используется.

**Команды:**
```bash
# Поиск использования в сценах
grep -r "VividTerrain" game/ --include="*.tscn"

# Поиск использования в GDScript
grep -r "VividTerrain" game/ --include="*.gd"

# Проверка регистрации в модуле
grep -n "VividTerrain" cpp/src/core/register_types.cpp
```

**Ожидаемый результат:**
- Если **НЕ найдено** в `.tscn` и `.gd` → можно безопасно удалить класс.
- Если **найдено** → нужна миграция сцен на `VividTerrainManager`.

---

## 6. Мёртвый Код — Дубликаты Методов

**Проблема:** Методы-дубликаты, возможно неиспользуемые.

**Команды:**
```bash
# Поиск create_chunk_mesh_optimized (возможный дубликат)
grep -n "create_chunk_mesh_optimized" cpp/src/nodes/terrain/vivid_terrain_chunk.cpp

# Поиск вызовов этого метода
grep -rn "create_chunk_mesh_optimized" cpp/src/nodes/terrain/ --include="*.cpp"

# Поиск get_lod_stride в Manager (дубликат?)
grep -n "VividTerrainManager::get_lod_stride" cpp/src/nodes/terrain/vivid_terrain_manager.cpp

# Поиск вызовов Manager::get_lod_stride
grep -rn "manager->get_lod_stride\|terrain_manager->get_lod_stride" cpp/src/nodes/terrain/ --include="*.cpp"
```

**Ожидаемый результат:** Если метод **объявлён, но не вызывается** → можно удалить или пометить `[[deprecated]]`.

---

## 7. Количество Мьютексов

**Проблема:** 10+ мьютексов без иерархии → потенциальные deadlocks.

**Команды:**
```bash
# Подсчёт мьютексов в заголовке
grep -c "std::mutex" cpp/src/nodes/terrain/vivid_terrain_manager.h

# Список всех мьютексов
grep -n "std::mutex" cpp/src/nodes/terrain/vivid_terrain_manager.h
```

**Ожидаемый результат:** Если > 3 мьютексов → требуется Roadmap Фаза 3.2 (сокращение до 2-3).

---

## 8. Nested Locking (Deadlock Риск)

**Проблема:** Nested `lock_guard` без документированного порядка → deadlock.

**Команды:**
```bash
# Поиск вложенных блокировок
grep -n "lock_guard" cpp/src/nodes/terrain/vivid_terrain_manager.cpp | head -50

# Поиск комментариев о lock hierarchy
grep -n "LOCK HIERARCHY\|lock order\|mutex order" cpp/src/nodes/terrain/vivid_terrain_manager.cpp
```

**Ожидаемый результат:** Если nested locks **найдены БЕЗ комментария** → требуется документировать в `docs/LOCK_HIERARCHY.md`.

---

## 9. UtilityFunctions::print в Hot Path (Прямые Вызовы)

**Проблема:** Прямые вызовы `UtilityFunctions::print` (не через `VIVID_LOG`) блокируют main thread.

**Команды:**
```bash
# Поиск прямых вызовов (не в комментариях)
grep -n "UtilityFunctions::print" cpp/src/nodes/terrain/*.cpp | grep -v "//"

# Альтернатива: поиск с контекстом
grep -n "UtilityFunctions::print" cpp/src/nodes/terrain/*.cpp
```

**Ожидаемый результат:** Если прямые вызовы **найдены** → заменить на `VIVID_LOG`.

---

## 10. Проверка VIVID_VERBOSE по Умолчанию

**Проблема:** Если `VIVID_VERBOSE` включён в release, `VIVID_LOG` может вызваться в worker threads.

**Команды:**
```bash
# Поиск определения VIVID_VERBOSE
grep -rn "define VIVID_VERBOSE" cpp/

# Проверка SConstruct (настройки сборки)
grep -n "VIVID_VERBOSE" cpp/SConstruct

# Проверка в vivid_log.h
cat cpp/src/core/vivid_log.h
```

**Ожидаемый результат:** `VIVID_VERBOSE` **НЕ должен быть определён** в release-сборке (`target=template_release`).

---

## 11. Call Deferred из Worker Threads (Остаточные)

**Проблема:** Возможные забытые `call_deferred` в worker threads.

**Команды:**
```bash
# Поиск call_deferred внутри worker-функций
grep -n "call_deferred" cpp/src/nodes/terrain/vivid_terrain_manager.cpp | grep -E "(_voxelize_chunk_task|_lod_upgrade_task)" -A5 -B5
```

**Ожидаемый результат:** 0 вызовов `call_deferred` внутри worker-функций.

---

## 12. Проверка Тестов

**Проблема:** 0 test-файлов.

**Команды:**
```bash
# Поиск test-файлов
find . -name "*test*.cpp" -o -name "*test*.gd" -o -name "*test*.h"

# Поиск тестовых директорий
find . -type d -name "test*"
```

**Ожидаемый результат:** Если **ничего не найдено** → требуется Roadmap Фаза 5.1 (написать тесты).

---

## 13. Полный Grep-Audit Скрипт (Bash)

Скопируйте и выполните все проверки одной командой:

```bash
#!/bin/bash
cd cpp/src/nodes/terrain/

echo "=== 1. VIVID_LOG в worker threads ==="
grep -n "VIVID_LOG" vivid_terrain_manager.cpp | grep -E "(_voxelize_chunk_task|_lod_upgrade_task)" -A10 -B10

echo ""
echo "=== 2. Unbounded caches в VividBiomeData ==="
grep -n "heightmap_cache" ../../data/resources/vivid_biome_data.cpp
grep -n "evict\|LRU\|max_cache_size\|cache_limit" ../../data/resources/vivid_biome_data.cpp

echo ""
echo "=== 3. Unbounded unused_chunks ==="
grep -n "unused_chunks" vivid_terrain_manager.cpp | grep -E "size\(\)|MAX_UNUSED"

echo ""
echo "=== 4. Двойной дисковый кэш ==="
grep -n "user://terrain_cache" vivid_terrain_chunk.cpp

echo ""
echo "=== 5. VividTerrain usage в сценах ==="
cd ../../../
grep -r "VividTerrain" game/ --include="*.tscn"

echo ""
echo "=== 6. Дубликаты методов ==="
cd cpp/src/nodes/terrain/
grep -rn "create_chunk_mesh_optimized" . --include="*.cpp" | wc -l
grep -rn "manager->get_lod_stride" . --include="*.cpp"

echo ""
echo "=== 7. Количество мьютексов ==="
grep -c "std::mutex" vivid_terrain_manager.h
grep "std::mutex" vivid_terrain_manager.h

echo ""
echo "=== 8. UtilityFunctions::print (прямые) ==="
grep -n "UtilityFunctions::print" *.cpp | grep -v "//"

echo ""
echo "=== 9. call_deferred в worker threads ==="
grep -n "call_deferred" vivid_terrain_manager.cpp | grep -E "(_voxelize_chunk_task|_lod_upgrade_task)" -A5 -B5

echo ""
echo "=== 10. Тесты ==="
cd ../../../
find . -name "*test*.cpp" -o -name "*test*.gd" -o -name "*test*.h"

echo ""
echo "=== GREP AUDIT ЗАВЕРШЁН ==="
```

**Использование:**
```bash
chmod +x grep_audit.sh
./grep_audit.sh > audit_results.txt
cat audit_results.txt
```

---

## 14. Интерпретация Результатов

После выполнения grep-audit, заполните таблицу:

| Проверка | Статус | Требуется Action |
|----------|--------|------------------|
| VIVID_LOG в worker threads | ☐ OK / ☐ НАЙДЕНО | Roadmap П.X |
| Unbounded heightmap_cache | ☐ OK / ☐ НАЙДЕНО | Roadmap Фаза 2.2 |
| Unbounded unused_chunks | ☐ OK / ☐ НАЙДЕНО | Roadmap Фаза 2.2 |
| Двойной дисковый кэш | ☐ OK / ☐ НАЙДЕНО | Roadmap Фаза 2.4 |
| VividTerrain usage | ☐ НЕ ИСПОЛЬЗУЕТСЯ / ☐ ИСПОЛЬЗУЕТСЯ | Roadmap Фаза 2.3 |
| Дубликаты методов | ☐ НЕТ / ☐ ЕСТЬ | Roadmap Фаза 2.3 |
| Мьютексов > 3 | ☐ ≤3 / ☐ >3 | Roadmap Фаза 3.2 |
| UtilityFunctions::print прямые | ☐ НЕТ / ☐ ЕСТЬ | Roadmap Фаза 2.1 |
| call_deferred в worker | ☐ НЕТ / ☐ ЕСТЬ | КРИТИЧНО — исправить немедленно |
| Тесты | ☐ ЕСТЬ / ☐ НЕТ | Roadmap Фаза 5.1 |

---

## 15. Следующие Шаги После Audit

1. **Обновить CODE_AUDIT_2026-08-05.md** с результатами grep-проверок.
2. **Обновить BASELINE_BEHAVIOR.md** — отметить подтверждённые/опровергнутые проблемы.
3. **Обновить ROADMAP_TERRAIN_STABILIZATION.md** — актуализировать приоритеты.
4. **Создать GitHub Issues** для каждой подтверждённой проблемы.

---

*Этот grep-audit — финальный этап code review. После него документация будет полностью актуальной.*
