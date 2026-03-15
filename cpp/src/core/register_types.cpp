#include <gdextension_interface.h>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include "register_types.h"
#include "../elements/vivid_element_data.h"
#include "../nodes/vivid_flux_node.h"
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

void initialize_vivid_flux_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    // Этот текст ДОЛЖЕН появиться в консоли Godot при запуске
    UtilityFunctions::print("Vivid Flux Module: Initializing classes..."); 
    
    GDREGISTER_CLASS(VividFluxNode);
}
void uninitialize_vivid_flux_module(ModuleInitializationLevel p_level) {}


extern "C" {
// __declspec(dllexport) — говорит компилятору выставить эту функцию наружу DLL
// GDExtensionBool — тип возвращаемого значения
// __stdcall — соглашение о вызовах
__declspec(dllexport) GDExtensionBool __stdcall library_init(GDExtensionInterfaceGetProcAddress p_get_proc_address, const GDExtensionClassLibraryPtr p_library, GDExtensionInitialization *r_initialization) {
    godot::GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);

    init_obj.register_initializer(initialize_vivid_flux_module);
    init_obj.register_terminator(uninitialize_vivid_flux_module);
    init_obj.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);

    return init_obj.init();
}
}