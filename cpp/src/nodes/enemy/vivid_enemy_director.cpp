#include "vivid_enemy_director.h"
#include "vivid_enemy_point.h"
#include "../terrain/vivid_terrain_manager.h"
#include "../../core/vivid_log.h"
#include "../../core/vivid_physics_layers.h"
#include "../../core/vivid_profiler.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace godot;

namespace {

constexpr int FIELD_RAYS = 60;        // per tick: 0.15 ms, a whole field takes 0.6 s
constexpr int FIELD_LIFE = 30;        // ticks before a finished field is built anew
constexpr int POINT_TICKS = 15;       // how often points are looked at
constexpr float SLEEP_MARGIN = 40.0f; // goes to sleep this much farther than it wakes
constexpr float PERSONAL_SPACE = 2.4f;
constexpr float PLAYER_FEET = 0.9f;   // the player's origin is the centre of the capsule
constexpr int64_t MARKED = std::numeric_limits<int64_t>::max();

VividTerrainManager *terrain_of(const Node *p_node) {
    return Object::cast_to<VividTerrainManager>(p_node->get_tree()->get_first_node_in_group("terrain_manager"));
}

// splitmix64: every cell of the land gets its own dice, independent of the order of visits.
uint64_t mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
float unit(uint64_t &r_state) {
    r_state = mix(r_state);
    return (float)(r_state >> 40) / (float)(1u << 24);
}

} // namespace

VividEnemyDirector::VividEnemyDirector() {}

void VividEnemyDirector::_notification(int p_what) {
    if (Engine::get_singleton()->is_editor_hint()) return;
    if (p_what == NOTIFICATION_ENTER_TREE) add_to_group("enemy_director"); // hand-placed enemies look here
}

void VividEnemyDirector::_physics_process(double delta) {
    (void)delta;
    if (Engine::get_singleton()->is_editor_hint()) return;
    VIVID_PROF_SCOPE(ENEMIES);
    const Node3D *player = Object::cast_to<Node3D>(get_tree()->get_first_node_in_group("player"));
    if (!player) return;
    const Vector3 at = player->get_global_position();
    _collect(at);
    if (tick++ % POINT_TICKS == 0) {
        const VividTerrainManager *terrain = terrain_of(this);
        if (terrain && terrain->get_seed() != world_seed) {
            reset(); // another world: other points
            world_seed = terrain->get_seed();
        }
        _add_marked_points();
        if (generate_points) _add_generated_points(at);
        _wake_points(at);
    }
    _spawn_one(at);
    _update_field(player);
}

// ========================================================================
// ENEMY-POINTS
// ========================================================================

void VividEnemyDirector::_add_marked_points() {
    const TypedArray<Node> nodes = get_tree()->get_nodes_in_group("enemy_point");
    for (int i = 0; i < nodes.size(); i++) {
        const VividEnemyPoint *node = Object::cast_to<VividEnemyPoint>(nodes[i]);
        const Key key(MARKED, (int64_t)node->get_instance_id());
        if (points.count(key)) continue;
        Point p;
        p.at = node->get_global_position();
        p.role = node->get_role();
        p.kind = node->get_kind();
        if (p.kind.is_null() && !kinds.is_empty()) p.kind = kinds[0];
        p.left = p.kind.is_valid() ? node->get_count() : 0;
        points[key] = p;
    }
}

// A square of the land has at most one point. How likely and how strong: by the relief there.
void VividEnemyDirector::_add_generated_points(const Vector3 &p_player) {
    const VividTerrainManager *terrain = terrain_of(this);
    if (!terrain || terrain->get_biome_data().is_null() || kinds.is_empty()) return;
    const int reach = (int)std::ceil(wake_distance / point_spacing);
    const int64_t cx = (int64_t)std::floor(p_player.x / point_spacing), cz = (int64_t)std::floor(p_player.z / point_spacing);
    for (int64_t z = cz - reach; z <= cz + reach; z++) {
        for (int64_t x = cx - reach; x <= cx + reach; x++) {
            const Key key(x, z);
            if (points.count(key)) continue;
            uint64_t dice = mix((uint64_t)world_seed ^ mix((uint64_t)x ^ mix((uint64_t)z)));
            Point p;
            p.at.x = ((float)x + 0.15f + 0.7f * unit(dice)) * point_spacing;
            p.at.z = ((float)z + 0.15f + 0.7f * unit(dice)) * point_spacing;
            const Dictionary land = terrain->get_biome_data()->get_terrain_info(p.at.x, p.at.z);
            const int relief = land["biome"]; // 0 plains, 1 hills, 2 mountains
            const bool canyon = String(land["region"]) == "Canyon";
            const int danger = canyon ? 2 : relief;
            static constexpr float CHANCE[] = { 0.35f, 0.6f, 0.85f };
            const vivid_hydrology::Water water = terrain->get_biome_data()->water_at(p.at.x, p.at.z);
            const bool drowned = water.here && water.level > (float)land["height"] + 0.4f; // nobody waits on the bottom of a lake
            if (unit(dice) < CHANCE[danger] && !drowned) {
                p.kind = kinds[(int)(unit(dice) * kinds.size())];
                p.left = 1 + (int)(unit(dice) * (danger + 1)) + (danger == 2 ? 1 : 0); // 1 / 1-2 / 2-4
                p.role = canyon ? VividEnemy::ROLE_AMBUSH : VividEnemy::ROLE_PATROL;
                p.at.y = terrain->ground_height(p.at.x, p.at.z);
            }
            points[key] = p; // an empty square is remembered as well
        }
    }
}

int VividEnemyDirector::_threat() const {
    int sum = 0;
    for (const auto &[key, p] : points) {
        if (p.awake + p.to_spawn > 0) sum += (p.awake + p.to_spawn) * p.kind->get_threat();
    }
    return sum;
}

void VividEnemyDirector::_wake_points(const Vector3 &p_player) {
    int threat = 0, count = 0;
    std::vector<std::pair<float, Point *>> near;
    for (auto &[key, p] : points) {
        if (p.awake + p.to_spawn > 0) {
            threat += (p.awake + p.to_spawn) * p.kind->get_threat();
            count += p.awake + p.to_spawn;
        } else if (p.left > 0) {
            const float d = p.at.distance_to(p_player);
            if (d <= wake_distance && d >= min_spawn_distance) near.push_back({ d, &p });
        }
    }
    std::sort(near.begin(), near.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &[d, p] : near) {
        const int cost = p->left * p->kind->get_threat();
        if (threat + cost > threat_budget || count + p->left > max_alive) continue;
        p->to_spawn = p->left;
        threat += cost;
        count += p->left;
    }
}

// ========================================================================
// ENEMY-POOL
// ========================================================================

// One per tick: a new node with its body costs far more than a tick of thinking.
void VividEnemyDirector::_spawn_one(const Vector3 &p_player) {
    for (auto &[key, p] : points) {
        if (p.to_spawn == 0) continue;
        if (p.at.distance_to(p_player) < min_spawn_distance) { // the player got there first
            p.to_spawn = 0;
            continue;
        }
        VividEnemy *enemy = nullptr;
        for (size_t i = 0; i < asleep.size() && !enemy; i++) {
            if (asleep[i].first != p.kind) continue;
            enemy = Object::cast_to<VividEnemy>(ObjectDB::get_instance(asleep[i].second));
            asleep.erase(asleep.begin() + i);
            i--;
        }
        if (!enemy) {
            enemy = memnew(VividEnemy);
            enemy->set_data(p.kind);
            add_child(enemy);
        }
        // Around the point, nobody inside anybody.
        const float a = (float)p.to_spawn * 2.4f;
        Vector3 at = p.at + Vector3(std::cos(a), 0.0f, std::sin(a)) * (p.left > 1 ? 2.0f : 0.0f);
        if (const VividTerrainManager *terrain = terrain_of(this)) at.y = terrain->ground_height(at.x, at.z);
        enemy->wake(at, p.role, this);
        active.push_back({ enemy->get_instance_id(), &p, at, false });
        p.to_spawn--;
        p.awake++;
        return;
    }
}

// The dead and those left behind. Also remembers where everybody is, for push_from_neighbours.
void VividEnemyDirector::_collect(const Vector3 &p_player) {
    for (size_t i = 0; i < active.size();) {
        Active &a = active[i];
        VividEnemy *enemy = Object::cast_to<VividEnemy>(ObjectDB::get_instance(a.enemy));
        const bool dead = !enemy || enemy->get_hp() <= 0.0f;
        if (dead && !a.counted) {
            a.counted = true;
            a.point->left--;
            a.point->awake--;
        }
        if (enemy) a.at = enemy->get_global_position();
        const bool left_behind = !dead && a.at.distance_to(p_player) > wake_distance + SLEEP_MARGIN &&
                a.point->at.distance_to(p_player) > wake_distance;
        if ((dead && (!enemy || enemy->is_death_over())) || left_behind) {
            if (left_behind) a.point->awake--; // it will be at its point again
            if (enemy) {
                enemy->sleep();
                asleep.push_back({ a.point->kind, a.enemy });
            }
            active[i] = active.back();
            active.pop_back();
            continue;
        }
        i++;
    }
}

void VividEnemyDirector::reset() {
    for (const Active &a : active) {
        if (VividEnemy *enemy = Object::cast_to<VividEnemy>(ObjectDB::get_instance(a.enemy))) {
            enemy->sleep();
            asleep.push_back({ a.point->kind, a.enemy });
        }
    }
    active.clear();
    attackers.clear();
    points.clear();
}

int VividEnemyDirector::get_alive() const {
    return (int)std::count_if(active.begin(), active.end(), [](const Active &a) { return !a.counted; });
}

Array VividEnemyDirector::describe_points() const {
    Array out;
    for (const auto &[key, p] : points) {
        if (p.kind.is_null()) continue; // an empty square
        Dictionary d;
        d["at"] = p.at;
        d["role"] = p.role;
        d["left"] = p.left;
        d["awake"] = p.awake;
        out.push_back(d);
    }
    return out;
}

// ========================================================================
// ENEMY-TURNS, neighbours
// ========================================================================

// Whoever stopped attacking (hit, died, went to sleep) has given its turn back by that alone.
int VividEnemyDirector::_busy_attackers() {
    attackers.erase(std::remove_if(attackers.begin(), attackers.end(), [](uint64_t p_id) {
        const VividEnemy *e = Object::cast_to<VividEnemy>(ObjectDB::get_instance(p_id));
        return !e || !e->is_attacking();
    }), attackers.end());
    return (int)attackers.size();
}

// The caller enters TELEGRAPH right after a yes.
bool VividEnemyDirector::take_attack_turn(const VividEnemy *p_enemy) {
    if (_busy_attackers() >= max_attackers) return false;
    attackers.push_back(p_enemy->get_instance_id());
    return true;
}

void VividEnemyDirector::alarm(const VividEnemy *p_enemy) {
    const uint64_t id = p_enemy->get_instance_id();
    const auto self = std::find_if(active.begin(), active.end(), [id](const Active &a) { return a.enemy == id; });
    if (self == active.end()) return;
    for (const Active &a : active) {
        if (a.point != self->point || a.enemy == id) continue;
        if (VividEnemy *mate = Object::cast_to<VividEnemy>(ObjectDB::get_instance(a.enemy))) mate->notice();
    }
}

Vector3 VividEnemyDirector::push_from_neighbours(const VividEnemy *p_enemy) const {
    const Vector3 at = p_enemy->get_global_position();
    const uint64_t self = p_enemy->get_instance_id();
    Vector3 push;
    for (const Active &a : active) {
        if (a.enemy == self || a.counted) continue;
        const Vector3 d = at - a.at;
        const float far = d.length();
        if (far < PERSONAL_SPACE && far > 0.01f) push += d / far * (1.0f - far / PERSONAL_SPACE) * 1.5f;
    }
    return push;
}

// ========================================================================
// ENEMY-PATH
// ========================================================================

bool VividEnemyDirector::_ray(const Vector3 &p_from, const Vector3 &p_to, Vector3 &r_at, Vector3 &r_normal) {
    query->set_from(p_from);
    query->set_to(p_to);
    const Dictionary hit = get_world_3d()->get_direct_space_state()->intersect_ray(query);
    if (hit.is_empty()) return false;
    r_at = hit["position"];
    r_normal = hit["normal"]; // zero when the ray starts inside a shape
    return true;
}

bool VividEnemyDirector::way_to_player(const Vector3 &p_from, Vector3 &r_way) {
    field_wanted = 2 * FIELD_LIFE;
    return field.direction_at(p_from, r_way);
}

void VividEnemyDirector::_update_field(const Node3D *p_player) {
    field_age++;
    if (field_wanted > 0) field_wanted--;
    if (!field.building()) {
        if (field_wanted == 0 || (field.ready() && field_age < FIELD_LIFE)) return;
        if (query.is_null()) {
            query.instantiate();
            query->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::BARRIER | vivid_layers::DEBRIS);
            query->set_hit_from_inside(true); // a cell inside a rock must not find the floor under it
        }
        const Vector3 up = p_player->get_global_transform().basis.get_column(1).normalized();
        const Vector3 at = p_player->get_global_position();
        Vector3 ground, normal;
        if (!_ray(at, at - up * 12.0f, ground, normal)) ground = at - up * PLAYER_FEET; // it may be jumping
        world.floor = [this, up](const Vector3 &p_from, float p_depth, Vector3 &r_ground) {
            Vector3 n;
            return _ray(p_from, p_from - up * p_depth, r_ground, n) && n.dot(up) > vivid_enemy_path::WALK_COS;
        };
        world.open = [this, up](const Vector3 &p_from, const Vector3 &p_to) {
            Vector3 hit, n;
            return !_ray(p_from, p_to, hit, n) || n.dot(up) > vivid_enemy_path::WALK_COS;
        };
        field.begin(ground, up);
    }
    if (field.step(world, FIELD_RAYS)) field_age = 0;
}

// ========================================================================

void VividEnemyDirector::_bind_methods() {
    ClassDB::bind_method(D_METHOD("reset"), &VividEnemyDirector::reset);
    ClassDB::bind_method(D_METHOD("get_alive"), &VividEnemyDirector::get_alive);
    ClassDB::bind_method(D_METHOD("get_threat"), &VividEnemyDirector::get_threat);
    ClassDB::bind_method(D_METHOD("get_attackers"), &VividEnemyDirector::get_attackers);
    ClassDB::bind_method(D_METHOD("get_pool_size"), &VividEnemyDirector::get_pool_size);
    ClassDB::bind_method(D_METHOD("describe_points"), &VividEnemyDirector::describe_points);

    ClassDB::bind_method(D_METHOD("set_kinds", "p_v"), &VividEnemyDirector::set_kinds);
    ClassDB::bind_method(D_METHOD("get_kinds"), &VividEnemyDirector::get_kinds);
    ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "kinds", PROPERTY_HINT_ARRAY_TYPE, "VividEnemyData"), "set_kinds", "get_kinds");
    ClassDB::bind_method(D_METHOD("set_threat_budget", "p_v"), &VividEnemyDirector::set_threat_budget);
    ClassDB::bind_method(D_METHOD("get_threat_budget"), &VividEnemyDirector::get_threat_budget);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "threat_budget", PROPERTY_HINT_RANGE, "0,200,1"), "set_threat_budget", "get_threat_budget");
    ClassDB::bind_method(D_METHOD("set_max_alive", "p_v"), &VividEnemyDirector::set_max_alive);
    ClassDB::bind_method(D_METHOD("get_max_alive"), &VividEnemyDirector::get_max_alive);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "max_alive", PROPERTY_HINT_RANGE, "0,100,1"), "set_max_alive", "get_max_alive");
    ClassDB::bind_method(D_METHOD("set_max_attackers", "p_v"), &VividEnemyDirector::set_max_attackers);
    ClassDB::bind_method(D_METHOD("get_max_attackers"), &VividEnemyDirector::get_max_attackers);
    ADD_PROPERTY(PropertyInfo(Variant::INT, "max_attackers", PROPERTY_HINT_RANGE, "1,20,1"), "set_max_attackers", "get_max_attackers");
    ClassDB::bind_method(D_METHOD("set_wake_distance", "p_v"), &VividEnemyDirector::set_wake_distance);
    ClassDB::bind_method(D_METHOD("get_wake_distance"), &VividEnemyDirector::get_wake_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "wake_distance", PROPERTY_HINT_RANGE, "1,400,1,suffix:m"), "set_wake_distance", "get_wake_distance");
    ClassDB::bind_method(D_METHOD("set_min_spawn_distance", "p_v"), &VividEnemyDirector::set_min_spawn_distance);
    ClassDB::bind_method(D_METHOD("get_min_spawn_distance"), &VividEnemyDirector::get_min_spawn_distance);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "min_spawn_distance", PROPERTY_HINT_RANGE, "0,200,1,suffix:m"), "set_min_spawn_distance", "get_min_spawn_distance");
    ClassDB::bind_method(D_METHOD("set_generate_points", "p_v"), &VividEnemyDirector::set_generate_points);
    ClassDB::bind_method(D_METHOD("get_generate_points"), &VividEnemyDirector::get_generate_points);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "generate_points"), "set_generate_points", "get_generate_points");
    ClassDB::bind_method(D_METHOD("set_point_spacing", "p_v"), &VividEnemyDirector::set_point_spacing);
    ClassDB::bind_method(D_METHOD("get_point_spacing"), &VividEnemyDirector::get_point_spacing);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "point_spacing", PROPERTY_HINT_RANGE, "16,512,1,suffix:m"), "set_point_spacing", "get_point_spacing");
}
