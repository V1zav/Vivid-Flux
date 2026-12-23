#ifndef VIVID_ENEMY_POINT_H
#define VIVID_ENEMY_POINT_H

#include "vivid_enemy.h"

#include <godot_cpp/classes/marker3d.hpp>

namespace godot {

// A place where enemies live, put into a scene by hand (a guard at the loot, an ambush in a
// passage). The points of the open land are not nodes: VividEnemyDirector derives them from the
// world seed. Both kinds are woken by the director, within its threat budget.
class VividEnemyPoint : public Marker3D {
    GDCLASS(VividEnemyPoint, Marker3D)

    Ref<VividEnemyData> kind; // empty = the director's first kind
    int count = 1;
    int role = VividEnemy::ROLE_GUARDIAN;

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    void set_kind(const Ref<VividEnemyData> &p_v) { kind = p_v; }
    Ref<VividEnemyData> get_kind() const { return kind; }
    void set_count(int p_v) { count = p_v < 1 ? 1 : p_v; }
    int get_count() const { return count; }
    void set_role(int p_v) { role = p_v; }
    int get_role() const { return role; }
};

} // namespace godot

#endif // VIVID_ENEMY_POINT_H
