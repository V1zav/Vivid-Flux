#ifndef VIVID_PLAYER_H
#define VIVID_PLAYER_H

#include <godot_cpp/classes/character_body3d.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/binder_common.hpp>
#include <godot_cpp/classes/label.hpp>

namespace godot {
class VividBiomeData;
class VividWorldSaveSystem;
class VividTerrainManager;

class VividPlayer : public CharacterBody3D {
    GDCLASS(VividPlayer, CharacterBody3D)

private:
    Camera3D *camera = nullptr;
    CollisionShape3D *collision_shape = nullptr;
    Ref<CapsuleShape3D> capsule_shape;

    // Movement parameters
    float speed = 5.0f;
    float jump_velocity = 4.5f;
    float gravity = 9.8f;
    float sensitivity = 0.1f;

    // Input state
    Vector2 input_move;
    Vector2 input_look;
    bool is_jumping = false;

    // Internal state
    Vector3 camera_offset;
    float camera_rotation_x = 0.0f;
    Label* fps_label = nullptr;

protected:
    static void _bind_methods();

public:
    VividPlayer();
    ~VividPlayer();

    void _ready() override;
    void _input(const Ref<InputEvent> &event) override;
    void _physics_process(double delta) override;

    // Getters and setters for Inspector
    void set_speed(float p_speed);
    float get_speed() const;

    void set_jump_velocity(float p_jump_velocity);
    float get_jump_velocity() const;

    void set_sensitivity(float p_sensitivity);
    float get_sensitivity() const;

    void set_gravity(float p_gravity);
    float get_gravity() const;

    // PROFESSIONAL NOTE: Текущий спектр игрока (для сохранения)
    int current_spectrum = 0;
    
    // Utility methods
    void spawn_at_safe_height(const Ref<VividBiomeData> &biome_data);
    void update_camera(double delta);
    
    // FIX #17: Сохранение/загрузка данных игрока — seed через terrain_manager
    void save_player_data(VividTerrainManager *terrain_manager) const;
    void load_player_data(VividTerrainManager *terrain_manager);
    
    // PROFESSIONAL NOTE: Установка ссылки на систему сохранения
    void set_save_system(VividWorldSaveSystem *p_system);
    VividWorldSaveSystem* get_save_system() const { return save_system; }
    
    void set_spectrum(int p_spectrum);
    int get_spectrum() const { return current_spectrum; }

private:
    VividWorldSaveSystem *save_system = nullptr;
};

}

#endif // VIVID_PLAYER_H