#include "vivid_profiler.h"

#include "vivid_log.h"

#include <godot_cpp/classes/performance.hpp>
#include <godot_cpp/classes/rendering_server.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace vivid_prof {
namespace {

const char *const SECTION_NAMES[SECTION_COUNT] = {
    "terrain", "persist", "pregen", "gen_q", "stream", "hm_apply", "lod_scan",
    "vox_disp", "lod_disp", "vox_fin", "lod_fin", "sparse_free", "hm_col", "collider", "far", "debris", "blocks", "brush",
    "player", "traces", "weather", "enemies", "springs", "water",
};

struct SectionStats {
    uint64_t frame_us = 0;  // accumulated in the current frame
    uint64_t window_us = 0; // sum over the window
    uint64_t max_frame_us = 0;
    uint32_t calls = 0;
};

struct State {
    SectionStats sections[SECTION_COUNT];
    std::vector<uint32_t> frame_samples_us; // one per closed frame in the window
    // Godot's own per-frame timers (Performance monitors, previous frame): all _process
    // callbacks, and the physics iteration (physics_process callbacks + physics server step).
    // They say whether a spike the extension did not time is scripts/nodes or physics.
    double proc_sum_ms = 0.0, proc_max_ms = 0.0;
    double phys_sum_ms = 0.0, phys_max_ms = 0.0;
    godot::RID viewport;
    struct Acc {
        double sum = 0.0, max = 0.0;
        void add(double v) { sum += v; max = std::max(max, v); }
    } r_cpu, r_gpu, r_setup;
    uint64_t last_tick_us = 0;
    uint64_t window_start_us = 0;
};

State &state() {
    static State s;
    return s;
}

void write_summary(State &s, uint64_t p_window_us) {
    std::vector<uint32_t> &f = s.frame_samples_us;
    const size_t n = f.size();
    if (n == 0) return;

    uint64_t sum = 0;
    uint32_t over_144 = 0, over_60 = 0;
    for (uint32_t v : f) {
        sum += v;
        if (v > 6944) over_144++;
        if (v > 16667) over_60++;
    }
    const uint32_t max_us = *std::max_element(f.begin(), f.end());
    const size_t p99_idx = std::min(n - 1, (n * 99) / 100);
    std::nth_element(f.begin(), f.begin() + p99_idx, f.end());
    const uint32_t p99_us = f[p99_idx];

    const double win_s = (double)p_window_us / 1e6;
    char buf[160];
    std::string line;
    line.reserve(512);
    std::snprintf(buf, sizeof(buf),
                  "[PERF] %.2fs %zuf fps=%.1f frame avg %.2f p99 %.2f max %.2f >6.94ms:%u >16.7ms:%u |",
                  win_s, n, (double)n / win_s, (double)sum / n / 1000.0, p99_us / 1000.0,
                  max_us / 1000.0, over_144, over_60);
    line += buf;
    std::snprintf(buf, sizeof(buf), " godot_proc %.2f/%.2f godot_phys %.2f/%.2f |",
                  s.proc_sum_ms / n, s.proc_max_ms, s.phys_sum_ms / n, s.phys_max_ms);
    line += buf;
    if (s.viewport.is_valid()) {
        std::snprintf(buf, sizeof(buf), " render cpu %.2f/%.2f gpu %.2f/%.2f setup %.2f/%.2f |",
                      s.r_cpu.sum / n, s.r_cpu.max, s.r_gpu.sum / n, s.r_gpu.max,
                      s.r_setup.sum / n, s.r_setup.max);
        line += buf;
    }

    const godot::Performance *perf = godot::Performance::get_singleton();
    std::snprintf(buf, sizeof(buf), " draws %d objects %d bodies %d |",
                  (int)perf->get_monitor(godot::Performance::RENDER_TOTAL_DRAW_CALLS_IN_FRAME),
                  (int)perf->get_monitor(godot::Performance::RENDER_TOTAL_OBJECTS_IN_FRAME),
                  (int)perf->get_monitor(godot::Performance::PHYSICS_3D_ACTIVE_OBJECTS));
    line += buf;

    for (int i = 0; i < SECTION_COUNT; i++) {
        const SectionStats &st = s.sections[i];
        if (st.calls == 0) continue;
        std::snprintf(buf, sizeof(buf), " %s %.2f/%.2f(x%u)", SECTION_NAMES[i],
                      (double)st.window_us / n / 1000.0, st.max_frame_us / 1000.0, st.calls);
        line += buf;
    }
    vivid_log::write_raw(vivid_log::LEVEL_INFO, line.data(), line.size());
}

} // namespace

uint64_t now_usec() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

void set_render_viewport(const godot::RID &p_viewport) {
    if (!p_viewport.is_valid()) return;
    godot::RenderingServer::get_singleton()->viewport_set_measure_render_time(p_viewport, true);
    state().viewport = p_viewport;
}

void add(Section p_section, uint64_t p_usec) {
    SectionStats &st = state().sections[p_section];
    st.frame_us += p_usec;
    st.calls++;
}

void frame_tick() {
    State &s = state();
    const uint64_t now = now_usec();
    if (s.last_tick_us == 0) {
        // First frame: start the window, discard whatever was timed before it.
        s.last_tick_us = s.window_start_us = now;
        for (SectionStats &st : s.sections) st = SectionStats();
        s.frame_samples_us.reserve(1024);
        return;
    }

    s.frame_samples_us.push_back((uint32_t)std::min<uint64_t>(now - s.last_tick_us, UINT32_MAX));
    s.last_tick_us = now;
    godot::Performance *perf = godot::Performance::get_singleton();
    const double proc_ms = perf->get_monitor(godot::Performance::TIME_PROCESS) * 1000.0;
    const double phys_ms = perf->get_monitor(godot::Performance::TIME_PHYSICS_PROCESS) * 1000.0;
    s.proc_sum_ms += proc_ms;
    s.proc_max_ms = std::max(s.proc_max_ms, proc_ms);
    s.phys_sum_ms += phys_ms;
    s.phys_max_ms = std::max(s.phys_max_ms, phys_ms);
    if (s.viewport.is_valid()) {
        godot::RenderingServer *rs = godot::RenderingServer::get_singleton();
        s.r_cpu.add(rs->viewport_get_measured_render_time_cpu(s.viewport));
        s.r_gpu.add(rs->viewport_get_measured_render_time_gpu(s.viewport));
        s.r_setup.add(rs->get_frame_setup_time_cpu());
    }
    for (SectionStats &st : s.sections) {
        st.window_us += st.frame_us;
        st.max_frame_us = std::max(st.max_frame_us, st.frame_us);
        st.frame_us = 0;
    }

    const uint64_t window_us = now - s.window_start_us;
    if ((double)window_us < WINDOW_SEC * 1e6) return;

    write_summary(s, window_us);
    s.frame_samples_us.clear();
    s.proc_sum_ms = s.proc_max_ms = s.phys_sum_ms = s.phys_max_ms = 0.0;
    s.r_cpu = s.r_gpu = s.r_setup = State::Acc();
    s.window_start_us = now;
    for (SectionStats &st : s.sections) st = SectionStats();
}

} // namespace vivid_prof
