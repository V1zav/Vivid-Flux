#ifndef VIVID_ENEMY_PATH_H
#define VIVID_ENEMY_PATH_H

// ===== ENEMY-PATH (2026-12-23) =====
// How enemies find their way on ground that changes under them. Two layers, both pure logic: the
// physics comes in as callbacks, so they are unit-tested without a scene (enemy.* in VividSelfTest).
//
// PathField — one flow field around the player, shared by everybody (cost -> integration -> flow,
//   Emerson, Game AI Pro ch. 23; here the cost comes from rays, not from a prepared map). It
//   spreads from the player's feet cell by cell (Dijkstra) and asks the world as it goes, so cuts,
//   debris, conjured walls and tunnels are simply there. Built a few rays per tick, then swapped in.
// steer() — the last two metres: candidate directions around the wanted one, best score first,
//   the first that is not blocked wins (context steering, Fray, Game AI Pro 2 ch. 18, reduced).

#include <godot_cpp/variant/vector3.hpp>

#include <functional>
#include <vector>

namespace godot {
namespace vivid_enemy_path {

// Ground a body can stand on: steeper than this is a wall.
constexpr float WALK_COS = 0.64f; // 50 degrees

struct World {
    // Ground below p_from, at most p_depth down along the field's up. False: none, too steep to
    // stand on, or p_from is inside something.
    std::function<bool(const Vector3 &p_from, float p_depth, Vector3 &r_ground)> floor;
    // Nothing unwalkable between the two points.
    std::function<bool(const Vector3 &p_from, const Vector3 &p_to)> open;
};

class PathField {
public:
    static constexpr int SIZE = 33; // cells per side, odd: the player stands in the middle one
    static constexpr float CELL = 1.5f;
    static constexpr float RADIUS = SIZE / 2 * CELL;

    void begin(const Vector3 &p_feet, const Vector3 &p_up);
    bool building() const { return !heap.empty(); }
    // Spends about p_rays world questions; true when the field has just been finished.
    bool step(const World &p_world, int p_rays);

    // Way to the player from here. False: outside the field, cut off from the player, or already there.
    bool direction_at(const Vector3 &p_at, Vector3 &r_dir) const;
    bool ready() const { return !done.next.empty(); }

private:
    struct Grid {
        Vector3 origin, x, y, z; // y is up
        std::vector<float> cost, height; // height along y from the origin
        std::vector<int> next;           // the neighbour one step closer to the player, -1 = no way
        Vector3 at(int p_cell, float p_height) const;
        int cell_of(const Vector3 &p_at, float &r_height) const;
    };
    Grid work, done;
    std::vector<uint8_t> known, settled;
    std::vector<std::pair<float, int>> heap; // (cost, cell), smallest first
};

// p_want, p_apart (push from neighbours, any length) and p_last are planar. Returns a unit vector,
// or zero when every way is blocked.
Vector3 steer(const Vector3 &p_want, const Vector3 &p_apart, const Vector3 &p_last, const Vector3 &p_up,
              const std::function<bool(const Vector3 &p_dir)> &p_blocked);

} // namespace vivid_enemy_path
} // namespace godot

#endif // VIVID_ENEMY_PATH_H
