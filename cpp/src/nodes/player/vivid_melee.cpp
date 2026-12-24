#include "vivid_melee.h"
#include "../../core/vivid_audio.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../combat/vivid_strike.h"
#include "../combat/vivid_strike_sound.h"
#include "../enemy/vivid_enemy.h"

#include <godot_cpp/classes/audio_stream_player3d.hpp>
#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/physics_shape_query_parameters3d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>

#include <cmath>
#include <cstring>

using namespace godot;

namespace {

// The moves her body can show so far.
const char *const MOVES[] = { "01_jab", "05_hook", "11_roundhouse", "13_shove" };
constexpr float PATH_RATE = 60.0f;       // points of a limb_path a second
constexpr uint32_t SOLID = vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS;
constexpr float SKIN = 800.0f;           // N a hide holds (COMBAT 7)
// She turns the blow to whoever stands ahead of her: so far aside, so far away beyond the reach.
constexpr float AIDED_COS = 0.7f;        // 45 degrees
constexpr float AIDED_BEYOND = 0.8f;
constexpr float AIDED_ABOVE = 0.5f;      // of the radius: she aims at the upper half of what she hits
// Until scars replace hp (COMBAT_PLAN, stage 4): a jab takes the 12 it always took, the rest grow slower than their crack.
constexpr float JAB_HP = 12.0f, JAB_CRACK = 18.3f, CRACK_POWER = 0.4f;

AudioStreamPlayer3D *make_sound(Node3D &p_body, const char *p_name, const vivid_strike_sound::Kind &p_kind) {
    const std::vector<int16_t> wave = vivid_strike_sound::bake(p_kind);
    PackedByteArray bytes;
    bytes.resize((int64_t)(wave.size() * sizeof(int16_t)));
    memcpy(bytes.ptrw(), wave.data(), wave.size() * sizeof(int16_t));
    Ref<AudioStreamWAV> stream;
    stream.instantiate();
    stream->set_format(AudioStreamWAV::FORMAT_16_BITS);
    stream->set_mix_rate(vivid_strike_sound::RATE);
    stream->set_data(bytes);
    AudioStreamPlayer3D *player = memnew(AudioStreamPlayer3D);
    player->set_name(p_name);
    player->set_stream(stream);
    player->set_bus(vivid_audio::EFFECTS);
    player->set_unit_size(6.0f);
    player->set_max_polyphony(4);
    p_body.add_child(player);
    return player;
}

VividEnemy *enemy_of(Object *p_hit) { // a hitbox hangs somewhere below its enemy
    Node *n = Object::cast_to<Node>(p_hit);
    for (int i = 0; n && i < 6; i++, n = n->get_parent())
        if (VividEnemy *e = Object::cast_to<VividEnemy>(n)) return e;
    return nullptr;
}

} // namespace

void VividMelee::setup() {
    for (const char *name : MOVES) {
        const Ref<VividMove> m = ResourceLoader::get_singleton()->load(String("res://resources/moves/") + name + ".tres");
        if (m.is_valid() && m->get_limb_path().is_valid()) moves.push_back(m);
        else VIVID_ERR("[MELEE] no move or no path of the limb: ", name);
    }
    swept.instantiate();
    swing = make_sound(body, "SwingSound", vivid_strike_sound::SWING);
    blow = make_sound(body, "BlowSound", vivid_strike_sound::BLOW);
    push = make_sound(body, "PushSound", vivid_strike_sound::PUSH);
}

bool VividMelee::start(const StringName &p_action, int p_direction, const Vector3 &p_sole, const Vector3 &p_up) {
    if (phase != IDLE) return false; // no cancels for now; the input buffer queues it
    // The one made for this direction, else the plain one, else whatever this button has.
    Ref<VividMove> best;
    int fits = -1;
    for (const Ref<VividMove> &m : moves) {
        if (m->get_action() != p_action) continue;
        const int fit = m->get_direction() == p_direction ? 2 : m->get_direction() == VividMove::ANY_WAY ? 1 : 0;
        if (fit > fits) { fits = fit; best = m; }
    }
    if (best.is_null()) return false;
    move = best;
    path.clear();
    for (int i = 0; i < move->get_limb_path()->get_point_count(); i++) path.push_back(move->get_limb_path()->get_point_position(i));
    if (path.size() < 2) return false;
    phase = STARTUP;
    time = 0.0f;
    stopped = false;
    hits.clear();
    _aim(p_sole, p_up);
    return true;
}

// The blow goes where she looks, or to an enemy that stands about there; down to it if it is low.
void VividMelee::_aim(const Vector3 &p_sole, const Vector3 &p_up) {
    const Vector3 looks = -body.get_global_transform().basis.get_column(2);
    const Vector3 ahead = (looks - p_up * looks.dot(p_up)).normalized();
    way = ahead;
    bend = 0.0f;
    float reach = 0.0f;
    for (const Vector3 &p : path) reach = MAX(reach, -p.z);
    const float far = reach + move->get_step_distance() + AIDED_BEYOND;
    const int touch = MIN((int)path.size() - 1, (int)std::lround(move->get_strike_time() * PATH_RATE));
    // On the run she is nearer by the time of the touch.
    const Vector3 runs = body.get_velocity() - p_up * body.get_velocity().dot(p_up);
    const Vector3 sole = p_sole + (move->get_plants() ? Vector3() : runs * (move->get_windup_time() + move->get_strike_time()));
    const Vector3 from = sole + p_up * path[touch].y;
    float best = 0.0f, high = 0.0f;
    const TypedArray<Node> enemies = body.get_tree()->get_nodes_in_group("enemy");
    for (int i = 0; i < enemies.size(); i++) {
        const VividEnemy *e = Object::cast_to<VividEnemy>(enemies[i]);
        if (!e || e->get_global_position().distance_to(sole) > far + 3.0f) continue;
        float radius;
        const Vector3 to = e->aim_point(from, radius) - sole, level = to - p_up * to.dot(p_up);
        const float away = level.length() - radius;
        if (away > far) continue;
        const float aligned = level.length() < 0.3f ? 1.0f : level.normalized().dot(ahead);
        if (aligned < AIDED_COS) continue;
        const float score = aligned / (1.0f + MAX(0.0f, away));
        if (score <= best) continue;
        best = score;
        high = to.dot(p_up) + radius * AIDED_ABOVE;
        if (level.length() > 0.3f) way = level.normalized();
    }
    if (best > 0.0f && path[touch].y > vivid_strike::WAIST) // a leg goes where its clip goes
        bend = vivid_strike::bend_to(-path[touch].z, path[touch].y - vivid_strike::WAIST, high - vivid_strike::WAIST);
}

Vector3 VividMelee::_limb_at(float p_time, const Vector3 &p_sole, const Vector3 &p_up) const {
    const float at = CLAMP(p_time * PATH_RATE, 0.0f, (float)path.size() - 1.0f);
    const int i = MIN((int)at, (int)path.size() - 2);
    const Vector3 waist(0.0f, vivid_strike::WAIST, 0.0f);
    const Vector3 p = waist + (path[i].lerp(path[i + 1], at - (float)i) - waist).rotated(Vector3(1, 0, 0), -bend);
    return p_sole + way.cross(p_up) * p.x + p_up * p.y - way * p.z;
}

float VividMelee::step_speed() const {
    return phase == IDLE ? 0.0f : vivid_strike::step_speed(move->get_step_distance(), move->get_step_time(), time);
}

Vector3 VividMelee::take_recoil() {
    const Vector3 r = recoil;
    recoil = Vector3();
    return r;
}

void VividMelee::update(double delta, const Vector3 &p_sole, const Vector3 &p_up) {
    if (phase == IDLE) return;
    time += (float)delta;
    const float sets_off = move->get_windup_time(), lasts = ((float)path.size() - 1.0f) / PATH_RATE;
    if (phase == STARTUP && time >= sets_off) {
        phase = ACTIVE;
        limb = _limb_at(0.0f, p_sole, p_up);
        _sound(swing, limb, move->is_shove() ? -16.0f : -14.0f + 1.2f * (move->get_speed() - 7.0f), move->is_shove() ? 0.7f : move->get_speed() / 9.0f);
    }
    if (phase == ACTIVE) {
        const Vector3 to = _limb_at(time - sets_off, p_sole, p_up);
        if (!stopped) _sweep(to, p_up);
        limb = to;
        if (time >= sets_off + lasts) phase = RECOVERY;
    }
    if (phase == RECOVERY && time >= sets_off + move->get_strike_time() + move->get_recovery_time()) phase = IDLE;
}

// The way of the limb in this tick, as thick as the limb is.
void VividMelee::_sweep(const Vector3 &p_to, const Vector3 &p_up) {
    PhysicsDirectSpaceState3D *space = body.get_world_3d()->get_direct_space_state();
    Vector3 to = p_to;
    const Dictionary wall = space->intersect_ray(PhysicsRayQueryParameters3D::create(limb, to, SOLID));
    if (!wall.is_empty()) {
        to = wall["position"];
        stopped = true;
    }
    const Vector3 along = to - limb;
    const float length = along.length(), radius = move->get_limb_radius();
    swept->set_radius(radius);
    swept->set_height(length + 2.0f * radius);
    Transform3D at(Basis(), limb + along * 0.5f);
    if (length > 1e-4f) at.basis = Basis(Quaternion(Vector3(0, 1, 0), along / length));
    Ref<PhysicsShapeQueryParameters3D> query;
    query.instantiate();
    query->set_shape(swept);
    query->set_transform(at);
    query->set_collision_mask(vivid_layers::HITBOX | vivid_layers::ENEMY);
    query->set_collide_with_areas(true);
    const TypedArray<Dictionary> found = space->intersect_shape(query, 16);
    for (int i = 0; i < found.size(); i++) {
        const Dictionary one = found[i];
        Object *hit = one["collider"]; // Variant -> Object*
        VividEnemy *enemy = enemy_of(hit);
        if (!enemy || !enemy->can_be_struck() || (hit == enemy && enemy->has_hitbox())) continue; // its own shape is finer than the capsule it walks in
        if (!hits.insert(enemy->get_instance_id()).second) continue;
        _strike(enemy, to, length > 1e-4f ? along / length : way, p_up);
    }
    if (stopped && hits.empty()) {
        _sound(blow, to, -8.0f, 1.25f);
        body.emit_signal("strike_landed", move, to, Vector3(), 0);
    }
}

void VividMelee::_strike(VividEnemy *p_enemy, const Vector3 &p_at, const Vector3 &p_along, const Vector3 &p_up) {
    using namespace vivid_strike;
    const Vector3 level = p_along - p_up * p_along.dot(p_up);
    const Vector3 dir = move->is_shove() || level.length() < 0.2f ? way : level.normalized();
    float impulse = 0.0f, hurt = 0.0f;
    if (move->is_shove()) {
        impulse = shove(move->get_push_force(), move->get_contact_time(), p_enemy->brace_against(body.get_global_position()),
                        p_enemy->get_mass(), p_enemy->get_gravity().length());
    } else {
        const Contact c = collide(move->get_mass(), closing_speed(move->get_speed(), body.get_velocity().dot(dir), p_enemy->get_velocity().dot(dir)),
                                  move->get_contact_time(), p_enemy->get_mass());
        impulse = c.impulse;
        const float cracked = crack(c, SKIN);
        hurt = cracked > 0.0f ? JAB_HP * std::pow(cracked / JAB_CRACK, CRACK_POWER) : 0.0f;
    }
    recoil -= dir * impulse;
    const int stands = p_enemy->take_strike(dir * impulse, move->is_shove() ? move->get_contact_time() : 0.0f, hurt, &body);
    // Twice the push is 6 dB; the heavier the limb, the lower the knock.
    const float loud = CLAMP(20.0f * std::log10(MAX(impulse, 1.0f) / 50.0f), -14.0f, 4.0f);
    _sound(move->is_shove() ? push : blow, p_at, loud, move->is_shove() ? 1.0f : CLAMP(std::pow(2.0f / move->get_mass(), 0.35f) * 1.15f, 0.6f, 1.3f));
    body.emit_signal("strike_landed", move, p_at, dir * impulse, stands);
    VIVID_LOG("[MELEE] ", move->get_display_name(), ": ", impulse, " N*s, ", stands == STANDS ? "stands" : stands == STEPS ? "steps" : "falls");
}

void VividMelee::_sound(AudioStreamPlayer3D *p_player, const Vector3 &p_at, float p_loud_db, float p_pitch) {
    if (!p_player) return;
    p_player->set_global_position(p_at);
    p_player->set_volume_db(p_loud_db);
    p_player->set_pitch_scale(p_pitch);
    p_player->play();
}
