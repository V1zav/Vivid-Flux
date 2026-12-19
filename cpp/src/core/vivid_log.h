#ifndef VIVID_LOG_H
#define VIVID_LOG_H

// PROFESSIONAL NOTE (Phase 2.1 of stabilization roadmap):
// VIVID_LOG macro family — replaces raw UtilityFunctions::print in hot paths.
//
// Design:
//   - VIVID_LOG / VIVID_WARN compile to no-op unless VIVID_VERBOSE is defined.
//   - VIVID_ERR is ALWAYS active (even in release) — critical errors must never be hidden.
//
// CRITICAL (Phase 1 thread-safety fix):
//   - These macros call UtilityFunctions::print/printerr which are MAIN-THREAD ONLY.
//   - NEVER use VIVID_LOG / VIVID_ERR from worker threads (WorkerThreadPool tasks).
//   - For worker threads, use VIVID_LOG_WORKER which is ALWAYS a no-op.
//   - Errors from workers should be stored in result structs and logged on main thread.
//
// Usage:
//   VIVID_LOG("[CHUNK] Spawning (", x, ", ", z, ")");  // Main thread only
//   VIVID_LOG_WORKER("[WORKER] Processing...");        // Safe from workers (no-op)
//   VIVID_ERR("[TERRAIN] biome_data is NULL");         // Main thread only
//
// Release build (template_release) — define NDEBUG or simply do not define VIVID_VERBOSE:
//   only VIVID_ERR produces output.

#include <godot_cpp/variant/utility_functions.hpp>

#ifdef VIVID_VERBOSE
#define VIVID_LOG(...) ::godot::UtilityFunctions::print(__VA_ARGS__)
#define VIVID_WARN(...) ::godot::UtilityFunctions::print(__VA_ARGS__)
#else
#define VIVID_LOG(...) ((void)0)
#define VIVID_WARN(...) ((void)0)
#endif

// Errors are always visible (MAIN THREAD ONLY).
#define VIVID_ERR(...) ::godot::UtilityFunctions::printerr(__VA_ARGS__)

// ============================================================================
// HOT-PATH LOGGING (runtime switch, default OFF)
// ============================================================================
// VIVID_LOG fires on every call in a debug build. That is fine for one-off events (startup,
// seed change, shutdown) but ruinous for the per-chunk / per-frame terrain logs: streaming a
// view's worth of chunks or terraforming a hillside produces hundreds of prints per second,
// and UtilityFunctions::print goes through Godot's logger to stdout SYNCHRONOUSLY on the
// calling thread. Measured in practice as frame stutter that looked like a meshing cost but
// was pure console I/O.
//
// VIVID_LOG_HOT keeps those call sites in the source — they are the only instrumentation this
// subsystem has — but costs one predictable branch when the switch is off, which it is by
// default. Toggle it from the Inspector via VividTerrainManager::verbose_logging.
//
// C++17 inline variable: one definition across every translation unit, no separate .cpp.
namespace vivid_log {
inline bool g_verbose_terrain = false;
}

#ifdef VIVID_VERBOSE
#define VIVID_LOG_HOT(...)                                            do {                                                                  if (::vivid_log::g_verbose_terrain) {                                 ::godot::UtilityFunctions::print(__VA_ARGS__);                }                                                             } while (0)
#else
// Release builds never had these prints at all; keep it that way.
#define VIVID_LOG_HOT(...) ((void)0)
#endif

// CRITICAL: Worker-safe macros — ALWAYS no-op to prevent crashes.
// UtilityFunctions::print is NOT thread-safe and will crash if called from workers.
// Use these in any code path that may execute on WorkerThreadPool.
#define VIVID_LOG_WORKER(...) ((void)0)
#define VIVID_ERR_WORKER(...) ((void)0)

#endif // VIVID_LOG_H
