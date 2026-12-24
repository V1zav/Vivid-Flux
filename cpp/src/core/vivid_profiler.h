#ifndef VIVID_PROFILER_H
#define VIVID_PROFILER_H

// Frame profiler (F1, 2026-12-20). Main-thread sections timed per frame; one summary line every
// WINDOW_SEC goes to the log FILE (never the console):
//
//   [PERF] 2.00s 287f fps=143.5 frame avg 6.97 p99 9.80 max 14.2 >6.94ms:41 >16.7ms:0 |
//          terrain 1.10/3.40 vox_fin 0.30/2.10(x12) collider 0.20/1.90(x3) ...
//
// Section columns are "avg ms per frame / worst single frame ms (calls in window)"; a section
// that never ran in the window is omitted. "frame" is wall time between frame_tick() calls, so
// it includes rendering waits and everything outside the extension. godot_proc / godot_phys
// are Godot's own TIME_PROCESS / TIME_PHYSICS_PROCESS monitors — NOTE: Godot 4 publishes those
// as the MAXIMUM over the last second, refreshed once per second, and TIME_PROCESS includes the
// RenderingServer draw. render cpu/gpu/setup are per-frame RenderingServer measurements of the
// viewport given to set_render_viewport (GPU numbers lag a frame or two). frame - terrain is the
// part this profiler does not see (scripts, physics, render submission, vsync).
// draws / objects / bodies: what the last frame of the window drew (visible + shadow pass) and how
// many physics bodies were awake: says whether a dearer frame simply had more in it.
//
// MAIN THREAD ONLY: plain counters, no atomics. Worker time belongs in the worker's own log.
// Debug builds only (VIVID_VERBOSE): in release VIVID_PROF_SCOPE compiles to nothing.
// Clock: std::chrono::steady_clock — native, no GDExtension call per sample.

#include <godot_cpp/variant/rid.hpp>

#include <cstdint>

namespace vivid_prof {

enum Section : uint8_t {
    TERRAIN,        // whole VividTerrainManager::_process
    PERSIST,        // deferred save/load jobs
    PREGEN,         // pregeneration queue
    GEN_QUEUE,      // heightmap generation queue (LOD changes)
    STREAMING,      // update_streaming on chunk change
    HM_APPLY,       // worker heightmaps -> cache + heightmap mesh (HM-WORKER)
    LOD_SCAN,       // passive LOD-maintenance scan
    VOX_DISPATCH,   // voxelize queue sort + dispatch
    LOD_DISPATCH,   // lod upgrade dispatch
    VOX_FINALIZE,   // voxelize results -> finalize_voxel_mesh
    LOD_FINALIZE,   // lod results -> finalize_voxel_mesh
    SPARSE_FREE,    // deferred sparse chunk frees
    HM_COLLISION,   // heightmap collision manager
    COLLIDER,       // _setup_voxel_collision (deferred call, outside TERRAIN)
    FAR_SHELL,      // far terrain mask + mesh upload
    DEBRIS,         // hanging pieces: spawn, release, ground under them
    BLOCKS,         // of DEBRIS: the solver of the big pieces
    BRUSH,          // _apply_brush CSG write + remesh requests
    PLAYER,         // VividPlayer::_physics_process (outside TERRAIN, like all below)
    TRACES,         // VividGroundTraces::_process
    WEATHER,        // VividWeather::_process
    ENEMIES,        // enemy ticks and their director
    SPRINGS,        // VividBodySprings, VividBodyLife: what moves a character on top of its clip
    WATER,          // VividWater::_process: mesh uploads, rings, mist
    SECTION_COUNT
};

constexpr double WINDOW_SEC = 2.0;

uint64_t now_usec();
void add(Section p_section, uint64_t p_usec);
// Turns on RenderingServer render-time measurement for this viewport and adds its CPU / GPU
// render time and the frame-setup time to the summary. Without it the summary cannot tell a
// render stall (shader compile, upload) from game code. Call once from the main thread.
void set_render_viewport(const godot::RID &p_viewport);
// Once per frame from the main loop (VividTerrainManager::_process entry). Closes the previous
// frame and, when the window is full, writes the summary line.
void frame_tick();

struct Scope {
    Section section;
    uint64_t t0;
    explicit Scope(Section p_section) : section(p_section), t0(now_usec()) {}
    ~Scope() { add(section, now_usec() - t0); }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
};

} // namespace vivid_prof

#define VIVID_PROF_CAT2_(a, b) a##b
#define VIVID_PROF_CAT_(a, b) VIVID_PROF_CAT2_(a, b)

#ifdef VIVID_VERBOSE
#define VIVID_PROF_SCOPE(sec) ::vivid_prof::Scope VIVID_PROF_CAT_(vivid_prof_scope_, __LINE__)(::vivid_prof::sec)
#define VIVID_PROF_FRAME() ::vivid_prof::frame_tick()
#else
#define VIVID_PROF_SCOPE(sec) ((void)0)
#define VIVID_PROF_FRAME() ((void)0)
#endif

#endif // VIVID_PROFILER_H
