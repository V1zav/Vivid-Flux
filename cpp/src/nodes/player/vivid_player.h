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
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include "../../data/elements/vivid_element_data.h"
#include "../../data/elements/vivid_spell_filter.h"
#include <unordered_set>
#include <cstdint>

namespace godot {
class VividBiomeData;
class VividWorldSaveSystem;
class VividTerrainManager;
class Area3D;

class VividPlayer : public CharacterBody3D {
    GDCLASS(VividPlayer, CharacterBody3D)

private:
    Camera3D *camera = nullptr;
    CollisionShape3D *collision_shape = nullptr;
    Ref<CapsuleShape3D> capsule_shape;

    // Movement parameters
    float speed = 5.0f;
    float sprint_multiplier = 1.6f;   // hold Shift → speed * this
    float jump_velocity = 4.5f;
    float gravity = 9.8f;
    float sensitivity = 0.1f;          // mouse; user value in settings [controls] mouse_sensitivity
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
    // A single melee swing with readable windows: startup → active → recovery.
    enum AttackState { ATK_IDLE, ATK_STARTUP, ATK_ACTIVE, ATK_RECOVERY };
    int attack_state = ATK_IDLE;
    float attack_timer = 0.0f;
    float attack_startup = 0.12f;
    float attack_active_time = 0.08f;
    float attack_recovery = 0.22f;
    float attack_damage = 12.0f;
    Area3D *hitbox = nullptr;                     // child sensor in front of the player
    std::unordered_set<uint64_t> attack_hits;     // one hit per target per swing
    void _update_attack(double delta);
    void _apply_hitbox_damage();
    void _die();

    // ===== MAGIC (refraction) — one form: a piercing light BEAM =====
    // Not a mana bar: the resource is a single OVERLOAD meter that fills per cast and vents over
    // time; hitting the cap triggers a short OVERHEAT lockout (the greedy-cast tension). Params
    // (range/damage/costs) are the tunables that later distinguish magic FORMS.
    float magic_range = 30.0f;
    float magic_damage = 18.0f;
    float overload = 0.0f;
    float overload_max = 100.0f;
    float overload_per_cast = 34.0f;
    float overload_vent = 22.0f;      // per second
    float overheat_lockout = 1.5f;
    float overheat_timer = 0.0f;      // >0 = locked out
    float cast_cooldown = 0.25f;
    float cast_cd_timer = 0.0f;
    // Element of the cast — drives the (GDScript/shader) VFX colour + form. Kept as an int so runes
    // / attunement can set it later. 0=Light 1=Inferno(fire) 2=Tide(ice) 3=Squall(storm) 4=Monolith(earth).
    int cast_element = 0;                       // index into `elements`
    TypedArray<VividElementData> elements;      // ELEMENT-DATA; empty → DEFAULT_ELEMENTS loaded in _ready
    // Filter part of the beam spell (SPELLCRAFT §2). One slot, cycled by a key until the workbench.
    int cast_filter = 0;                        // index into `filters`
    TypedArray<VividSpellFilter> filters;       // empty → DEFAULT_FILTERS loaded in _ready
    void _update_magic(double delta);
    void _add_overload(float p_cost);
    void _burn_terrain(const Vector3 &p_at, float p_radius);

    // Form 2 — conjured wall (space control). Costs more overload than the beam.
    float wall_distance = 3.5f;         // metres ahead of the player
    float wall_overload_cost = 55.0f;
    Vector3 wall_size = Vector3(4.0f, 3.0f, 0.5f);
    float wall_lifetime = 6.0f;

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

    void set_sprint_multiplier(float v);
    float get_sprint_multiplier() const;

    // Dash / dodge. is_invulnerable() is the i-frame window combat will read.
    void start_dash();
    bool get_is_dashing() const { return is_dashing; }
    bool is_invulnerable() const { return is_dashing; }

    // Combat
    void start_attack();
    void take_damage(float amount, Object *source);
    float get_hp() const { return hp; }
    float get_max_hp() const { return max_hp; }

    // Magic (refraction beam + wall)
    void cast_magic();
    void cast_wall();
    void set_cast_element(int e) { cast_element = e < 0 ? 0 : e; }
    void set_elements(const TypedArray<VividElementData> &p_elements) { elements = p_elements; }
    TypedArray<VividElementData> get_elements() const { return elements; }
    // Element at index (wraps); null if the list is empty. The VFX reads colour/form from it.
    Ref<VividElementData> get_element_data(int p_index) const;
    int get_cast_element() const { return cast_element; }
    void set_cast_filter(int p_index) { cast_filter = p_index < 0 ? 0 : p_index; }
    int get_cast_filter() const { return cast_filter; }
    void set_filters(const TypedArray<VividSpellFilter> &p_filters) { filters = p_filters; }
    TypedArray<VividSpellFilter> get_filters() const { return filters; }
    float get_overload() const { return overload; }
    float get_overload_max() const { return overload_max; }
    bool is_overheated() const { return overheat_timer > 0.0f; }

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

    // ===== DEBUG HUD + TELEPORT (extends the existing FPSLabel/Display) =====
    VividTerrainManager *terrain_manager = nullptr; // cached, resolved lazily
    bool show_debug_hud = true;
    void _ensure_terrain_manager();

    // ===== TERRAFORM DEBUG (hotkeys G / J) =====
    // Aims a CSG brush at whatever the camera is looking at and fires it. Debug-only: it lives
    // on the player because the player already owns the camera, the input handler and a resolved
    // terrain_manager, so the tool needs no scene wiring of its own — it is live the moment the
    // scene runs. p_box selects the blade slab over the explosion sphere.
    void _debug_deform(bool p_box);
    // Camera ray against terrain collision; falls back to the analytic surface under the feet
    // when the ray misses (terrain far from the player carries no collider at all).
    bool _aim_terrain_point(Vector3 &r_point) const;
    void _update_debug_hud();
    static String _key_label(const char *p_action);
    void _teleport_to_nearest_biome(int target_biome); // 0=Plains 1=Hills 2=Mountains

    // ===== RUN LAYER state / interact =====
    PackedStringArray run_loot;  // temporary carry for the current run
    void _try_interact();        // forward ray → calls on_player_interact on the hit collider
};

}

#endif // VIVID_PLAYER_H