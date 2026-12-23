#ifndef VIVID_ENEMY_DIRECTOR_H
#define VIVID_ENEMY_DIRECTOR_H

#include "vivid_enemy.h"
#include "vivid_enemy_path.h"

#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace godot {

// VividEnemyDirector — one per level: whatever needs a view of all enemies at once.
//   ENEMY-POINTS  enemies live at points: VividEnemyPoint nodes and, with generate_points, points
//                 derived from the world seed (the same world always has the same ones; mountains
//                 and canyons are more dangerous than plains). A point wakes when the player comes
//                 near and its threat still fits into threat_budget and max_alive. The dead stay
//                 dead until the level is loaded again.
//   ENEMY-POOL    enemies that die or are left behind go to sleep and are used again.
//   ENEMY-TURNS   at most max_attackers telegraph or lunge at the same time, the rest circle.
//   ENEMY-PATH    one field of ways around the player, built only while somebody asks for it.
class VividEnemyDirector : public Node3D {
    GDCLASS(VividEnemyDirector, Node3D)

    TypedArray<VividEnemyData> kinds; // of the generated points; [0] also for points without a kind
    int threat_budget = 8;            // sum of VividEnemyData.threat awake at once
    int max_alive = 12;
    int max_attackers = 2;
    float wake_distance = 90.0f;
    float min_spawn_distance = 25.0f; // never pops up closer to the player than this
    bool generate_points = true;
    float point_spacing = 64.0f;      // one place for a point per square of this size

    struct Point {
        Vector3 at;
        int role = 0;
        Ref<VividEnemyData> kind;
        int left = 0;       // still alive, awake or not
        int to_spawn = 0;   // woken, not in the world yet: one enemy per tick
        int awake = 0;
    };
    using Key = std::pair<int64_t, int64_t>; // (cell x, cell z), or (INT64_MAX, id of the node)
    std::map<Key, Point> points; // nodes of a map stay in place: Active points into it
    struct Active {
        uint64_t enemy;
        Point *point;
        Vector3 at;
        bool counted; // its death has been taken from the point
    };
    std::vector<Active> active;
    std::vector<std::pair<Ref<VividEnemyData>, uint64_t>> asleep; // free nodes by kind
    int world_seed = 0;
    int tick = 0;

    vivid_enemy_path::PathField field;
    vivid_enemy_path::World world;
    Ref<PhysicsRayQueryParameters3D> query;
    int field_wanted = 0; // ticks during which somebody still needs a way
    int field_age = 0;

    std::vector<uint64_t> attackers;

    bool _ray(const Vector3 &p_from, const Vector3 &p_to, Vector3 &r_at, Vector3 &r_normal);
    void _add_marked_points();
    void _add_generated_points(const Vector3 &p_player);
    void _wake_points(const Vector3 &p_player);
    void _spawn_one(const Vector3 &p_player);
    void _collect(const Vector3 &p_player);
    void _update_field(const Node3D *p_player);
    int _threat() const;
    int _busy_attackers();

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    VividEnemyDirector();

    void _physics_process(double delta) override;

    // For VividEnemy.
    bool has_attack_turn() { return _busy_attackers() < max_attackers; }
    bool take_attack_turn(const VividEnemy *p_enemy);
    bool way_to_player(const Vector3 &p_from, Vector3 &r_way); // keeps r_way when there is none
    void alarm(const VividEnemy *p_enemy); // everybody from the same point notices the player too
    Vector3 push_from_neighbours(const VividEnemy *p_enemy) const;

    // All enemies to sleep, all points as on the first day.
    void reset();
    int get_alive() const;
    int get_threat() const { return _threat(); }
    int get_attackers() { return _busy_attackers(); }
    int get_pool_size() const { return (int)asleep.size(); }
    // Known points: [{at, role, left, awake}], for tests and debugging.
    Array describe_points() const;

    void set_kinds(const TypedArray<VividEnemyData> &p_v) { kinds = p_v; }
    TypedArray<VividEnemyData> get_kinds() const { return kinds; }
    void set_threat_budget(int p_v) { threat_budget = p_v < 0 ? 0 : p_v; }
    int get_threat_budget() const { return threat_budget; }
    void set_max_alive(int p_v) { max_alive = p_v < 0 ? 0 : p_v; }
    int get_max_alive() const { return max_alive; }
    void set_max_attackers(int p_v) { max_attackers = p_v < 1 ? 1 : p_v; }
    int get_max_attackers() const { return max_attackers; }
    void set_wake_distance(float p_v) { wake_distance = p_v < 1.0f ? 1.0f : p_v; }
    float get_wake_distance() const { return wake_distance; }
    void set_min_spawn_distance(float p_v) { min_spawn_distance = p_v < 0.0f ? 0.0f : p_v; }
    float get_min_spawn_distance() const { return min_spawn_distance; }
    void set_generate_points(bool p_v) { generate_points = p_v; }
    bool get_generate_points() const { return generate_points; }
    void set_point_spacing(float p_v) { point_spacing = p_v < 16.0f ? 16.0f : p_v; }
    float get_point_spacing() const { return point_spacing; }
};

} // namespace godot

#endif // VIVID_ENEMY_DIRECTOR_H
