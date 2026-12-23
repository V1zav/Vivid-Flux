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
    // Filter parts of the beam spell (SPELLCRAFT §2), put together in the workbench.
    TypedArray<VividSpellFilter> filters;          // parts the player has; empty → DEFAULT_FILTERS in _ready
    TypedArray<VividSpellFilter> equipped_filters; // parts in the scheme: distinct, at most scheme_capacity
    int scheme_capacity = 2;                       // later: from the Prism's purity (SPELLCRAFT §5)
    VividWorkbench *workbench = nullptr;           // child UI, created in _ready
    VividSettingsMenu *settings_menu = nullptr;    // Esc menu, created in _ready
    bool _ui_open() const;
    void _update_magic(double delta);
    void _add_overload(float p_cost);
    void _burn_terrain(const Vector3 &p_at, float p_radius);

    // Form 2 — conjured wall (space control). Costs more overload than the beam.
    float wall_distance = 3.5f;         // metres ahead of the player
    float wall_overload_cost = 55.0f;
    Vector3 wall_size = Vector3(4.0f, 3.0f, 0.5f);
    float wall_lifetime = 6.0f;

    // INPUT-BUFFER (VISION §3.6): a command pressed a moment too early (recovery, cooldown) fires on
    // the first tick it can. One slot: the newest press wins.
    enum Command { CMD_NONE, CMD_ATTACK, CMD_CAST, CMD_WALL, CMD_DASH };
    int buffered_command = CMD_NONE;
    float buffer_timer = 0.0f;
    bool _try_command(int p_command);    // true = it happened
    void _press_command(int p_command);  // do it now or remember it
    void _update_buffer(double delta);

    // Internal state
    float camera_rotation_x = 0.0f;
    // The body moves with the physics tick (60 Hz); the eye is drawn in between (EYE-SMOOTH).
    float eye_height = 0.0f;
    Vector3 eye_before, eye_now;
    uint64_t eye_tick = 0;
    class VividMinimap *minimap = nullptr;
    Label* fps_label = nullptr;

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
    void set_air_jumps(int p_count) { air_jumps = MAX(0, p_count); }
    int get_air_jumps() const { return air_jumps; }

    // Observer: noclip flight, untouchable, leaves no footsteps.
    void set_observer(bool p_on);
    bool is_observer() const { return observer; }

    // User preferences (settings file over the inspector defaults); called again on every change.
    void apply_user_settings();
    float get_look_stick_speed() const { return look_stick_speed; }
    bool get_invert_y() const { return invert_y; }
    float get_fov() const { return fov; }
    enum HudMode { HUD_PLAY = 0, HUD_DEBUG = 1, HUD_OFF = 2, HUD_MODE_COUNT = 3 };
    void set_hud_mode(int p_mode);
    int get_hud_mode() const { return hud_mode; }

    void set_sprint_multiplier(float v);
    float get_sprint_multiplier() const;

    // Dash / dodge. is_invulnerable() is the i-frame window combat will read.
    // Actions return false when they cannot happen right now (cooldown, recovery, overheat).
    bool start_dash();
    bool get_is_dashing() const { return is_dashing; }
    bool is_invulnerable() const { return is_dashing || observer; }

    // Combat
    bool start_attack();
    void take_damage(float amount, Object *source);
    float get_hp() const { return hp; }
    float get_max_hp() const { return max_hp; }

    // Magic (refraction beam + wall)
    bool cast_magic();
    bool cast_wall();
    void set_cast_element(int e) { cast_element = e < 0 ? 0 : e; }
    void set_elements(const TypedArray<VividElementData> &p_elements) { elements = p_elements; }
    TypedArray<VividElementData> get_elements() const { return elements; }
    // Element at index (wraps); null if the list is empty. The VFX reads colour/form from it.
    Ref<VividElementData> get_element_data(int p_index) const;
    int get_cast_element() const { return cast_element; }
    void set_filters(const TypedArray<VividSpellFilter> &p_filters) { filters = p_filters; }
    TypedArray<VividSpellFilter> get_filters() const { return filters; }
    // False if the scheme is full (or the part is null); equipping twice is a no-op.
    bool equip_filter(const Ref<VividSpellFilter> &p_filter);
    void unequip_filter(const Ref<VividSpellFilter> &p_filter);
    void set_equipped_filters(const TypedArray<VividSpellFilter> &p_filters);
    TypedArray<VividSpellFilter> get_equipped_filters() const { return equipped_filters; }
    void set_scheme_capacity(int p_capacity);
    int get_scheme_capacity() const { return scheme_capacity; }
    Ref<VividSpellFilter> get_scheme() const { return VividSpellFilter::combine(equipped_filters); }
    float get_beam_damage() const { return magic_damage; }
    float get_beam_range() const { return magic_range; }
    float get_beam_overload() const { return overload_per_cast; }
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
    VividTerrainManager *terrain_manager = nullptr; // valid only right after _ensure_terrain_manager()
    int hud_mode = HUD_PLAY;
    void _debug_gravity_zone();
    void _debug_next_weather();
    void _ensure_terrain_manager();

    // ===== TERRAFORM DEBUG (hotkeys G / J) =====
    // Aims a CSG brush at whatever the camera is looking at and fires it. Debug-only: it lives
    // on the player because the player already owns the camera, the input handler and a resolved
    // terrain_manager, so the tool needs no scene wiring of its own — it is live the moment the
    // scene runs. p_box selects the blade slab over the explosion sphere.
    enum DebugCut { CUT_SPHERE, CUT_BLADE, CUT_FLAT, CUT_SLANT };
    void _debug_deform(DebugCut p_cut);
    // Camera ray against terrain collision; falls back to the analytic surface under the feet
    // when the ray misses (terrain far from the player carries no collider at all).
    bool _aim_terrain_point(Vector3 &r_point) const;
    float hud_timer = 0.0f;
    void _update_debug_hud(double delta);
    static String _key_label(const char *p_action);
    void _teleport_to_nearest_biome(int target_biome); // 0=Plains 1=Hills 2=Mountains

    // ===== RUN LAYER state / interact =====
    PackedStringArray run_loot;  // temporary carry for the current run
    void _try_interact();        // forward ray → calls on_player_interact on the hit collider
};

}

#endif // VIVID_PLAYER_H