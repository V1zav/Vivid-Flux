#ifndef VIVID_LOG_H
#define VIVID_LOG_H

// VIVID_LOG macro family — the extension's only logging path.
//
// FILE SINK, NOT THE CONSOLE (2026-12-19). Every macro below writes to a log file through a
// background writer thread. Nothing reaches Godot's Output panel except VIVID_ERR.
//   Why: UtilityFunctions::print goes through Godot's logger to stdout synchronously on the
//   calling thread, and the editor's Output panel degrades badly past ~10k lines. Profiling
//   with console logging on measured the console, not the game — frame spikes that looked like
//   meshing cost were print cost. A file write here is one mutex + one string move on the
//   calling thread; the disk I/O happens on the writer thread.
//
// Where the file goes (resolved once, on first use):
//   running from the editor build  -> <project>/logs/vividflux.log   (game/logs, .gdignore'd)
//   exported build                 -> user://logs/vividflux.log
//   The previous run is kept as vividflux.prev.log. Every line carries seconds since start and
//   the thread kind: [M] main, [W] worker.
//
// Levels:
//   VIVID_LOG / VIVID_WARN  — debug builds only (VIVID_VERBOSE); no-op in release.
//   VIVID_LOG_HOT           — debug builds, and only while vivid_log::g_verbose_terrain is on
//                             (VividTerrainManager::verbose_logging). Per-chunk / per-frame noise.
//   VIVID_ERR               — always on, also mirrored to the Godot console (errors are rare and
//                             must be seen).
//   VIVID_LOG_WORKER / VIVID_ERR_WORKER — printf-style, POD arguments only, safe on
//                             WorkerThreadPool tasks. The Variant-based macros above format via
//                             UtilityFunctions::str (a Godot call) and are MAIN THREAD ONLY.
//
// Usage:
//   VIVID_LOG("[CHUNK] Spawning (", x, ", ", z, ")");           // main thread, Variant args
//   VIVID_LOG_WORKER("[MESH] chunk %d,%d: %d tris", cx, cz, n);  // any thread, printf args
//   VIVID_ERR("[TERRAIN] biome_data is NULL");                   // main thread

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cstddef>

namespace vivid_log {

enum Level : char {
    LEVEL_INFO = 'I',
    LEVEL_WARN = 'W',
    LEVEL_ERROR = 'E',
};

// Runtime switch for VIVID_LOG_HOT. C++17 inline variable: one definition across every TU.
inline bool g_verbose_terrain = false;

// Main thread: takes an already-formatted Godot String.
void write(Level p_level, const godot::String &p_message);
// Any thread: raw UTF-8, no Godot API touched.
void write_raw(Level p_level, const char *p_utf8, size_t p_len);
// Any thread: printf-style, POD arguments only.
void write_fmt(Level p_level, const char *p_fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

// Fault reporter only (vivid_crash): copies the not-yet-flushed buffer into p_dst without
// blocking — returns 0 if the sink mutex is held. Never allocates.
size_t crash_copy_pending(char *p_dst, size_t p_cap);

// Flushes the pending buffer and stops the writer thread. Called from module uninitialize;
// later writes are dropped rather than racing a torn-down sink.
void shutdown();

} // namespace vivid_log

#define VIVID_LOG_STR_(...) ::godot::UtilityFunctions::str(__VA_ARGS__)

#ifdef VIVID_VERBOSE
#define VIVID_LOG(...) ::vivid_log::write(::vivid_log::LEVEL_INFO, VIVID_LOG_STR_(__VA_ARGS__))
#define VIVID_WARN(...) ::vivid_log::write(::vivid_log::LEVEL_WARN, VIVID_LOG_STR_(__VA_ARGS__))
#define VIVID_LOG_HOT(...)                                                              \
    do {                                                                                \
        if (::vivid_log::g_verbose_terrain) {                                           \
            ::vivid_log::write(::vivid_log::LEVEL_INFO, VIVID_LOG_STR_(__VA_ARGS__));   \
        }                                                                               \
    } while (0)
#define VIVID_LOG_WORKER(...) ::vivid_log::write_fmt(::vivid_log::LEVEL_INFO, __VA_ARGS__)
#else
#define VIVID_LOG(...) ((void)0)
#define VIVID_WARN(...) ((void)0)
#define VIVID_LOG_HOT(...) ((void)0)
#define VIVID_LOG_WORKER(...) ((void)0)
#endif

// Errors: always on, file + console. MAIN THREAD ONLY (Variant formatting, printerr).
#define VIVID_ERR(...)                                                         \
    do {                                                                       \
        const ::godot::String vivid_err_msg_ = VIVID_LOG_STR_(__VA_ARGS__);    \
        ::vivid_log::write(::vivid_log::LEVEL_ERROR, vivid_err_msg_);          \
        ::godot::UtilityFunctions::printerr(vivid_err_msg_);                   \
    } while (0)

// Worker errors: file only (printerr is not callable off the main thread).
#define VIVID_ERR_WORKER(...) ::vivid_log::write_fmt(::vivid_log::LEVEL_ERROR, __VA_ARGS__)

#endif // VIVID_LOG_H
