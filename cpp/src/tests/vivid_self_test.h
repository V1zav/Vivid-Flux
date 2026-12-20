#ifndef VIVID_SELF_TEST_H
#define VIVID_SELF_TEST_H

// In-engine unit tests for pure terrain math (F1, 2026-12-20): VividVoxelEdits and the meshers.
//
// Why in-engine and not a separate test exe: the code under test uses godot-cpp Variant types
// (Vector3, Packed*Array) whose storage goes through the GDExtension interface, so it only runs
// with an engine attached. Running inside Godot needs no extra framework or dependency.
//
// Debug builds only (VIVID_VERBOSE): the class is not compiled or registered in release.
// Run:  Godot_console.exe --headless --path . -s res://tests/unit_tests.gd
// Every check writes one line to the log ([TEST] PASS/FAIL); run() returns the failure count
// and the script exits with it, so a nonzero exit code means a failing check.

#ifdef VIVID_VERBOSE

#include <godot_cpp/classes/object.hpp>

namespace godot {

class VividSelfTest : public Object {
    GDCLASS(VividSelfTest, Object)

protected:
    static void _bind_methods();

public:
    static int run();
};

} // namespace godot

#endif // VIVID_VERBOSE
#endif // VIVID_SELF_TEST_H
