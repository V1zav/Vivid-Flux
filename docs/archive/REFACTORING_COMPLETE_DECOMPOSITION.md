# VividTerrainManager — Complete Decomposition Plan

**Дата:** 2026-08-05  
**Статус:** Выполняется  
**Цель:** Полная декомпозиция God Object (2203 строки) за один проход

---

## Архитектура после декомпозиции

```
VividTerrainManager (Orchestrator)
├── VividTerrainChunkPool (управление пулом чанков)
├── VividTerrainEdgeSyncManager (синхронизация краёв)
├── VividTerrainCollisionManager (управление коллизиями)
├── VividVoxelizationDispatcher (воксельная генерация)
├── VividLodUpgradeDispatcher (LOD апгрейды)
└── VividTerrainStreaming (стриминг чанков)
```

---

## Компоненты

### 1. VividTerrainChunkPool ✅
**Файлы:** `vivid_terrain_chunk_pool.h/cpp`  
**Размер:** ~220 строк  
**Ответственность:** Pool management (acquire/release chunks)

### 2. VividTerrainEdgeSyncManager
**Файлы:** `vivid_terrain_edge_sync_manager.h/cpp`  
**Размер:** ~150 строк  
**Ответственность:** Edge height cache, синхронизация границ между чанками

### 3. VividTerrainCollisionManager
**Файлы:** `vivid_terrain_collision_manager.h/cpp`  
**Размер:** ~200 строк  
**Ответственность:** Collision updates (throttled, distance-based)

### 4. VividVoxelizationDispatcher
**Файлы:** `vivid_voxelization_dispatcher.h/cpp`  
**Размер:** ~400 строк  
**Ответственность:** Voxelization queue, worker tasks, result processing

### 5. VividLodUpgradeDispatcher
**Файлы:** `vivid_lod_upgrade_dispatcher.h/cpp`  
**Размер:** ~300 строк  
**Ответственность:** LOD upgrade queue, worker tasks, result processing

### 6. VividTerrainStreaming
**Файлы:** `vivid_terrain_streaming.h/cpp`  
**Размер:** ~500 строк  
**Ответственность:** Chunk streaming (spawn/despawn based on player position)

### 7. VividTerrainManager (Refactored)
**Файлы:** `vivid_terrain_manager.h/cpp`  
**Размер после:** ~400 строк (вместо 2203)  
**Ответственность:** Orchestration, settings, Godot bindings

---

## Порядок реализации

1. ✅ VividTerrainChunkPool (уже создан)
2. ⏳ VividTerrainEdgeSyncManager
3. ⏳ VividTerrainCollisionManager
4. ⏳ VividVoxelizationDispatcher
5. ⏳ VividLodUpgradeDispatcher
6. ⏳ VividTerrainStreaming
7. ⏳ Рефакторинг VividTerrainManager

---

## Метрики успеха

| Метрика | До | Цель | После |
|---------|-----|------|-------|
| Строк кода в Manager | 2203 | <500 | TBD |
| Количество мьютексов | 10+ | 2-3 | TBD |
| Количество классов | 1 | 7 | TBD |
| Среднее количество методов/класс | 50 | <15 | TBD |


