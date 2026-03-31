#ifndef VIVID_VOXEL_MODIFICATION_H
#define VIVID_VOXEL_MODIFICATION_H

// PROFESSIONAL NOTE: VividVoxelModification — stores player modifications to voxel terrain.
// Used for delta-system: instead of saving full density grids, only save modifications.
// This dramatically reduces save file size and enables efficient undo/redo.

#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/variant.hpp>
#include <vector>
#include <algorithm>

namespace godot {

struct VividVoxelModification {
    Vector3 position;      // World position of modification center
    float radius = 1.0f;   // Radius of effect sphere
    bool is_add = true;    // true = add density (solidify), false = remove density (carve)
    float strength = 1.0f; // Strength of modification
    
    // PROFESSIONAL NOTE: Serialize to Dictionary for JSON storage
    Dictionary to_dict() const {
        Dictionary d;
        d[StringName("x")] = position.x;
        d[StringName("y")] = position.y;
        d[StringName("z")] = position.z;
        d[StringName("radius")] = radius;
        d[StringName("is_add")] = is_add;
        d[StringName("strength")] = strength;
        return d;
    }
    
    // PROFESSIONAL NOTE: Deserialize from Dictionary
    static VividVoxelModification from_dict(const Dictionary &d) {
        VividVoxelModification mod;
        mod.position = Vector3(
            (float)d.get(StringName("x"), 0.0f),
            (float)d.get(StringName("y"), 0.0f),
            (float)d.get(StringName("z"), 0.0f)
        );
        mod.radius = (float)d.get(StringName("radius"), 1.0f);
        mod.is_add = (bool)d.get(StringName("is_add"), true);
        mod.strength = (float)d.get(StringName("strength"), 1.0f);
        return mod;
    }
    
    // PROFESSIONAL NOTE: Check if modification affects a chunk at given position
    bool affects_chunk(const Vector3 &chunk_world_pos, int chunk_size) const {
        Vector3 chunk_min = chunk_world_pos;
        Vector3 chunk_max = chunk_world_pos + Vector3(chunk_size, chunk_size, chunk_size);
        
        // Check if sphere intersects chunk AABB
        float closest_x = std::max(chunk_min.x, std::min(position.x, chunk_max.x));
        float closest_y = std::max(chunk_min.y, std::min(position.y, chunk_max.y));
        float closest_z = std::max(chunk_min.z, std::min(position.z, chunk_max.z));
        
        float dist_sq = (closest_x - position.x) * (closest_x - position.x) +
                        (closest_y - position.y) * (closest_y - position.y) +
                        (closest_z - position.z) * (closest_z - position.z);
        
        return dist_sq <= radius * radius;
    }
};

// PROFESSIONAL NOTE: Collection of modifications for a world
class VividVoxelModificationSet {
private:
    std::vector<VividVoxelModification> modifications;
    
public:
    void add_modification(const VividVoxelModification &mod) {
        modifications.push_back(mod);
    }
    
    void clear() {
        modifications.clear();
    }
    
    size_t size() const {
        return modifications.size();
    }
    
    const VividVoxelModification& get(size_t index) const {
        return modifications[index];
    }
    
    // PROFESSIONAL NOTE: Get all modifications affecting a chunk
    std::vector<VividVoxelModification> get_for_chunk(const Vector3 &chunk_world_pos, int chunk_size) const {
        std::vector<VividVoxelModification> result;
        for (const auto &mod : modifications) {
            if (mod.affects_chunk(chunk_world_pos, chunk_size)) {
                result.push_back(mod);
            }
        }
        return result;
    }
    
    // PROFESSIONAL NOTE: Serialize all modifications to Array of Dictionaries
    Array to_array() const {
        Array result;
        for (const auto &mod : modifications) {
            result.push_back(mod.to_dict());
        }
        return result;
    }
    
    // PROFESSIONAL NOTE: Deserialize from Array of Dictionaries
    void from_array(const Array &arr) {
        modifications.clear();
        for (int i = 0; i < arr.size(); i++) {
            Dictionary d = arr[i];
            modifications.push_back(VividVoxelModification::from_dict(d));
        }
    }
};

} // namespace godot

#endif // VIVID_VOXEL_MODIFICATION_H