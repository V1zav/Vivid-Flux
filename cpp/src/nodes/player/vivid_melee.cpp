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

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace godot;

namespace {

// Every move; the ones without a clip of their own borrow the picture, the way and the pace of another (LENT):
// what is seen still is what hits, only the numbers are theirs. A clip in the .tres makes the loan void.
const struct { const char *name, *lent; } MOVES[] = {
    { "01_jab", nullptr }, { "02_power_straight", nullptr }, { "03_lunge", "02_power_straight" }, { "04_uppercut", nullptr },
    { "05_hook", nullptr }, { "06_elbow", nullptr }, { "07_push_kick", nullptr }, { "08_axe_kick", "11_roundhouse" },
    { "09_knee", nullptr }, { "10_sweep", "11_roundhouse" }, { "11_roundhouse", nullptr }, { "12_spinning_kick", nullptr },
    { "13_shove", nullptr }, { "19_backfist", nullptr }, { "20_back_kick", nullptr } };
constexpr float HOLD_AFTER = 0.18f;      // s: a tap is over by then, a guess
constexpr float HEAVY_LOAD = 0.20f;      // s the heavy one gathers beyond its wind-up, a guess
constexpr float CHAINS_FROM = 0.5f;      // of the recovery: from here the next blow may begin, a guess
constexpr float FASTEST = 12.0f;         // m/s of her own that count in a blow: the dodge goes at 22, which no body does
constexpr float COASTS = 10.0f;          // 1/s: how fast the speed of a dodge is lost after it (VividPlayer)
constexpr float PATH_RATE = 60.0f;       // points of a limb_path a second
constexpr uint32_t SOLID = vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS;
constexpr float SKIN = 800.0f;           // N a hide holds (COMBAT 7)
// She turns the blow to whoever stands ahead of her: so far aside, so far away beyond the reach.
constexpr float AIDED_COS = 0.7f;        // 45 degrees
constexpr float AIDED_BEYOND = 0.8f;
constexpr float AIDED_ABOVE = 0.5f;      // of the radius: she aims at the upper half of what she hits
constexpr float STANDS_BELOW = 3.0f;     // m/s: a key of direction pressed a tenth of a second before the blow is not a run yet
constexpr float TOUCH_DEPTH = 0.08f;     // a step ends where the limb goes this deep into the target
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

Ref<VividMove> load_move(const char *p_name) {
    return ResourceLoader::get_singleton()->load(String("res://resources/moves/") + p_name + ".tres");
}

VividEnemy *enemy_of(Object *p_hit) { // a hitbox hangs somewhere below its enemy
    Node *n = Object::cast_to<Node>(p_hit);
    for (int i = 0; n && i < 6; i++, n = n->get_parent())
        if (VividEnemy *e = Object::cast_to<VividEnemy>(n)) return e;
    return nullptr;
}

} // namespace

void VividMelee::setup() {
    for (const auto &one : MOVES) {
        Ref<VividMove> m = load_move(one.name);
        if (m.is_valid() && m->get_limb_path().is_null() && one.lent) {
            const Ref<VividMove> of = load_move(one.lent);
            m = m->duplicate(); // the resource is shared with whoever else loads it
            m->set_clip(of->get_clip());
            m->set_windup_time(of->get_windup_time());
            m->set_strike_time(of->get_strike_time());
            m->set_recovery_time(of->get_recovery_time());
            m->set_limb_path(of->get_limb_path());
            m->set_limb_radius(of->get_limb_radius());
            m->set_plants(of->get_plants());
        }
        if (m.is_valid() && m->get_limb_path().is_valid() && m->get_limb_path()->get_point_count() >= 2) moves.push_back(m);
        else VIVID_ERR("[MELEE] no move or no path of the limb: ", one.name);
    }
    swept.instantiate();
    swing = make_sound(body, "SwingSound", vivid_strike_sound::SWING);
    blow = make_sound(body, "BlowSound", vivid_strike_sound::BLOW);
    push = make_sound(body, "PushSound", vivid_strike_sound::PUSH);
    parry = make_sound(body, "ParrySound", vivid_strike_sound::PARRY);
}

int VividMelee::leading(int p_position) {
    // After a spin or a met blow nothing else matters; then what the moves of COMBAT 4 name first.
    for (const int one : { VividMove::TURNED, VividMove::GUARD, VividMove::CROUCH, VividMove::TWIST, VividMove::SPRING, VividMove::RUSH })
        if (p_position & one) return one == VividMove::TWIST ? p_position & (VividMove::TWIST | VividMove::LEFT_WOUND) : one;
    return 0;
}

Ref<VividMove> VividMelee::choose(const std::vector<Ref<VividMove>> &p_moves, const Press &p_press) {
    const int in = leading(p_press.position);
    const bool plain = p_press.direction == VividMove::ANY_WAY;
    Ref<VividMove> best;
    int fits = 0;
    for (const Ref<VividMove> &m : p_moves) {
        if (m->get_action() != p_press.action || m->get_hold() != p_press.hold) continue;
        if (m->get_from() && !(m->get_from() & in)) continue;
        const bool chord = !m->get_chord().is_empty();
        if (chord && std::find(p_press.with.begin(), p_press.with.end(), m->get_chord()) == p_press.with.end()) continue;
        // A direction asks for its own move. Without one the position chooses, but only among the light ones.
        int fit = 0;
        if (m->get_direction() == p_press.direction) fit = plain && m->get_from() ? 4 : plain ? 1 : 5;
        else if (m->get_direction() == VividMove::ANY_WAY) fit = m->get_from() || p_press.hold ? 0 : 1;
        if (plain && !p_press.hold && (m->get_opens() & in)) fit = 3;
        if (fit == 0) continue;
        if (chord) fit += 10;
        if (fit > fits) { fits = fit; best = m; }
    }
    return best;
}

bool VividMelee::start(const Press &p_press, bool p_held, const Vector3 &p_sole, const Vector3 &p_up) {
    if (phase == ACTIVE || (phase == STARTUP && move->get_action() == p_press.action)) return false; // the input buffer queues it
    if (phase == RECOVERY && time < move->get_windup_time() + move->get_strike_time() + CHAINS_FROM * move->get_recovery_time()) return false;
    Press press = p_press;
    press.position = get_position();
    press.hold = false;
    const Ref<VividMove> best = choose(moves, press);
    if (best.is_null()) return false;
    press.hold = true;
    heavy = choose(moves, press);
    held = p_held;
    loaded = waits = false;
    since = 0.0f;
    hits.clear();
    stopped = false;
    const Vector3 v = body.get_velocity();
    rooted = burst <= 0.0f && body.is_on_floor() && (v - p_up * v.dot(p_up)).length() < STANDS_BELOW;
    phase = STARTUP;
    _take(best);
    _aim(p_sole, p_up);
    return true;
}

void VividMelee::_take(const Ref<VividMove> &p_move) {
    if (move.is_null() || !loaded || move->get_clip() != p_move->get_clip()) time = 0.0f;
    move = p_move;
    path.clear();
    for (int i = 0; i < move->get_limb_path()->get_point_count(); i++) path.push_back(move->get_limb_path()->get_point_position(i));
}

// The button is still down: the wind-up that runs becomes the one of the heavy move.
void VividMelee::_load() {
    loaded = true;
    const StringName shown = move->get_clip();
    _take(heavy);
    body.emit_signal("strike_loaded", move);
    if (move->get_clip() != shown) body.emit_signal("strike_started", move);
}

// Where her own speed takes her, level: a dodge goes at full speed to its end and then coasts to a stop.
Vector3 VividMelee::_goes_in(float p_seconds, const Vector3 &p_up) const {
    const Vector3 runs = body.get_velocity() - p_up * body.get_velocity().dot(p_up);
    if (burst <= 0.0f && runs.length() <= FASTEST) return runs * p_seconds;
    const float full = MIN(burst, p_seconds);
    return runs * (full + (1.0f - std::exp(-COASTS * (p_seconds - full))) / COASTS);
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
    const Vector3 sole = p_sole + ((move->get_plants() || rooted) && burst <= 0.0f ? Vector3() : _goes_in(MAX(0.0f, move->get_windup_time() - time) + move->get_strike_time(), p_up));
    const Vector3 from = sole + p_up * path[touch].y;
    float best = 0.0f, high = 0.0f, gap = far;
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
        gap = away;
        high = to.dot(p_up) + radius * AIDED_ABOVE;
        if (level.length() > 0.3f) way = level.normalized();
    }
    // She steps no farther than to the touch: a full step takes her into whoever stands close, and the blow passes over. A shove walks on.
    if (time == 0.0f) step = move->is_shove() ? move->get_step_distance() : CLAMP(gap + path[touch].z + TOUCH_DEPTH, 0.0f, move->get_step_distance());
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

bool VividMelee::holds_feet() const {
    if (phase == IDLE) return false;
    // The feet are free again when the next blow may come.
    return move->get_plants() || (rooted && time < move->get_windup_time() + move->get_strike_time() + CHAINS_FROM * move->get_recovery_time());
}

float VividMelee::step_speed() const {
    return phase == IDLE || waits ? 0.0f : vivid_strike::step_speed(step, move->get_step_time(), time);
}

Vector3 VividMelee::take_recoil() {
    const Vector3 r = recoil;
    recoil = Vector3();
    return r;
}

void VividMelee::update(double delta, const Vector3 &p_sole, const Vector3 &p_up, bool p_held, float p_burst) {
    burst = p_burst;
    if (phase == IDLE) {
        position_left -= (float)delta;
        return;
    }
    time += (float)delta;
    since += (float)delta;
    waits = false;
    if (phase == STARTUP) {
        held = held && p_held;
        const bool may_grow = held && !loaded && heavy.is_valid();
        if (may_grow && since >= HOLD_AFTER) _load();
        _aim(p_sole, p_up); // neither the target nor she stands still: a dodge only gets up speed after the press
        waits = time >= move->get_windup_time() && (loaded ? since < move->get_windup_time() + HEAVY_LOAD : may_grow);
        if (waits) time = move->get_windup_time();
    }
    const float sets_off = move->get_windup_time(), lasts = ((float)path.size() - 1.0f) / PATH_RATE;
    if (phase == STARTUP && time >= sets_off && !waits) {
        phase = ACTIVE;
        limb = _limb_at(0.0f, p_sole, p_up);
        _sound(swing, limb, move->is_shove() ? -16.0f : -14.0f + 1.2f * (move->get_speed() - 7.0f), move->is_shove() ? 0.7f : move->get_speed() / 9.0f);
    }
    if (phase == ACTIVE) {
        const Vector3 to = _limb_at(time - sets_off, p_sole, p_up);
        if (!stopped) _sweep(to, p_up);
        limb = to;
        if (time >= sets_off + lasts) {
            phase = RECOVERY;
            leave_in(move->get_gives());
        }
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
        const Contact c = collide(move->get_mass(), closing_speed(move->get_speed(), MIN(FASTEST, (float)body.get_velocity().dot(dir)), p_enemy->get_velocity().dot(dir)),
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

// Parried it is a slap of the hand, caught on the arms a dull push.
void VividMelee::sound_of_guard(bool p_parried, const Vector3 &p_at, float p_impulse) {
    const float loud = CLAMP(20.0f * std::log10(MAX(p_impulse, 1.0f) / 150.0f), -12.0f, 3.0f);
    _sound(p_parried ? parry : push, p_at, loud, 1.0f);
}

void VividMelee::_sound(AudioStreamPlayer3D *p_player, const Vector3 &p_at, float p_loud_db, float p_pitch) {
    if (!p_player) return;
    p_player->set_global_position(p_at);
    p_player->set_volume_db(p_loud_db);
    p_player->set_pitch_scale(p_pitch);
    p_player->play();
}
