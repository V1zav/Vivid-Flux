#include "register_types.h"

// Данные (Resources) - регистрируем первыми
#include "../data/elements/vivid_element_data.h"
#include "../data/elements/vivid_spell_filter.h"
#include "../data/resources/vivid_biome_data.h"
#include "../data/resources/vivid_enemy_data.h"
#include "../data/resources/vivid_ground_material.h"
#include "../data/resources/vivid_move.h"
#include "../data/resources/vivid_rune.h"

// Ноды (Nodes)
#include "../nodes/flux/vivid_flux_node.h"
#include "../nodes/spawner/vivid_spawner.h"
#include "../nodes/terrain/vivid_terrain.h"
#include "../nodes/terrain/vivid_terrain_chunk.h"
#include "../nodes/terrain/vivid_terrain_manager.h"
#include "../nodes/terrain/vivid_world_save_system.h"
#include "../nodes/terrain/vivid_marching_cubes_mesher.h"
#include "../nodes/terrain/vivid_voxel_modification.h"
#include "../nodes/terrain/vivid_sparse_voxel_chunk.h"
#include "../nodes/player/vivid_inventory_component.h"
#include "../nodes/player/vivid_player.h"
#include "../nodes/poi/vivid_pickup.h"
#include "../nodes/poi/vivid_extraction_point.h"
#include "../nodes/enemy/vivid_enemy.h"
#include "../nodes/enemy/vivid_enemy_director.h"
#include "../nodes/enemy/vivid_enemy_point.h"
#include "../nodes/magic/vivid_magic_wall.h"
#include "../nodes/magic/vivid_workbench.h"
#include "../nodes/player/vivid_settings_menu.h"
#include "../nodes/player/vivid_minimap.h"
#include "../nodes/player/vivid_crosshair.h"
#include "../nodes/world/vivid_gravity_zone.h"
#include "../nodes/world/vivid_ground_traces.h"
#include "../nodes/world/vivid_water.h"
#include "../nodes/world/vivid_weather.h"
#include "../nodes/character/vivid_body_gaze.h"
#include "../nodes/character/vivid_body_inertia.h"
#include "../nodes/character/vivid_body_life.h"
#include "../nodes/character/vivid_body_springs.h"
#include "../tests/vivid_self_test.h"


#include <gdextension_interface.h>
#include <godot_cpp/core/class_db.hpp> // Добавлено для ClassDB
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp> // Для print
#include "vivid_log.h"
#include "vivid_settings.h"

using namespace godot;

void initialize_vivid_flux_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }

    VIVID_LOG("Vivid Flux Module: Registering Classes..."); 
    
    // ПРАВИЛЬНЫЙ СПОСОБ РЕГИСТРАЦИИ (Godot 4.x)
    
    // 1. Сначала ресурсы/данные
    ClassDB::register_class<VividElementData>();
    ClassDB::register_class<VividSpellFilter>();
    ClassDB::register_class<VividBiomeData>();
    ClassDB::register_class<VividGroundMaterial>();
    ClassDB::register_class<VividRune>();
    ClassDB::register_class<VividEnemyData>();
    ClassDB::register_class<VividMove>();

    // 2. Затем компоненты и логика
    ClassDB::register_class<VividInventoryComponent>();
    
    // 3. Затем физические объекты и менеджеры
    ClassDB::register_class<VividFluxNode>();
    ClassDB::register_class<VividSpawner>();
    ClassDB::register_class<VividTerrain>();
    ClassDB::register_class<VividTerrainChunk>();
    ClassDB::register_class<VividSparseVoxelChunk>();
    ClassDB::register_class<VividWorldSaveSystem>();
    ClassDB::register_class<VividTerrainManager>();
    ClassDB::register_class<VividPlayer>();

    // POI / run-loop entities (extraction)
    ClassDB::register_class<VividPickup>();
    ClassDB::register_class<VividExtractionPoint>();

    // Combat
    ClassDB::register_class<VividEnemy>();
    ClassDB::register_class<VividEnemyPoint>();
    ClassDB::register_class<VividEnemyDirector>();

    // Magic forms
    ClassDB::register_class<VividMagicWall>();
    ClassDB::register_class<VividWorkbench>();
    ClassDB::register_class<VividSettingsMenu>();
    ClassDB::register_class<VividMinimap>();
    ClassDB::register_class<VividCrosshair>();

    // World reactions
    ClassDB::register_class<VividGravityZone>();
    ClassDB::register_class<VividGroundTraces>();
    ClassDB::register_class<VividWeather>();
    ClassDB::register_class<VividWater>();

    // Characters
    ClassDB::register_class<VividBodySprings>();
    ClassDB::register_class<VividBodyInertia>();
    ClassDB::register_class<VividBodyLife>();
    ClassDB::register_class<VividBodyGaze>();
#ifdef VIVID_VERBOSE
    ClassDB::register_class<VividSelfTest>(); // debug-only unit tests (tests/unit_tests.gd)
#endif

}

void uninitialize_vivid_flux_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    // Flush and stop the log writer thread while the module is still loaded.
    vivid_settings::shutdown(); // engine objects must go before the engine does
    vivid_log::shutdown();
}

extern "C" {
GDExtensionBool GDE_EXPORT library_init(GDExtensionInterfaceGetProcAddress p_get_proc_address, const GDExtensionClassLibraryPtr p_library, GDExtensionInitialization *r_initialization) {
    godot::GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);

    init_obj.register_initializer(initialize_vivid_flux_module);
    init_obj.register_terminator(uninitialize_vivid_flux_module);
    init_obj.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);

    return init_obj.init();
}
}