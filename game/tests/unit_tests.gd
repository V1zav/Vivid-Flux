extends SceneTree
## In-engine unit tests for terrain math (VividSelfTest, debug builds only).
##   Godot_console.exe --headless --path . -s res://tests/unit_tests.gd
## Results: logs/vividflux.log, grep "[TEST]". Exit code = number of failed checks
## (2 if the class is missing, i.e. a release DLL).

func _initialize() -> void:
	if not ClassDB.class_exists("VividSelfTest"):
		push_error("VividSelfTest missing: build template_debug")
		quit(2)
		return
	var failed: int = ClassDB.class_call_static("VividSelfTest", "run")
	print("UNIT TESTS: %d failed" % failed)
	quit(failed)
