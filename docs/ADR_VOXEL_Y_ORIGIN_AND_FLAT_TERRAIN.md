# ADR: Voxel Y Origin and Flat Terrain Degeneracy

**Status:** Proposed (awaiting human design decision)  
**Date:** 2026-08-09  
**Context:** Audit round 4 — RC-2 (lowland holes)  
**Supersedes:** Partial Y-space unification from P0-round3

---

## Problem

On flat terrain where `calculate_height()` returns 0 (clamped by `std::max(0.0f, final_y)`), the voxel grid degenerates and Marching Cubes produces no geometry. This causes systematic grey voids on lowlands, beaches, and coastal areas.

### Root cause chain

1. `VividBiomeData::calculate_height()` → `return std::max(0.0f, final_y)` — hard clamp to 0.
2. Flat coastal regions: `min_height == max_height == 0` across large areas.
3. `VividSparseVoxelChunk`: `world_offset.y = floor(min_height)` → **0**.
4. `generate_density_grid`: `surface_min_y = surface_y - surface_depth` → tries to scan below Y=0.
5. Local Y clamp: `y ≥ 0` → no solid voxels below surface.
6. Density at bottom layer ≈ `surface - world_y ≈ 0` (exactly iso level); above → air.
7. **No solid cells below surface** → Marching Cubes degenerates (all corners on iso or all air).

### Why it doesn't affect high relief

On terrain with `min_height < max_height` inside a chunk: grid origin shifts down (e.g. `world_offset.y = -15`), vertical slack under surface exists naturally, MC produces valid geometry.

---

## Decision options

### Option A: Margin under min (recommended)

**Approach:** Always ensure the grid extends below `min_height` by at least `surface_depth` voxels.

```
world_offset.y = floor(min_height) - surface_depth
```

This guarantees solid voxels below the surface even when `min_height == max_height == 0`.

**Pros:**
- Minimal change (one formula).
- Bounded memory increase: `surface_depth` (8) extra voxels on Y axis.
- Preserves all existing behavior for high-relief terrain (already works).
- No dependency on water_level design decision.

**Cons:**
- Grid volume increases by `surface_depth` on Y axis (8 extra layers × grid_size² per chunk).
- If `min_height` is 0, grid extends to Y=-8. If engine doesn't support negative Y in density grid, needs verification.

**Code touch:**
- `vivid_sparse_voxel_chunk.cpp`: Change `world_offset.y = floor(min_height)` to `world_offset.y = floor(min_height) - surface_depth`.
- `vivid_marching_cubes_mesher.cpp`: Ensure `surface_min_y` / `surface_max_y` scan includes the margin zone.
- Verify all downstream consumers of `world_offset.y` handle negative values.

### Option B: Wire `water_level` as clamp floor

**Approach:** Replace `std::max(0.0f, final_y)` with `std::max(water_level, final_y)`.

```cpp
// In calculate_height():
return std::max(water_level, final_y);
```

If `water_level > 0`: grid origin shifts up, surface sits above grid bottom.

**Pros:**
- Semantically correct if water_level represents "minimum land height".
- Provides design knob for coastal aesthetics.
- Could drive water rendering in future.

**Cons:**
- Changes height semantics for ALL biomes (needs testing across seeds).
- `water_level` is currently unused/dead — requires design decision on its meaning.
- If `water_level = 0` (default): same as current behavior, no fix.
- If `water_level > 0`: raises terrain on ALL flat areas, not just coastal.

**Code touch:**
- `vivid_biome_data.cpp`: Change clamp in `calculate_height()`.
- `vivid_biome_data.h`: Ensure `water_level` is accessible.
- Testing across multiple seeds and biomes.

### Option C: Hybrid (A + B deferred)

**Approach:** Apply Option A (margin under min) now. Wire `water_level` later when design decision is made.

**Pros:**
- Fixes the bug immediately.
- Water_level integration can happen later without breaking anything.
- No design decision needed now.

**Cons:**
- Two mechanisms for vertical margin (margin + water_level) may overlap in future.

---

## Recommendation

**Option C (Hybrid):** Apply Option A margin fix immediately. Defer water_level wiring to P1-BIOME after design decision.

---

## Consequences

### If Option A is chosen:
- Flat terrain: solid voxels below surface guaranteed.
- Memory: +8 layers × grid_size² per chunk on flat terrain (bounded, acceptable).
- Performance: +8 layers in density scan (bounded by `surface_depth`).
- No change to high-relief terrain (already works).

### If Option B is chosen later:
- `water_level = 0`: no change (same as current).
- `water_level > 0`: terrain raised uniformly, may need re-tuning of density params.
- Requires decision: is water_level a gameplay mechanic (ocean depth) or aesthetic (minimum ground)?

### Open question:
**Is `max(0)` clamp intentional?** If the game world is supposed to have ocean/water at Y=0, then the clamp is correct and the margin approach (Option A) is sufficient. If the clamp is a placeholder for water_level logic, then Option B is more correct long-term.

**Status:** Requires human design decision before implementation. The repair plan recommends Option A as immediate fix, with Option B deferred.

---

## References

- `vivid_biome_data.cpp::calculate_height()` — `return std::max(0.0f, final_y)`
- `vivid_sparse_voxel_chunk.cpp` — `world_offset.y = floor(min_height)`
- `vivid_marching_cubes_mesher.cpp` — `generate_density_grid()` surface band scan
- `docs/TERRAIN_REPAIR_PLAN.md` — P0-Y template
- `docs/BASELINE_BEHAVIOR.md` — RC-2 description
- `docs/VIVID_FLUX_CURRENT_VISION.md` — §5.6 "What is still broken"