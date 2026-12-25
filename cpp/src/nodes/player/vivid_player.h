#ifndef VIVID_PLAYER_H
#define VIVID_PLAYER_H

#include <godot_cpp/classes/character_body3d.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/core/binder_common.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include "../magic/vivid_spellcaster.h"
#include "vivid_melee.h"
#include "vivid_player_debug.h"
#include <cstdint>

namespace godot {
class VividBiomeData;
class VividWorldSaveSystem;
class VividTerrainManager;
class VividWorkbench;
class VividSettingsMenu;

class VividPlayer : public CharacterBody3D {
    GDCLASS(VividPlayer, CharacterBody3D)

private:
    Camera3D *camera = nullptr;
    CollisionShape3D *collision_shape = nullptr;
    Ref<CapsuleShape3D> capsule_shape;

    // Movement parameters
    float speed = 5.0f;
    float sprint_multiplier = 1.6f;   // hold Shift → speed * this
    float jump_velocity = 6.2f;       // ~2 m at normal gravity
    int air_jumps = 1;                // extra jumps before touching the ground again
    int air_jumps_left = 0;
    float gravity_scale = 1.0f;       // on top of what the world applies here (GRAVITY)
    Vector3 up = Vector3(0, 1, 0);    // away from the local pull; the body and camera turn to it
    bool observer = false;            // free flight through anything, no body (debug)
    float observer_speed = 30.0f;
    float step_distance = 0.0f;       // walked since the last footstep
    int step_side = 1;
    float sunk = 0.0f;       // share of the body under water (WATER)
    float wake_timer = 0.0f; // till the next ring a swimmer leaves
    void _move_observer(const Vector2 &p_dir, double delta);
    void _turn_to_gravity(const Vector3 &p_pull, double delta);
    static constexpr float FOOT = 0.9f, STEP_UP = 0.5f, STRIDE = 1.6f; // metres: middle to sole, bank higher than the foot, widest crack walked over
    bool over_crack = false;
    bool _step_over_crack(float p_rise, double delta);
    void _update_footsteps(double delta);
    float sensitivity = 0.1f;          // mouse; user value in settings [controls] mouse_sensitivity
    bool invert_y = false;
    float fov = 75.0f;
    float look_stick_speed = 2.5f;     // gamepad right stick, rad/s at full deflection ([controls])
    float interact_range = 3.0f;      // metres for the interact ray

    // Dash (dodge): a burst of movement with i-frames — the "уклонился" verb. i-frames matter once
    // combat lands; the movement burst already reads/feels good for traversal now.
    float dash_speed = 22.0f;
    float dash_time = 0.15f;          // seconds of dash burst (also the i-frame window)
    float dash_cooldown = 0.6f;
    float dash_timer = 0.0f;          // >0 while dashing
    float dash_cd_timer = 0.0f;       // >0 while on cooldown
    bool is_dashing = false;
    Vector3 dash_dir;

    // ===== COMBAT (primitives, no model) =====
    float max_hp = 100.0f;
    float hp = 100.0f;
    VividMelee melee{ *this };
    Vector3 strike_step; // what the running blow added to the velocity in the last tick
    static constexpr float BODY_MASS = 70.0f; // kg, the person of COMBAT 8
    static constexpr float CENTRE_HEIGHT = 1.0f; // m, of the same person
    // The key held with a button chooses the move. One that is still down from a dodge does not count until it is
    // pressed anew (COMBAT 2); it counts again when the body is back in its stance.
    Vector2 stale;
    Vector2 _held_way() const;
    static int _direction_of(const Vector2 &p_held);
    void _forget_stale();

    // GUARD (COMBAT 10): held on the block key; its first moment after a fresh press parries.
    bool guard_up = false;
    float parry_left = 0.0f;
    float guard_least = 0.0f;       // a tap keeps it up for a moment too
    float guard_rest = 1.0f;        // since it was let go: hammering the key narrows the window
    Vector3 reel;                   // m/s a caught blow gave her
    bool _raise_guard(bool p_fresh);
    void _update_guard(double delta);
    Vector3 _sole() const { return get_global_position() - up * (capsule_shape->get_height() * 0.5f); }
    void _die();

    VividSpellcaster magic{ *this };
    VividWorkbench *workbench = nullptr;           // child UI, created in _ready
    VividSettingsMenu *settings_menu = nullptr;    // Esc menu, created in _ready

    // INPUT-BUFFER (VISION §3.6): a command pressed a moment too early (recovery, cooldown) fires on
    // the first tick it can. One slot: the newest press wins.
    enum Command { CMD_NONE, CMD_ATTACK, CMD_CAST, CMD_WALL, CMD_DASH, CMD_KICK, CMD_SHOVE, CMD_BLOCK };
    int buffered_command = CMD_NONE;
    float buffer_timer = 0.0f;
    bool _try_command(int p_command);    // true = it happened
    void _press_command(int p_command);  // do it now or remember it
    void _update_buffer(double delta);
    void _drop_commands();               // buffered or being placed

    // Internal state
    float camera_rotation_x = 0.0f;
    // The body moves with the physics tick (60 Hz); the eye is drawn in between (EYE-SMOOTH).
    float eye_height = 0.0f;
    Vector3 eye_before, eye_now;
    uint64_t eye_tick = 0;
    VividPlayerDebug debug{ *this }; // HUD and developer tools

protected:
    static void _bind_methods();

public:
    VividPlayer();
    ~VividPlayer();

    void _ready() override;
    void _input(const Ref<InputEvent> &event) override;
    void _physics_process(double delta) override;
    void _process(double delta) override;

    // Getters and setters for Inspector
    void set_speed(float p_speed);
    float get_speed() const;

    void set_jump_velocity(float p_jump_velocity);
    float get_jump_velocity() const;

    void set_sensitivity(float p_sensitivity);
    float get_sensitivity() const;

    // The pull itself is PhysicsBody3D::get_gravity(): the world plus any Area3D zone here.
    void set_gravity_scale(float p_scale) { gravity_scale = p_scale; }
    float get_gravity_scale() const { return gravity_scale; }
    float get_sunk() const { return sunk; } // 0 dry .. 1 under water
    void set_air_jumps(int p_count) { air_jumps = MAX(0, p_count); }
    int get_air_jumps() const { return air_jumps; }

    // Observer: noclip flight, untouchable, leaves no footsteps.
    void set_observer(bool p_on);
    bool is_observer() const { return observer; }
    float get_observer_speed() const { return observer_speed; }
    const Camera3D *get_camera() const { return camera; } // null before _ready

    bool is_ui_open() const; // workbench or menu: the character stands still

    // User preferences (settings file over the inspector defaults); called again on every change.
    void apply_user_settings();
    float get_look_stick_speed() const { return look_stick_speed; }
    bool get_invert_y() const { return invert_y; }
    float get_fov() const { return fov; }
    void set_hud_mode(int p_mode) { debug.set_hud_mode(p_mode); }
    int get_hud_mode() const { return debug.get_hud_mode(); }

    void set_sprint_multiplier(float v);
    float get_sprint_multiplier() const;

    // Dodge: with a direction a burst that way, without one a duck on the spot. is_invulnerable() is the i-frame window combat will read.
    // Actions return false when they cannot happen right now (cooldown, recovery, overheat).
    bool start_dash();
    bool get_is_dashing() const { return is_dashing; }
    Vector3 get_dash_way() const { return dash_dir; } // of the last dodge; zero: on the spot
    bool is_invulnerable() const { return is_dashing || observer; }

    // Combat
    bool start_move(const StringName &p_action); // "attack", "kick", "shove", with the direction that is held
    Vector3 get_strike_way() const { return melee.get_way(); }
    Vector3 get_strike_step() const { return strike_step; } // m/s: what the blow walks by itself
    float get_strike_bend() const { return melee.get_bend(); }
    VividMelee::Phase get_attack_phase() const { return melee.get_phase(); }
    int attack_phase() const { return melee.get_phase(); } // the same for scripts: 0 idle, 1 wind-up, 2 blow, 3 recovery
    bool is_guarding() const { return guard_up; }
    int get_body_position() const { return melee.get_position(); } // VividMove::Position bits
    float get_strike_time() const { return melee.get_clip_time(); }
    bool is_strike_heavy() const { return melee.is_heavy(); }
    bool holds_feet() const { return melee.holds_feet(); }
    void take_damage(float amount, Object *source);
    // A body of so many kg runs into her at p_velocity: dodged, turned aside, caught on the arms or felt.
    enum BlowEnd { BLOW_HIT, BLOW_DODGED, BLOW_BLOCKED, BLOW_PARRIED };
    int take_blow(float p_amount, float p_mass, const Vector3 &p_velocity, Object *p_source);
    float get_hp() const { return hp; }
    float get_max_hp() const { return max_hp; }

    // Magic belongs to VividSpellcaster; below is what scenes, VFX and tests reach by name.
    VividSpellcaster &get_magic() { return magic; }
    bool cast_magic() { return magic.cast_beam(); }
    bool cast_wall() { return magic.cast_wall(); }
    void set_cast_element(int e) { magic.set_cast_element(e); }
    int get_cast_element() const { return magic.get_cast_element(); }
    void set_elements(const TypedArray<VividElementData> &p_elements) { magic.set_elements(p_elements); }
    TypedArray<VividElementData> get_elements() const { return magic.get_elements(); }
    Ref<VividElementData> get_element_data(int p_index) const { return magic.get_element_data(p_index); }
    void set_filters(const TypedArray<VividSpellFilter> &p_filters) { magic.set_filters(p_filters); }
    TypedArray<VividSpellFilter> get_filters() const { return magic.get_filters(); }
    bool equip_filter(const Ref<VividSpellFilter> &p_filter) { return magic.equip_filter(p_filter); }
    void unequip_filter(const Ref<VividSpellFilter> &p_filter) { magic.unequip_filter(p_filter); }
    void set_equipped_filters(const TypedArray<VividSpellFilter> &p_filters) { magic.set_equipped_filters(p_filters); }
    TypedArray<VividSpellFilter> get_equipped_filters() const { return magic.get_equipped_filters(); }
    void set_scheme_capacity(int p_capacity) { magic.set_scheme_capacity(p_capacity); }
    int get_scheme_capacity() const { return magic.get_scheme_capacity(); }
    Ref<VividSpellFilter> get_scheme() const { return magic.get_scheme(); }
    float get_overload() const { return magic.get_overload(); }
    float get_overload_max() const { return magic.get_overload_max(); }
    bool is_overheated() const { return magic.is_overheated(); }

    // ===== RUN LAYER (extraction) =====
    // run_loot is the TEMPORARY carry for the current Arca run. Extract → committed (kept);
    // fail / no-extract → lost. Meta (runes/progress in VividInventoryComponent) is NOT here and
    // is never reset by a failed run. Items are string ids for now (groundwork; swap for data
    // resources later). A future Hub connects to the run_extracted / run_failed signals — the
    // player does not know about the Hub.
    void pickup_run_item(const String &item_id);   // called by loot nodes on interact
    PackedStringArray get_run_loot() const { return run_loot; }
    int get_run_loot_count() const { return run_loot.size(); }
    void extract_run();   // commit the run: emit run_extracted(loot), then clear
    void abort_run();     // fail the run: emit run_failed(loot_lost), then clear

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

    // ===== RUN LAYER state / interact =====
    PackedStringArray run_loot;  // temporary carry for the current run
    void _try_interact();        // forward ray → calls on_player_interact on the hit collider
};

}

VARIANT_ENUM_CAST(VividPlayer::BlowEnd);

#endif // VIVID_PLAYER_H