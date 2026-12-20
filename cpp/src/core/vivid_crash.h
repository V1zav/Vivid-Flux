#ifndef VIVID_CRASH_H
#define VIVID_CRASH_H

// Fault reporter (debug builds, Windows; 2026-12-20).
//
// Godot's own crash handler prints "no debug info" for every frame of this extension, so a
// signal 11 used to leave nothing to work with. This installs a VECTORED exception handler that,
// on an access violation (or illegal instruction / divide by zero), synchronously writes into
// logs/fault.txt:
//   * the exception code, faulting address and the data address it tried to read/write,
//   * a symbolized stack (module!function file:line) via dbghelp and the extension's PDB
//     (debug builds link with /DEBUG:FULL),
//   * the log lines still sitting in the file sink's buffer (the last <=100 ms a crash would
//     otherwise lose).
// It then returns EXCEPTION_CONTINUE_SEARCH, so Godot's handler still runs as before.
//
// A vectored handler sees FIRST-CHANCE exceptions — ones some later handler may still catch.
// The file says so, keeps at most MAX_REPORTS reports per run, and is rotated to
// fault.prev.txt at startup. If the process kept running after a report, it was handled.
//
// install() is called by vivid_log once the log directory is known; uninstall() MUST run from
// module uninitialize — a handler left registered after the DLL unloads points at freed code.
// No-ops outside Windows debug builds.

#include <string>

namespace vivid_crash {

void install(const std::string &p_log_dir_utf8);
void uninstall();

} // namespace vivid_crash

#endif // VIVID_CRASH_H
