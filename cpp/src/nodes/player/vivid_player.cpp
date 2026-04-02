#include "vivid_player.h"
#include "data/resources/vivid_biome_data.h"
#include "../terrain/vivid_world_save_system.h"
#include "../terrain/vivid_terrain_manager.h"
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

VividPlayer::VividPlayer() {
    // Дефолтные настройки
    speed = 15.0f;
    jump_velocity = 4.5f;
    gravity = 9.8f;
    sensitivity = 0.1f;
    camera_rotation_x = 0.0f;
    fps_label = nullptr;

    // Bitmask Discipline: VividPlayer Layer 1, VividTerrainChunk Layer 2
    set_collision_layer(1); 
    set_collision_mask(2);
}

VividPlayer::~VividPlayer() {}

void VividPlayer::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_speed", "p_speed"), &VividPlayer::set_speed);
    ClassDB::bind_method(D_METHOD("get_speed"), &VividPlayer::get_speed);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "speed", PROPERTY_HINT_RANGE, "1.0,20.0,0.1"), "set_speed", "get_speed");

    ClassDB::bind_method(D_METHOD("set_jump_velocity", "p_jump_velocity"), &VividPlayer::set_jump_velocity);
    ClassDB::bind_method(D_METHOD("get_jump_velocity"), &VividPlayer::get_jump_velocity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "jump_velocity", PROPERTY_HINT_RANGE, "1.0,15.0,0.1"), "set_jump_velocity", "get_jump_velocity");

    ClassDB::bind_method(D_METHOD("set_sensitivity", "p_sensitivity"), &VividPlayer::set_sensitivity);
    ClassDB::bind_method(D_METHOD("get_sensitivity"), &VividPlayer::get_sensitivity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "sensitivity", PROPERTY_HINT_RANGE, "0.01,1.0,0.01"), "set_sensitivity", "get_sensitivity");

    ClassDB::bind_method(D_METHOD("set_gravity", "p_gravity"), &VividPlayer::set_gravity);
    ClassDB::bind_method(D_METHOD("get_gravity"), &VividPlayer::get_gravity);
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "gravity", PROPERTY_HINT_RANGE, "0.0,50.0,0.1"), "set_gravity", "get_gravity");

    ClassDB::bind_method(D_METHOD("spawn_at_safe_height", "biome_data"), &VividPlayer::spawn_at_safe_height);
    ClassDB::bind_method(D_METHOD("update_camera", "delta"), &VividPlayer::update_camera);
}

void VividPlayer::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) return;

    camera = memnew(Camera3D);
    camera->set_name("PlayerCamera");
    add_child(camera);
    camera->set_position(Vector3(0, 1.8f, 0)); 
    // Camera Z-Far: Increase far plane to make sure terrain is visible
    camera->set_far(2000.0f);

    collision_shape = memnew(CollisionShape3D);
    add_child(collision_shape);

    // Теперь это работает, так как capsule_shape теперь Ref<>
    capsule_shape.instantiate(); 
    capsule_shape->set_radius(0.5f);
    capsule_shape->set_height(1.8f);
    collision_shape->set_shape(capsule_shape);

    // Правильный каст узла в C++
    fps_label = Object::cast_to<Label>(get_node_or_null("FPSLabel/Display"));

    Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
}

void VividPlayer::_input(const Ref<InputEvent> &event) {
    if (event.is_null()) return;

    // Выход из режима захвата на Esc
    if (event->is_action_pressed("ui_cancel")) {
        Input *i = Input::get_singleton();
        i->set_mouse_mode(i->get_mouse_mode() == Input::MOUSE_MODE_CAPTURED ? 
                          Input::MOUSE_MODE_VISIBLE : Input::MOUSE_MODE_CAPTURED);
    }

    // Вращение камеры
    Ref<InputEventMouseMotion> mouse_motion = event;
    if (mouse_motion.is_valid() && Input::get_singleton()->get_mouse_mode() == Input::MOUSE_MODE_CAPTURED) {
        Vector2 delta = mouse_motion->get_relative();
        
        rotate_y(-delta.x * sensitivity * 0.002f);
        
        camera_rotation_x -= delta.y * sensitivity * 0.002f;
        camera_rotation_x = CLAMP(camera_rotation_x, -Math_PI / 2.1f, Math_PI / 2.1f);
    }
}

void VividPlayer::_physics_process(double delta) {
    if (Engine::get_singleton()->is_editor_hint()) return;

    Input* input = Input::get_singleton();
    Vector3 velocity = get_velocity();
    
    // Ввод движения (использует Input Map)
    Vector2 input_dir = input->get_vector("ui_left", "ui_right", "ui_up", "ui_down");
    Vector3 direction = (get_transform().basis.xform(Vector3(input_dir.x, 0, input_dir.y))).normalized();

    // Гравитация и Прыжок
    if (!is_on_floor()) {
        velocity.y -= gravity * (float)delta;
    } else {
        if (input->is_action_just_pressed("ui_accept")) {
            velocity.y = jump_velocity;
        } else {
            velocity.y = -0.1f; // Прижим к полу
        }
    }

    // Интерполяция движения (Lerp)
    float accel = is_on_floor() ? 10.0f : 3.0f;
    velocity.x = Math::lerp(velocity.x, direction.x * speed, accel * (float)delta);
    velocity.z = Math::lerp(velocity.z, direction.z * speed, accel * (float)delta);

    set_velocity(velocity);
    move_and_slide();
    
    // Обновление FPS через кэш
    if (fps_label) {
        fps_label->set_text("FPS: " + String::num_int64((int64_t)Engine::get_singleton()->get_frames_per_second()));
    }
    
    update_camera(delta);
}

void VividPlayer::update_camera(double delta) {
    if (camera) {
        camera->set_rotation(Vector3(camera_rotation_x, 0, 0));
    }
}

// Геттеры и сеттеры
void VividPlayer::set_speed(float p_speed) { speed = p_speed; }
float VividPlayer::get_speed() const { return speed; }
void VividPlayer::set_jump_velocity(float p_jump_velocity) { jump_velocity = p_jump_velocity; }
float VividPlayer::get_jump_velocity() const { return jump_velocity; }
void VividPlayer::set_sensitivity(float p_sensitivity) { sensitivity = p_sensitivity; }
float VividPlayer::get_sensitivity() const { return sensitivity; }
void VividPlayer::set_gravity(float p_gravity) { gravity = p_gravity; }
float VividPlayer::get_gravity() const { return gravity; }

void VividPlayer::spawn_at_safe_height(const Ref<VividBiomeData> &biome_data) {
    if (biome_data.is_null()) return;
    Vector3 pos = get_position();
    float terrain_height = biome_data->calculate_height(pos.x, pos.z);
    set_position(Vector3(pos.x, terrain_height + 2.0f, pos.z));
}

// ========================================================================
// PROFESSIONAL NOTE: Сохранение данных игрока
// FIX #17: Получаем seed от terrain_manager вместо save_system->get_current_world_seed()
// ========================================================================

void VividPlayer::save_player_data(VividTerrainManager *terrain_manager) const {
    if (!save_system) {
        UtilityFunctions::print("[PLAYER] Save system is null, cannot save player data");
        return;
    }
    
    if (!terrain_manager) {
        UtilityFunctions::print("[PLAYER] TerrainManager is null, cannot save player data");
        return;
    }
    
    if (Engine::get_singleton()->is_editor_hint()) return;
    
    // FIX #17: Получаем seed напрямую от terrain_manager
    int64_t seed = static_cast<int64_t>(terrain_manager->get_seed());
    Vector3 pos = get_global_position();
    save_system->save_player_data(seed, pos, current_spectrum);
    UtilityFunctions::print("[PLAYER] Data saved: pos=", pos, " spectrum=", current_spectrum, " seed=", seed);
}

// ========================================================================
// PROFESSIONAL NOTE: Загрузка данных игрока
// FIX #17: Получаем seed от terrain_manager вместо save_system->get_current_world_seed()
// ========================================================================

void VividPlayer::load_player_data(VividTerrainManager *terrain_manager) {
    if (!save_system) {
        UtilityFunctions::print("[PLAYER] Save system is null, cannot load player data");
        return;
    }
    
    if (!terrain_manager) {
        UtilityFunctions::print("[PLAYER] TerrainManager is null, cannot load player data");
        return;
    }
    
    if (Engine::get_singleton()->is_editor_hint()) return;
    
    // FIX #17: Получаем seed напрямую от terrain_manager
    int64_t seed = static_cast<int64_t>(terrain_manager->get_seed());
    Vector3 pos;
    int spectrum = 0;
    
    if (save_system->load_player_data(seed, pos, spectrum)) {
        set_global_position(pos);
        current_spectrum = spectrum;
        UtilityFunctions::print("[PLAYER] Data loaded: pos=", pos, " spectrum=", spectrum, " seed=", seed);
    } else {
        UtilityFunctions::print("[PLAYER] No saved data found, using defaults");
    }
}

// ========================================================================
// PROFESSIONAL NOTE: Установка системы сохранения
// ========================================================================

void VividPlayer::set_save_system(VividWorldSaveSystem *p_system) {
    save_system = p_system;
}

// ========================================================================
// PROFESSIONAL NOTE: Установка спектра
// ========================================================================

void VividPlayer::set_spectrum(int p_spectrum) {
    current_spectrum = p_spectrum;
}
