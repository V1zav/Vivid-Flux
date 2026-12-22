#include "vivid_log.h"
#include "vivid_crash.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

// File sink behind the VIVID_LOG macros. See vivid_log.h for the why.
//
// Shape: callers append formatted lines to one std::string under a mutex and return; a single
// writer thread swaps the buffer out every 100 ms (or sooner when it grows past 64 KB) and
// writes it with one ofstream call. The calling thread never touches the disk.
//
// std-only below the path resolution, so write_raw / write_fmt are safe from worker threads.
// The path needs Godot (ProjectSettings / OS), so it is resolved on the first main-thread
// write(); worker lines that arrive before that simply wait in the buffer.

namespace {

namespace fs = std::filesystem;

constexpr size_t FLUSH_THRESHOLD = 64 * 1024;
constexpr size_t MAX_PENDING = 32 * 1024 * 1024; // writer stalled -> drop, never grow unbounded
constexpr auto FLUSH_INTERVAL = std::chrono::milliseconds(100);

struct Sink {
    std::mutex mutex;
    std::condition_variable cv;
    std::string pending;
    size_t dropped = 0;

    std::thread writer;
    bool writer_started = false;
    bool stop = false;
    bool closed = false;

    std::string path_utf8;      // set once, on the main thread
    bool path_resolved = false;

    std::thread::id main_thread;
    bool main_known = false;

    const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
};

// Leaked on purpose: a static with a joinable std::thread would std::terminate in its
// destructor if the module were unloaded without shutdown() (e.g. a crash path).
Sink &sink() {
    static Sink *s = new Sink();
    return *s;
}

void writer_loop() {
    Sink &s = sink();
    std::ofstream out;
    std::string chunk;

    for (;;) {
        bool stopping = false;
        {
            std::unique_lock<std::mutex> lock(s.mutex);
            s.cv.wait_for(lock, FLUSH_INTERVAL, [&s] {
                return s.stop || s.pending.size() >= FLUSH_THRESHOLD;
            });
            stopping = s.stop;
            if (!s.path_resolved) {
                if (stopping) return; // never learned where to write; nothing to flush to
                continue;
            }
            if (!out.is_open()) {
                out.open(fs::u8path(s.path_utf8), std::ios::binary | std::ios::trunc);
                if (!out.is_open()) {
                    // Cannot write the log. Stop collecting rather than buffering forever.
                    s.closed = true;
                    s.pending.clear();
                    return;
                }
            }
            if (s.dropped > 0) {
                char note[96];
                std::snprintf(note, sizeof(note), "[vivid_log] dropped %zu line(s): writer stalled\n",
                              s.dropped);
                s.pending.insert(0, note);
                s.dropped = 0;
            }
            chunk.swap(s.pending);
        }

        if (!chunk.empty()) {
            out.write(chunk.data(), (std::streamsize)chunk.size());
            out.flush(); // a crash must not eat the last 100 ms of log
            chunk.clear();
        }
        if (stopping) return;
    }
}

// Caller holds s.mutex.
void append_locked(Sink &s, char p_thread_tag, vivid_log::Level p_level, const char *p_utf8, size_t p_len) {
    if (s.closed) return;
    if (s.pending.size() > MAX_PENDING) {
        s.dropped++;
        return;
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.t0).count();
    char prefix[48];
    const int n = std::snprintf(prefix, sizeof(prefix), "[%10.3f] [%c] [%c] ", secs, p_thread_tag, (char)p_level);
    if (n > 0) s.pending.append(prefix, (size_t)n);
    s.pending.append(p_utf8, p_len);
    s.pending.push_back('\n');

    if (!s.writer_started) {
        s.writer_started = true;
        s.writer = std::thread(writer_loop);
    }
    if (s.pending.size() >= FLUSH_THRESHOLD) s.cv.notify_one();
}

char thread_tag(const Sink &s) {
    return (s.main_known && std::this_thread::get_id() == s.main_thread) ? 'M' : 'W';
}

// Main thread only (Godot API). Picks the log location and rotates the previous run's file.
std::string resolve_path_main_thread() {
    using namespace godot;
    String dir;
    OS *os = OS::get_singleton();
    if (os && os->has_feature("editor")) {
        // Editor build (incl. running the project from the editor): next to the project, where
        // the developer looks. A .gdignore keeps Godot's importer out of the folder.
        dir = ProjectSettings::get_singleton()->globalize_path("res://logs");
    } else {
        dir = ProjectSettings::get_singleton()->globalize_path("user://logs");
    }
    const std::string dir_utf8 = dir.utf8().get_data();

    std::error_code ec;
    const fs::path dir_path = fs::u8path(dir_utf8);
    fs::create_directories(dir_path, ec);
    if (os && os->has_feature("editor")) {
        const fs::path ignore = dir_path / ".gdignore";
        if (!fs::exists(ignore, ec)) std::ofstream(ignore).close();
    }

    // The editor and the game it starts are two processes: in one file they overwrite each other.
    const bool editor = Engine::get_singleton()->is_editor_hint();
    const fs::path log_path = dir_path / (editor ? "vividflux.editor.log" : "vividflux.log");
    const fs::path prev_path = dir_path / (editor ? "vividflux.editor.prev.log" : "vividflux.prev.log");
    if (fs::exists(log_path, ec)) {
        fs::remove(prev_path, ec);
        fs::rename(log_path, prev_path, ec);
    }
    return log_path.u8string();
}

} // namespace

namespace vivid_log {

void write(Level p_level, const godot::String &p_message) {
    Sink &s = sink();
    // Resolve the path outside the lock: it calls into Godot. write() is main-thread-only by
    // contract, so this block runs on exactly one thread and needs no guard of its own beyond
    // the flag handoff below.
    bool need_path = false;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.closed) return;
        if (!s.main_known) {
            s.main_thread = std::this_thread::get_id();
            s.main_known = true;
        }
        need_path = !s.path_resolved;
    }
    if (need_path) {
        std::string path = resolve_path_main_thread();
        // Debug builds: the fault reporter writes next to the log (logs/fault.txt).
        vivid_crash::install(fs::u8path(path).parent_path().u8string());
        std::lock_guard<std::mutex> lock(s.mutex);
        s.path_utf8 = std::move(path);
        s.path_resolved = true;
    }

    // godot::String(const char*) decodes as LATIN-1, so a UTF-8 literal in our sources ("→",
    // Cyrillic) arrives as one char per byte. If nothing in the message is above U+00FF, the
    // latin1 bytes ARE the original UTF-8 bytes; write those. Otherwise it holds real Unicode
    // (e.g. a path from the engine) and utf8() is correct.
    const char32_t *c = p_message.ptr();
    const int64_t n = p_message.length();
    std::string bytes;
    bytes.reserve((size_t)n);
    for (int64_t i = 0; i < n; i++) {
        if ((uint32_t)c[i] > 0xFFu) { bytes.clear(); break; }
        bytes.push_back((char)(unsigned char)c[i]);
    }
    if (bytes.empty() && n > 0) {
        const godot::CharString utf8 = p_message.utf8();
        bytes.assign(utf8.get_data(), (size_t)utf8.length());
    }
    std::lock_guard<std::mutex> lock(s.mutex);
    append_locked(s, 'M', p_level, bytes.data(), bytes.size());
}

void write_raw(Level p_level, const char *p_utf8, size_t p_len) {
    if (!p_utf8) return;
    Sink &s = sink();
    std::lock_guard<std::mutex> lock(s.mutex);
    append_locked(s, thread_tag(s), p_level, p_utf8, p_len);
}

void write_fmt(Level p_level, const char *p_fmt, ...) {
    if (!p_fmt) return;
    char buf[1024];
    va_list args;
    va_start(args, p_fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), p_fmt, args);
    va_end(args);
    if (n < 0) return;
    write_raw(p_level, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
}

size_t crash_copy_pending(char *p_dst, size_t p_cap) {
    Sink &s = sink();
    std::unique_lock<std::mutex> lock(s.mutex, std::try_to_lock);
    if (!lock.owns_lock() || p_cap == 0) return 0;
    // Keep the newest lines if the buffer is larger than the destination.
    const size_t n = std::min(s.pending.size(), p_cap);
    std::memcpy(p_dst, s.pending.data() + (s.pending.size() - n), n);
    return n;
}

void shutdown() {
    vivid_crash::uninstall(); // handler code lives in this DLL; never leave it registered
    Sink &s = sink();
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.closed && !s.writer_started) return;
        s.stop = true;
        if (s.writer_started) to_join = std::move(s.writer);
        s.writer_started = false;
    }
    s.cv.notify_one();
    if (to_join.joinable()) to_join.join();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.closed = true;
}

} // namespace vivid_log
