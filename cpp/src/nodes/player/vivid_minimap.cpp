#include "vivid_minimap.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../data/resources/vivid_biome_data.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>

#include <cmath>
#include <vector>

using namespace godot;

struct VividMinimap::Task {
    uint64_t manager_id = 0;
    Ref<VividBiomeData> biome;
    Vector2 centre;
    std::shared_ptr<Result> result;
};

VividMinimap::VividMinimap() {
    result = std::make_shared<Result>();
    set_mouse_filter(MOUSE_FILTER_IGNORE);
    set_clip_contents(true);
    set_anchors_preset(PRESET_TOP_RIGHT);
    set_offset(godot::SIDE_LEFT, -SIDE - 20.0f);
    set_offset(godot::SIDE_TOP, 20.0f);
    set_offset(godot::SIDE_RIGHT, -20.0f);
    set_offset(godot::SIDE_BOTTOM, 20.0f + SIDE);
}

// ===== WORKER =====

void VividMinimap::_build(void *p_userdata) {
    Task *t = static_cast<Task *>(p_userdata);
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(ObjectDB::get_instance(t->manager_id));
    if (!mgr) { memdelete(t); return; } // only after the barrier drained; see _voxelize_chunk_task

    constexpr int M = PIXELS + 1;
    std::vector<float> h((size_t)M * M);
    PackedVector3Array at;
    at.resize(PIXELS * PIXELS);
    Vector3 *spots = at.ptrw();
    const float x0 = t->centre.x - 0.5f * PIXELS * METRES_PER_PIXEL, z0 = t->centre.y - 0.5f * PIXELS * METRES_PER_PIXEL;
    bool stop = false;
    for (int j = 0; j < M && !(stop = mgr->shutting_down.load()); j++)
        for (int i = 0; i < M; i++) {
            const float x = x0 + (float)i * METRES_PER_PIXEL, z = z0 + (float)j * METRES_PER_PIXEL;
            h[(size_t)j * M + i] = t->biome->calculate_height(x, z);
            if (i < PIXELS && j < PIXELS) spots[j * PIXELS + i] = Vector3(x, 0, z);
        }
    if (!stop) {
        const PackedColorArray cover = t->biome->cover_colors(at, 0.0f, 0.0f);
        const Color *c = cover.ptr();
        PackedByteArray out;
        out.resize(PIXELS * PIXELS * 3);
        uint8_t *px = out.ptrw();
        const float snow_from = vivid_landform::snow_line(t->biome->climate_base(t->centre.x, t->centre.y));
        const Vector3 sun = Vector3(-0.5f, 0.75f, -0.45f).normalized();
        for (int j = 0; j < PIXELS; j++) {
            for (int i = 0; i < PIXELS; i++) {
                const float here = h[(size_t)j * M + i];
                const float dx = here - h[(size_t)j * M + i + 1], dz = here - h[(size_t)(j + 1) * M + i];
                const Vector3 n = Vector3(dx, METRES_PER_PIXEL, dz).normalized();
                const Color &mix = c[j * PIXELS + i]; // see VividBiomeData::cover_colors
                const float sand = MIN(MIN(mix.r, mix.g), MIN(mix.b, mix.a));
                const Color k = (mix - Color(sand, sand, sand, sand)) / MAX(0.05f, 1.0f - sand); // basalt, ice, crystal, dust
                Color ground = Color(0.27f, 0.38f, 0.17f).lerp(Color(0.42f, 0.38f, 0.33f), CLAMP((0.9f - n.y) * 6.0f, 0.0f, 1.0f));
                ground = ground.lerp(Color(0.92f, 0.94f, 0.97f), CLAMP((here - snow_from) / 8.0f, 0.0f, 1.0f)); // lasting snow
                ground = ground.lerp(Color(0.20f, 0.19f, 0.21f), k.r).lerp(Color(0.62f, 0.80f, 0.90f), k.g)
                               .lerp(Color(0.62f, 0.45f, 0.78f), k.b).lerp(Color(0.66f, 0.50f, 0.33f), k.a).lerp(Color(0.52f, 0.48f, 0.40f), sand);
                const vivid_hydrology::Water w = t->biome->water_at(spots[j * PIXELS + i].x, spots[j * PIXELS + i].z);
                const bool wet = w.here && w.level > here;
                const float light = 0.45f + 0.75f * MAX(0.0f, n.dot(sun));
                const bool contour = (int)std::floor(here / 10.0f) != (int)std::floor((here - dx) / 10.0f) ||
                                     (int)std::floor(here / 10.0f) != (int)std::floor((here - dz) / 10.0f);
                if (wet) {
                    ground = Color(0.24f, 0.46f, 0.62f).lerp(Color(0.10f, 0.24f, 0.42f), MIN(1.0f, (w.level - here) / 4.0f)).lerp(Color(0.85f, 0.92f, 0.96f), w.fall ? 0.9f : 0.5f * w.rough);
                    for (int b = 0; b < 3; b++) *px++ = (uint8_t)CLAMP(ground[b] * 255.0f, 0.0f, 255.0f);
                    continue;
                }
                for (int b = 0; b < 3; b++)
                    *px++ = (uint8_t)CLAMP(ground[b] * light * (contour ? 0.78f : 1.0f) * 255.0f, 0.0f, 255.0f);
            }
        }
        std::lock_guard<std::mutex> lock(t->result->mutex);
        t->result->pixels = out;
        t->result->ready = true;
    }
    memdelete(t); // drops the biome reference before the barrier opens
    mgr->jobs.background_in_flight.fetch_sub(1);
}

// ===== MAIN THREAD =====

void VividMinimap::_request(VividTerrainManager *p_manager, const Vector2 &p_centre) {
    asked = p_centre;
    seed_asked = p_manager->get_seed();
    in_flight = true;
    Task *t = memnew(Task);
    t->manager_id = p_manager->get_instance_id();
    t->biome = p_manager->get_biome_data();
    t->centre = p_centre;
    t->result = result;
    p_manager->jobs.background_in_flight.fetch_add(1); // released by the worker on every exit
    WorkerThreadPool::get_singleton()->add_native_task(&VividMinimap::_build, t);
}

void VividMinimap::_process(double delta) {
    if (!is_visible_in_tree()) return;
    redraw -= (float)delta;
    if (redraw > 0.0f) return;
    redraw = REDRAW_SECONDS;
    VividTerrainManager *mgr = Object::cast_to<VividTerrainManager>(get_tree()->get_first_node_in_group("terrain_manager"));
    const Node3D *player = Object::cast_to<Node3D>(get_tree()->get_first_node_in_group("player"));
    if (!mgr || !player || mgr->get_biome_data().is_null() || mgr->shutting_down.load()) return;

    if (in_flight) {
        std::lock_guard<std::mutex> lock(result->mutex);
        if (result->ready) {
            const Ref<Image> image = Image::create_from_data(PIXELS, PIXELS, false, Image::FORMAT_RGB8, result->pixels);
            if (texture.is_null()) texture = ImageTexture::create_from_image(image);
            else texture->update(image);
            centre = asked;
            seed_shown = seed_asked;
            result->ready = false;
            in_flight = false;
        }
    }
    const Vector3 p = player->get_global_position();
    const Vector2 here(p.x, p.z);
    const float slack = 0.5f * PIXELS * METRES_PER_PIXEL - VIEW_RADIUS;
    const Vector2 off = (here - centre).abs();
    if (!in_flight && (texture.is_null() || seed_shown != mgr->get_seed() || MAX(off.x, off.y) > 0.6f * slack)) _request(mgr, here);
    queue_redraw();
}

void VividMinimap::_mark(const StringName &p_group, const Color &p_color, const Vector2 &p_player) {
    const float scale = 0.5f * SIDE / VIEW_RADIUS, rim = 0.5f * SIDE - 7.0f;
    const TypedArray<Node> nodes = get_tree()->get_nodes_in_group(p_group);
    for (int i = 0; i < nodes.size(); i++) {
        const Node3D *n = Object::cast_to<Node3D>(nodes[i]);
        if (!n || !n->is_inside_tree()) continue;
        const Vector3 q = n->get_global_position();
        // Beyond the edge a mark stays on the rim and tells the direction.
        const Vector2 d = ((Vector2(q.x, q.z) - p_player) * scale).clamp(Vector2(-rim, -rim), Vector2(rim, rim));
        draw_circle(Vector2(SIDE, SIDE) * 0.5f + d, 5.0f, Color(0, 0, 0, 0.7f));
        draw_circle(Vector2(SIDE, SIDE) * 0.5f + d, 3.5f, p_color);
    }
}

void VividMinimap::_draw() {
    const Rect2 frame(Vector2(), Vector2(SIDE, SIDE));
    draw_rect(frame, Color(0.05f, 0.05f, 0.08f, 0.8f));
    const Node3D *player = is_inside_tree() ? Object::cast_to<Node3D>(get_tree()->get_first_node_in_group("player")) : nullptr;
    if (!player || texture.is_null()) return;
    const Vector3 p = player->get_global_position();
    const Vector2 here(p.x, p.z);
    const float scale = 0.5f * SIDE / VIEW_RADIUS, whole = PIXELS * METRES_PER_PIXEL;
    // The whole picture, placed so that the player is in the middle; the frame clips it.
    draw_texture_rect(texture, Rect2(Vector2(SIDE, SIDE) * 0.5f + (centre - here - Vector2(whole, whole) * 0.5f) * scale,
                                     Vector2(whole, whole) * scale), false);
    _mark("pickup", Color(1.0f, 0.85f, 0.3f), here);
    _mark("extraction", Color(0.35f, 1.0f, 0.6f), here);
    _mark("enemy", Color(1.0f, 0.3f, 0.25f), here);

    const Vector3 f3 = -player->get_global_transform().basis.get_column(2);
    Vector2 f(f3.x, f3.z);
    f = f.length_squared() > 1e-6f ? f.normalized() : Vector2(0, -1);
    const Vector2 side(-f.y, f.x), mid = Vector2(SIDE, SIDE) * 0.5f;
    PackedVector2Array arrow;
    arrow.push_back(mid + f * 9.0f);
    arrow.push_back(mid - f * 6.0f + side * 6.0f);
    arrow.push_back(mid - f * 3.0f);
    arrow.push_back(mid - f * 6.0f - side * 6.0f);
    draw_colored_polygon(arrow, Color(1, 1, 1));
    arrow.push_back(arrow[0]);
    draw_polyline(arrow, Color(0, 0, 0, 0.8f), 1.5f, true);
    draw_rect(frame, Color(0.05f, 0.05f, 0.08f), false, 3.0f);
}
