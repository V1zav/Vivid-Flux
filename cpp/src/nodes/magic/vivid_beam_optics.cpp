#include "vivid_beam_optics.h"
#include "vivid_magic_wall.h"
#include "../../core/vivid_physics_layers.h"

#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/typed_array.hpp>

namespace godot {
namespace vivid_optics {

int refract(int p_rule, const Vector3 &p_dir, const Vector3 &p_normal, const Vector3 &p_up,
            float p_offset, float p_angle_rad, Vector3 r_out[MAX_OUT]) {
    switch (p_rule) {
        case VividElementData::OPTIC_REFLECT:
            r_out[0] = (p_dir - p_normal * (2.0f * p_dir.dot(p_normal))).normalized();
            return 1;
        case VividElementData::OPTIC_SPLIT:
            r_out[0] = p_dir;
            r_out[1] = p_dir.rotated(p_up, p_angle_rad);
            r_out[2] = p_dir.rotated(p_up, -p_angle_rad);
            return 3;
        case VividElementData::OPTIC_BEND:
            // Diverging lens: the centre passes straight, the edges throw outwards, so the
            // player steers by where they aim. +Y rotation turns left, hence the minus.
            r_out[0] = p_dir.rotated(p_up, -p_angle_rad * CLAMP(p_offset, -1.0f, 1.0f));
            return 1;
        case VividElementData::OPTIC_IGNITE:
            r_out[0] = p_dir;
            return 1;
        default: // OPTIC_BLOCK
            return 0;
    }
}

Vector3 fan(const Vector3 &p_dir, const Vector3 &p_up, int p_index, int p_count, float p_spread_rad) {
    return p_dir.rotated(p_up, ((p_count - 1) * 0.5f - p_index) * p_spread_rad);
}

namespace {

struct Ray {
    Vector3 from, dir;
    float range, damage;
    Ref<VividElementData> element;
    RID inside; // medium this ray has just come through; ignored by its own exit ray
};

void add_hit(std::vector<Hit> &r_hits, uint64_t p_target, float p_damage) {
    for (Hit &h : r_hits) {
        if (h.target == p_target) {
            h.damage += p_damage;
            return;
        }
    }
    r_hits.push_back({ p_target, p_damage });
}

} // namespace

Trace trace_beam(PhysicsDirectSpaceState3D *p_space, const RID &p_caster, const Vector3 &p_from,
                 const Vector3 &p_dir, float p_range, float p_damage,
                 const Ref<VividElementData> &p_element) {
    Trace out;
    std::vector<Ray> rays; // breadth-first; also bounded by MAX_SEGMENTS
    rays.push_back({ p_from, p_dir.normalized(), p_range, p_damage, p_element, RID() });

    for (size_t i = 0; i < rays.size(); i++) {
        const Ray ray = rays[i]; // copy: rays grows below
        const Vector3 to = ray.from + ray.dir * ray.range;
        Vector3 end = to;
        Segment::End stopped_by = Segment::END_RANGE;

        TypedArray<RID> exclude;
        exclude.push_back(p_caster);
        if (ray.inside.is_valid()) exclude.push_back(ray.inside);

        for (int pierced = 0; pierced < MAX_PIERCE; pierced++) {
            Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(ray.from, to);
            q->set_collision_mask(vivid_layers::TERRAIN | vivid_layers::ENEMY | vivid_layers::BARRIER | vivid_layers::DEBRIS);
            q->set_exclude(exclude);
            const Dictionary hit = p_space->intersect_ray(q);
            if (hit.is_empty()) {
                end = to;
                break;
            }
            end = hit["position"];
            Object *c = hit["collider"];

            // Enemies are transparent to light: damage them and look further.
            if (c && c->has_method("take_damage")) {
                add_hit(out.hits, c->get_instance_id(), ray.damage);
                exclude.push_back(hit["rid"]);
                continue;
            }

            const VividMagicWall *wall = Object::cast_to<VividMagicWall>(c);
            if (!wall) { // terrain: the beam ends here
                stopped_by = Segment::END_TERRAIN;
                break;
            }
            stopped_by = Segment::END_MEDIUM;
            if (wall->get_element().is_null()) break;

            const Ref<VividElementData> medium = wall->get_element();
            const Transform3D xf = wall->get_global_transform();
            const Vector3 up = xf.basis.get_column(1).normalized();
            const Vector3 right = ray.dir.cross(up);
            const float half_width = wall->get_wall_size().x * 0.5f;
            const float offset = right.length_squared() > 1e-6f && half_width > 0.0f
                    ? (end - xf.origin).dot(right.normalized()) / half_width
                    : 0.0f;
            const int rule = medium->get_optic_rule();
            const Vector3 normal = hit["normal"];
            const float left = ray.range - ray.from.distance_to(end);

            Vector3 dirs[MAX_OUT];
            const int n = refract(rule, ray.dir, normal, up, offset,
                                  Math::deg_to_rad(medium->get_optic_angle()), dirs);
            const bool reflected = rule == VividElementData::OPTIC_REFLECT;
            for (int k = 0; k < n && left > 0.1f && rays.size() < (size_t)MAX_SEGMENTS; k++) {
                Ray next;
                next.from = reflected ? end + normal * 0.01f : end;
                next.dir = dirs[k];
                next.range = left;
                next.damage = ray.damage * medium->get_optic_gain();
                next.element = rule == VividElementData::OPTIC_IGNITE ? medium : ray.element;
                if (!reflected) next.inside = hit["rid"];
                rays.push_back(next);
            }
            break;
        }
        out.segments.push_back({ ray.from, end, ray.element, stopped_by });
    }
    return out;
}

} // namespace vivid_optics
} // namespace godot
